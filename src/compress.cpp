#include <algorithm>
#include <cstdint>
#include <deque>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "container.h"
#include "fused_codec.h"
#include "io_targets.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/zl_compress.h"
#include "presets.h"
#include "worker_pool.h"

namespace {

constexpr std::size_t kInFlightMemBudgetBytes = 4ull * 1024ull * 1024ull * 1024ull;
constexpr std::size_t kLargeFrameThresholdBytes = 64ull * 1024ull * 1024ull;

struct CompressWorkerState {
    std::unique_ptr<openzl::CCtx> cctx;
    std::vector<char> scratch;

    explicit CompressWorkerState(openzl::Compressor* compressor)
        : cctx(std::make_unique<openzl::CCtx>()) {
        cctx->refCompressor(*compressor);
        cctx->setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);
        cctx->setParameter(openzl::CParam::StickyParameters, 1);
    }

    CompressWorkerState(CompressWorkerState&&) noexcept = default;
    CompressWorkerState& operator=(CompressWorkerState&&) noexcept = default;
    CompressWorkerState(const CompressWorkerState&) = delete;
    CompressWorkerState& operator=(const CompressWorkerState&) = delete;
};

std::unique_ptr<openzl::Compressor> loadCompressorFromConfigFile(const std::string& config_path) {
    const std::string config_data = tracezl::loadBinaryFile(config_path, "config file");
    if (tracezl::isFusedModel(config_data)) {
        const std::string payload = tracezl::unwrapFusedModel(config_data);
        auto comp = std::make_unique<openzl::Compressor>();
        tracezl::registerFusedEncoder(*comp, std::make_shared<tracezl::FusedMicroarchEncoder>(
                                                 tracezl::defaultFusedCodecConfig()));
        comp->deserialize(openzl::poly::string_view(payload.data(), payload.size()));
        comp->setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);
        return comp;
    }

    tracezl::GshareConfig gshare_cfg;
    const std::string openzl_blob = tracezl::unwrapConfig(config_data, gshare_cfg);
    std::unique_ptr<openzl::Compressor> compressor =
        tracezl::createCompressorFromSerialized(openzl_blob, gshare_cfg);
    compressor->setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);
    return compressor;
}

void compressWithCompressor(const std::string& trace_path, const std::string& output_path,
                            openzl::Compressor& compressor, size_t chunk_size, size_t num_threads,
                            bool quiet) {
    if (num_threads == 0) {
        throw std::invalid_argument("Thread count must be at least 1");
    }

    std::size_t aligned_chunk = (chunk_size / kTraceRecordSize) * kTraceRecordSize;
    if (aligned_chunk == 0) {
        throw std::invalid_argument("Chunk size must be at least " +
                                    std::to_string(kTraceRecordSize) + " bytes");
    }
    const std::size_t max_frame = static_cast<std::size_t>(tracezl::kMaxFrameUncompBytesHardCap);
    if (aligned_chunk > max_frame) {
        aligned_chunk = (max_frame / kTraceRecordSize) * kTraceRecordSize;
    }

    const std::size_t budget_frames =
        std::max<std::size_t>(1, kInFlightMemBudgetBytes / aligned_chunk);
    const std::size_t effective_threads = (aligned_chunk >= kLargeFrameThresholdBytes)
                                              ? std::min(num_threads, budget_frames)
                                              : num_threads;
    const std::size_t max_queue_size = std::max<std::size_t>(
        1, std::min(effective_threads * 2, (aligned_chunk >= kLargeFrameThresholdBytes)
                                               ? budget_frames
                                               : (effective_threads * 2)));

    if (!quiet) {
        std::cerr << "Compressing " << trace_path << " with " << effective_threads << " threads\n";
    }

    tracezl::InputTarget input(trace_path, "trace file");
    tracezl::OutputTarget output(output_path);

    tracezl::WriterConfig writer_cfg;
    writer_cfg.max_frame_uncomp_bytes = static_cast<std::uint32_t>(aligned_chunk);
    tracezl::ContainerWriter writer(output.stream(), writer_cfg);
    writer.writeHeader();
    output.afterWrite();

    openzl::Compressor* raw_compressor = &compressor;
    auto state_factory = [raw_compressor]() { return CompressWorkerState(raw_compressor); };

    tracezl::WorkerPool<CompressWorkerState> pool(effective_threads, state_factory, max_queue_size);

    struct PendingFrame {
        std::uint32_t uncomp_instrs;
        std::future<std::vector<std::uint8_t>> future;
    };
    std::deque<PendingFrame> pending;

    auto drain_one = [&]() {
        PendingFrame& front = pending.front();
        std::vector<std::uint8_t> compressed = front.future.get();
        writer.writeDataFrame(front.uncomp_instrs, compressed);
        output.afterWrite();
        pending.pop_front();
    };

    std::istream& in = input.stream();
    for (;;) {
        if (pending.size() >= max_queue_size) {
            drain_one();
        }

        auto raw = std::make_unique<char[]>(aligned_chunk);
        in.read(raw.get(), static_cast<std::streamsize>(aligned_chunk));
        const std::streamsize got = in.gcount();
        if (in.bad() || (in.fail() && !in.eof())) {
            throw std::runtime_error("Failed reading trace input");
        }
        if (got == 0) {
            break;
        }

        const std::size_t got_size = static_cast<std::size_t>(got);
        if (got_size % kTraceRecordSize != 0) {
            throw std::runtime_error("Trace input size is not a multiple of the record size (" +
                                     std::to_string(kTraceRecordSize) + " bytes)");
        }

        const std::uint32_t uncomp_instrs = static_cast<std::uint32_t>(got_size / kTraceRecordSize);
        writer.updateStreamChecksum(raw.get(), got_size);

        pending.push_back(PendingFrame{
            uncomp_instrs,
            pool.submit([raw_buffer = std::move(raw), raw_size = got_size](
                            CompressWorkerState& state) -> std::vector<std::uint8_t> {
                const std::size_t bound = ZL_compressBound(raw_size);
                char* dst = nullptr;
                std::unique_ptr<char[]> ephemeral_scratch;
                if (bound >= kLargeFrameThresholdBytes) {
                    ephemeral_scratch = std::make_unique<char[]>(bound);
                    dst = ephemeral_scratch.get();
                } else {
                    if (state.scratch.size() < bound) {
                        state.scratch.resize(bound);
                    }
                    dst = state.scratch.data();
                }
                ZL_Report res =
                    ZL_CCtx_compress(state.cctx->get(), dst, bound, raw_buffer.get(), raw_size);
                const std::size_t csize = state.cctx->unwrap(res, "Compression failed");
                const auto* out = reinterpret_cast<const std::uint8_t*>(dst);
                return std::vector<std::uint8_t>(out, out + csize);
            })});

        if (in.eof()) {
            break;
        }
    }

    while (!pending.empty()) {
        drain_one();
    }

    writer.writeSeekIndex();
    output.afterWrite();
    writer.writeEosTrailer();
    output.afterWrite();
    output.commit();

    if (!quiet) {
        std::cerr << "Compressed " << writer.framesWritten() << " frames, "
                  << writer.totalUncompInstrsWritten() << " instructions\n";
    }
}

}  // namespace

void compress_trace(const std::string& trace_path, const std::string& output_path,
                    const std::string& config_path, size_t chunk_size, size_t num_threads,
                    bool quiet) {
    std::unique_ptr<openzl::Compressor> compressor = loadCompressorFromConfigFile(config_path);
    compressWithCompressor(trace_path, output_path, *compressor, chunk_size, num_threads, quiet);
}

void compress_trace_with_preset(const std::string& trace_path, const std::string& output_path,
                                tracezl::CompressionPreset preset, size_t chunk_size,
                                size_t num_threads, bool quiet) {
    std::unique_ptr<openzl::Compressor> compressor = tracezl::createCompressorForPreset(preset);
    compressWithCompressor(trace_path, output_path, *compressor, chunk_size, num_threads, quiet);
}
