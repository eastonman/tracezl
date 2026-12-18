#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <deque>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "container.h"
#include "io_targets.h"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_decompress.h"
#include "presets.h"
#include "worker_pool.h"

namespace {

static_assert(sizeof(std::streamoff) >= 8,
              "64-bit std::streamoff is required for >4 GiB TZL1 containers");

constexpr std::size_t kInFlightMemBudgetBytes = 4ull * 1024ull * 1024ull * 1024ull;

struct DecompressWorkerState {
    std::unique_ptr<openzl::DCtx> dctx;

    DecompressWorkerState() : dctx(std::make_unique<openzl::DCtx>()) {
        tracezl::registerAllDecoders(*dctx);
    }

    DecompressWorkerState(DecompressWorkerState&&) noexcept = default;
    DecompressWorkerState& operator=(DecompressWorkerState&&) noexcept = default;
    DecompressWorkerState(const DecompressWorkerState&) = delete;
    DecompressWorkerState& operator=(const DecompressWorkerState&) = delete;
};

void decodeFrameIntoBuffer(openzl::DCtx& dctx, const std::vector<std::uint8_t>& frame_data,
                           char* dst, std::size_t expected) {
    char dummy = 0;
    char* const out_ptr = (expected > 0) ? dst : &dummy;
    const void* const src_ptr = frame_data.empty() ? nullptr : frame_data.data();
    ZL_Report rep = ZL_DCtx_decompress(dctx.get(), out_ptr, expected, src_ptr, frame_data.size());
    const std::size_t dsize = dctx.unwrap(rep, "Decompression failed");
    if (dsize != expected) {
        throw std::runtime_error("Decoded frame size mismatch: expected " +
                                 std::to_string(expected) + " bytes, got " + std::to_string(dsize));
    }
}

std::string decodeFrameBounded(openzl::DCtx& dctx, const std::vector<std::uint8_t>& frame_data,
                               std::uint32_t uncomp_instrs) {
    const std::size_t expected = static_cast<std::size_t>(uncomp_instrs) * kTraceRecordSize;
    std::string decoded(expected, '\0');
    decodeFrameIntoBuffer(dctx, frame_data, decoded.empty() ? nullptr : &decoded[0], expected);
    return decoded;
}

void computePoolBudget(std::size_t requested_threads, std::uint32_t max_frame_uncomp_bytes,
                       std::size_t& effective_threads, std::size_t& max_queue_size) {
    const std::size_t frame_bytes =
        std::max<std::size_t>(static_cast<std::size_t>(max_frame_uncomp_bytes), kTraceRecordSize);
    const std::size_t budget_frames =
        std::max<std::size_t>(1, kInFlightMemBudgetBytes / frame_bytes);
    max_queue_size = std::max<std::size_t>(1, std::min(requested_threads * 2, budget_frames));
    effective_threads = std::max<std::size_t>(1, std::min(requested_threads, max_queue_size));
}

void runDecompressImpl(const std::string& compressed_path, const std::string& output_path,
                       size_t num_threads, bool quiet, bool verify_only,
                       std::uint64_t skip_instructions) {
    if (num_threads == 0) {
        throw std::invalid_argument("Thread count must be at least 1");
    }

    if (!quiet) {
        if (verify_only) {
            std::cerr << "Verifying " << compressed_path << " with " << num_threads << " threads\n";
        } else {
            std::cerr << "Decompressing " << compressed_path << " to " << output_path << " with "
                      << num_threads << " threads\n";
        }
    }

    tracezl::InputTarget input(compressed_path, "compressed file");
    tracezl::OutputTarget output(output_path, verify_only);

    // Fast-forward path via SEEK_INDEX when skipping instructions on a seekable input.
    if (!verify_only && skip_instructions > 0 && !input.isStdin() &&
        tracezl::isSeekableStream(input.stream())) {
        tracezl::StreamInfo info = tracezl::inspectContainer(input.stream());
        if (info.header.schema_id != tracezl::kSchemaChampsimStd64B ||
            info.header.record_size != tracezl::kRecordSizeChampsimStd64B) {
            throw std::runtime_error("Unsupported container schema or record size");
        }
        if (info.has_seek_index) {
            if (skip_instructions >= info.total_uncomp_instrs) {
                output.commit();
                if (!quiet) {
                    std::cerr << "Skipped all " << info.total_uncomp_instrs << " instructions\n";
                }
                return;
            }
            std::uint64_t cum = 0;
            std::size_t start_frame = 0;
            while (start_frame < info.seek_entries.size() &&
                   cum + info.seek_entries[start_frame].uncomp_instrs <= skip_instructions) {
                cum += info.seek_entries[start_frame].uncomp_instrs;
                ++start_frame;
            }
            std::uint64_t remaining_skip = skip_instructions - cum;
            std::uint64_t emitted_instrs = 0;
            std::uint64_t emitted_bytes = 0;
            std::istream& in = input.stream();

            if (num_threads == 1) {
                DecompressWorkerState state;
                std::vector<char> decode_buf;
                tracezl::FrameData frame;
                for (std::size_t fi = start_frame; fi < info.seek_entries.size(); ++fi) {
                    tracezl::ContainerReader::readFrameAt(in, info.header, info.seek_entries[fi],
                                                          static_cast<std::uint32_t>(fi), frame);
                    const std::size_t expected =
                        static_cast<std::size_t>(frame.uncomp_instrs) * kTraceRecordSize;
                    if (decode_buf.size() < expected) {
                        decode_buf.resize(expected);
                    }
                    decodeFrameIntoBuffer(*state.dctx, frame.openzl_frame,
                                          decode_buf.empty() ? nullptr : decode_buf.data(),
                                          expected);
                    std::size_t offset_bytes = 0;
                    if (remaining_skip > 0) {
                        const std::uint64_t drop =
                            std::min<std::uint64_t>(remaining_skip, frame.uncomp_instrs);
                        offset_bytes = static_cast<std::size_t>(drop) * kTraceRecordSize;
                        remaining_skip -= drop;
                    }
                    const std::size_t emit_len = expected - offset_bytes;
                    output.write(decode_buf.data() + offset_bytes, emit_len);
                    emitted_bytes += emit_len;
                    emitted_instrs += emit_len / kTraceRecordSize;
                }
            } else {
                std::size_t effective_threads = 1;
                std::size_t max_queue_size = 1;
                computePoolBudget(num_threads, info.header.max_frame_uncomp_bytes,
                                  effective_threads, max_queue_size);
                auto state_factory = []() { return DecompressWorkerState{}; };
                tracezl::WorkerPool<DecompressWorkerState> pool(effective_threads, state_factory,
                                                                max_queue_size);

                struct PendingFrame {
                    std::uint32_t uncomp_instrs;
                    std::future<std::string> future;
                };
                std::deque<PendingFrame> pending;

                auto drain_one = [&]() {
                    PendingFrame& front = pending.front();
                    std::string decoded = front.future.get();
                    std::size_t offset_bytes = 0;
                    if (remaining_skip > 0) {
                        const std::uint64_t drop =
                            std::min<std::uint64_t>(remaining_skip, front.uncomp_instrs);
                        offset_bytes = static_cast<std::size_t>(drop) * kTraceRecordSize;
                        remaining_skip -= drop;
                    }
                    const std::size_t emit_len = decoded.size() - offset_bytes;
                    output.write(decoded.data() + offset_bytes, emit_len);
                    emitted_bytes += emit_len;
                    emitted_instrs += emit_len / kTraceRecordSize;
                    pending.pop_front();
                };

                for (std::size_t fi = start_frame; fi < info.seek_entries.size(); ++fi) {
                    if (pending.size() >= max_queue_size) {
                        drain_one();
                    }
                    tracezl::FrameData frame;
                    tracezl::ContainerReader::readFrameAt(in, info.header, info.seek_entries[fi],
                                                          static_cast<std::uint32_t>(fi), frame);
                    const std::uint32_t uncomp_instrs = frame.uncomp_instrs;
                    pending.push_back(PendingFrame{
                        uncomp_instrs,
                        pool.submit([frame_data = std::move(frame.openzl_frame),
                                     uncomp_instrs](DecompressWorkerState& state) -> std::string {
                            return decodeFrameBounded(*state.dctx, frame_data, uncomp_instrs);
                        })});
                }
                while (!pending.empty()) {
                    drain_one();
                }
            }
            output.commit();
            if (!quiet) {
                std::cerr << "Decompressed " << emitted_instrs << " instructions (" << emitted_bytes
                          << " bytes) after skipping " << skip_instructions << "\n";
            }
            return;
        }
        input.stream().clear();
        input.stream().seekg(0, std::ios::beg);
    }

    tracezl::ContainerReader reader(input.stream());
    const tracezl::StreamHeader& header = reader.readHeader();
    if (header.schema_id != tracezl::kSchemaChampsimStd64B ||
        header.record_size != tracezl::kRecordSizeChampsimStd64B) {
        throw std::runtime_error("Unsupported container schema or record size: schema_id=" +
                                 std::to_string(header.schema_id) +
                                 ", record_size=" + std::to_string(header.record_size));
    }

    std::uint64_t total_bytes = 0;
    std::uint64_t total_instrs = 0;
    std::uint64_t remaining_skip = skip_instructions;

    if (num_threads == 1) {
        // Zero-allocation single-threaded fast path: avoids worker thread pool,
        // std::future synchronization, and per-frame std::string heap churn.
        DecompressWorkerState state;
        std::vector<char> decode_buf;
        tracezl::FrameData frame;
        for (;;) {
            const tracezl::ReadStatus status = reader.readNextFrame(frame);
            if (status == tracezl::kEos) {
                break;
            }
            const std::size_t expected =
                static_cast<std::size_t>(frame.uncomp_instrs) * kTraceRecordSize;
            if (decode_buf.size() < expected) {
                decode_buf.resize(expected);
            }
            decodeFrameIntoBuffer(*state.dctx, frame.openzl_frame,
                                  decode_buf.empty() ? nullptr : decode_buf.data(), expected);
            reader.updateStreamChecksum(decode_buf.data(), expected);
            std::size_t offset_bytes = 0;
            if (remaining_skip > 0) {
                const std::uint64_t drop =
                    std::min<std::uint64_t>(remaining_skip, frame.uncomp_instrs);
                offset_bytes = static_cast<std::size_t>(drop) * kTraceRecordSize;
                remaining_skip -= drop;
            }
            const std::size_t emit_len = expected - offset_bytes;
            output.write(decode_buf.data() + offset_bytes, emit_len);
            total_bytes += emit_len;
            total_instrs += emit_len / kTraceRecordSize;
        }
    } else {
        std::size_t effective_threads = 1;
        std::size_t max_queue_size = 1;
        computePoolBudget(num_threads, header.max_frame_uncomp_bytes, effective_threads,
                          max_queue_size);
        auto state_factory = []() { return DecompressWorkerState{}; };
        tracezl::WorkerPool<DecompressWorkerState> pool(effective_threads, state_factory,
                                                        max_queue_size);

        struct PendingFrame {
            std::uint32_t uncomp_instrs;
            std::future<std::string> future;
        };
        std::deque<PendingFrame> pending;

        auto drain_one = [&]() {
            PendingFrame& front = pending.front();
            std::string decoded = front.future.get();
            reader.updateStreamChecksum(decoded.data(), decoded.size());
            std::size_t offset_bytes = 0;
            if (remaining_skip > 0) {
                const std::uint64_t drop =
                    std::min<std::uint64_t>(remaining_skip, front.uncomp_instrs);
                offset_bytes = static_cast<std::size_t>(drop) * kTraceRecordSize;
                remaining_skip -= drop;
            }
            const std::size_t emit_len = decoded.size() - offset_bytes;
            output.write(decoded.data() + offset_bytes, emit_len);
            total_bytes += emit_len;
            total_instrs += emit_len / kTraceRecordSize;
            pending.pop_front();
        };

        for (;;) {
            if (pending.size() >= max_queue_size) {
                drain_one();
            }

            tracezl::FrameData frame;
            const tracezl::ReadStatus status = reader.readNextFrame(frame);
            if (status == tracezl::kEos) {
                break;
            }

            const std::uint32_t expected_instrs = frame.uncomp_instrs;
            pending.push_back(PendingFrame{
                expected_instrs,
                pool.submit([frame_data = std::move(frame.openzl_frame),
                             expected_instrs](DecompressWorkerState& state) -> std::string {
                    return decodeFrameBounded(*state.dctx, frame_data, expected_instrs);
                })});
        }

        while (!pending.empty()) {
            drain_one();
        }
    }

    reader.verifyStreamChecksum();

    if (verify_only || !input.isStdin()) {
        reader.requireEof();
    }

    output.commit();

    if (!quiet) {
        if (verify_only) {
            std::cerr << "Verified " << reader.totalFrames() << " frames, " << total_instrs
                      << " instructions (" << total_bytes << " bytes), XXH64=0x" << std::hex
                      << std::setw(16) << std::setfill('0') << reader.streamChecksum() << std::dec
                      << "\n";
        } else {
            std::cerr << "Decompressed " << total_instrs << " instructions (" << total_bytes
                      << " bytes)\n";
        }
    }
}

}  // namespace

void decompress_trace(const std::string& compressed_path, const std::string& output_path,
                      size_t num_threads, bool quiet, std::uint64_t skip_instructions) {
    runDecompressImpl(compressed_path, output_path, num_threads, quiet, false, skip_instructions);
}

void verify_trace(const std::string& compressed_path, size_t num_threads, bool quiet) {
    runDecompressImpl(compressed_path, "", num_threads, quiet, true, 0);
}

void inspect_trace(const std::string& compressed_path, bool verbose) {
    if (compressed_path == "-") {
        throw std::runtime_error("info requires a seekable file path (stdin '-' is not supported)");
    }
    std::ifstream in(compressed_path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot open compressed file: " + compressed_path);
    }
    const tracezl::StreamInfo info = tracezl::inspectContainer(in);
    const std::uint64_t rec_size = static_cast<std::uint64_t>(info.header.record_size);
    if (rec_size > 0 &&
        info.total_uncomp_instrs > std::numeric_limits<std::uint64_t>::max() / rec_size) {
        throw std::runtime_error("TZL1 uncompressed byte count overflow");
    }
    const std::uint64_t uncomp_bytes = info.total_uncomp_instrs * rec_size;
    const double ratio =
        info.file_size > 0 ? static_cast<double>(uncomp_bytes) / static_cast<double>(info.file_size)
                           : 0.0;
    const double bpi = info.total_uncomp_instrs > 0
                           ? static_cast<double>(info.file_size) * 8.0 /
                                 static_cast<double>(info.total_uncomp_instrs)
                           : 0.0;

    errno = 0;
    std::cout << "File: " << compressed_path << "\n";
    std::cout << "Container: TZL1 v" << info.header.version << "\n";
    std::cout << "Schema ID: " << info.header.schema_id
              << " (record size: " << info.header.record_size << " bytes)\n";
    std::cout << "Frames: " << info.total_frames << "\n";
    std::cout << "Instructions: " << info.total_uncomp_instrs << "\n";
    std::cout << "Uncompressed bytes: " << uncomp_bytes << "\n";
    std::cout << "Compressed bytes: " << info.file_size << "\n";
    std::cout << std::fixed << std::setprecision(3);
    std::cout << "Compression ratio: " << ratio << "x (" << bpi << " bits/instr)\n";
    std::cout << "Stream XXH64: 0x" << std::hex << std::setw(16) << std::setfill('0')
              << info.stream_checksum << std::dec << "\n";
    std::cout << "Seek index: "
              << (info.has_seek_index
                      ? ("present (" + std::to_string(info.seek_index_total_bytes) + " bytes)")
                      : "absent")
              << "\n";

    if (verbose && info.has_seek_index) {
        std::cout << "\nFrame table:\n";
        std::uint64_t start_instr = 0;
        for (std::size_t i = 0; i < info.seek_entries.size(); ++i) {
            const tracezl::SeekEntry& e = info.seek_entries[i];
            std::cout << "  [" << i << "] offset=" << e.file_offset
                      << " record_bytes=" << e.record_bytes << " instrs=" << e.uncomp_instrs
                      << " range=[" << start_instr << ", " << (start_instr + e.uncomp_instrs)
                      << ")\n";
            start_instr += e.uncomp_instrs;
        }
    }
    std::cout.flush();
    if (!std::cout) {
        tracezl::throwWriteFailure(errno, "Failed writing container info");
    }
}
