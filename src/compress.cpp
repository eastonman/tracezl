#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "container.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/zl_compress.h"
#include "worker_pool.h"

namespace {

std::string tempPathFor(const std::string& path) {
#if defined(_WIN32)
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(::getpid());
#endif
    return path + ".tmp." + std::to_string(pid);
}

class InputTarget {
public:
    explicit InputTarget(const std::string& path) {
        if (path == "-") {
            stream_ = &std::cin;
#if defined(_WIN32)
            _setmode(_fileno(stdin), _O_BINARY);
#endif
            return;
        }
        file_.open(path, std::ios::binary);
        if (!file_) {
            throw std::runtime_error("Cannot open trace file: " + path);
        }
        stream_ = &file_;
    }

    InputTarget(const InputTarget&) = delete;
    InputTarget& operator=(const InputTarget&) = delete;

    std::istream& stream() noexcept { return *stream_; }

private:
    std::ifstream file_;
    std::istream* stream_ = nullptr;
};

class OutputTarget {
public:
    explicit OutputTarget(const std::string& path) {
        if (path == "-") {
            is_stdout_ = true;
            stream_ = &std::cout;
#if defined(_WIN32)
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            return;
        }
        final_path_ = path;
        temp_path_ = tempPathFor(path);
        file_.open(temp_path_, std::ios::binary | std::ios::trunc);
        if (!file_) {
            throw std::runtime_error("Cannot open output file: " + temp_path_);
        }
        stream_ = &file_;
    }

    OutputTarget(const OutputTarget&) = delete;
    OutputTarget& operator=(const OutputTarget&) = delete;

    ~OutputTarget() {
        if (!committed_ && !temp_path_.empty()) {
            file_.close();
            std::remove(temp_path_.c_str());
        }
    }

    std::ostream& stream() noexcept { return *stream_; }
    bool isStdout() const noexcept { return is_stdout_; }

    void afterWrite() {
        if (is_stdout_) {
            errno = 0;
            stream_->flush();
        }
        if (!*stream_) {
            failWrite();
        }
    }

    void commit() {
        if (is_stdout_) {
            errno = 0;
            std::cout.flush();
            if (!std::cout) {
                failWrite();
            }
            committed_ = true;
            return;
        }
        file_.flush();
        if (!file_) {
            throw std::runtime_error("Failed flushing output file: " + temp_path_);
        }
        file_.close();
        if (file_.fail()) {
            throw std::runtime_error("Failed closing output file: " + temp_path_);
        }
        if (std::rename(temp_path_.c_str(), final_path_.c_str()) != 0) {
            throw std::runtime_error("Failed to replace output file '" + final_path_ +
                                     "': " + std::strerror(errno));
        }
        committed_ = true;
    }

private:
    [[noreturn]] void failWrite() {
        const int err = errno;
#if defined(EPIPE)
        if (err == EPIPE) {
            throw std::system_error(std::make_error_code(std::errc::broken_pipe),
                                    "stdout pipe closed");
        }
#endif
        std::string message = "Failed writing output";
        if (err != 0) {
            message += ": ";
            message += std::strerror(err);
        }
        throw std::runtime_error(message);
    }

    std::string final_path_;
    std::string temp_path_;
    std::ofstream file_;
    std::ostream* stream_ = nullptr;
    bool is_stdout_ = false;
    bool committed_ = false;
};

struct CompressWorkerState {
    std::unique_ptr<openzl::CCtx> cctx;
    std::vector<char> scratch;

    explicit CompressWorkerState(openzl::Compressor* compressor)
        : cctx(std::make_unique<openzl::CCtx>()) {
        cctx->refCompressor(*compressor);
        cctx->setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
        cctx->setParameter(openzl::CParam::StickyParameters, 1);
    }

    CompressWorkerState(CompressWorkerState&&) noexcept = default;
    CompressWorkerState& operator=(CompressWorkerState&&) noexcept = default;
    CompressWorkerState(const CompressWorkerState&) = delete;
    CompressWorkerState& operator=(const CompressWorkerState&) = delete;
};

}  // namespace

void compress_trace(const std::string& trace_path, const std::string& output_path,
                    const std::string& config_path, size_t chunk_size, size_t num_threads,
                    bool quiet) {
    if (num_threads == 0) {
        throw std::invalid_argument("Thread count must be at least 1");
    }

    std::size_t aligned_chunk = (chunk_size / kTraceRecordSize) * kTraceRecordSize;
    if (aligned_chunk == 0) {
        throw std::invalid_argument("Chunk size must be at least " +
                                    std::to_string(kTraceRecordSize) + " bytes");
    }
    const std::size_t max_frame = static_cast<std::size_t>(tracezl::kDefaultMaxFrameUncompBytes);
    if (aligned_chunk > max_frame) {
        aligned_chunk = (max_frame / kTraceRecordSize) * kTraceRecordSize;
    }

    if (!quiet) {
        std::cerr << "Compressing " << trace_path << " with " << num_threads << " threads"
                  << std::endl;
    }

    std::string config_data = tracezl::loadBinaryFile(config_path, "config file");
    tracezl::GshareConfig gshare_cfg;
    std::string openzl_blob = tracezl::unwrapConfig(config_data, gshare_cfg);
    std::unique_ptr<openzl::Compressor> compressor =
        tracezl::createCompressorFromSerialized(openzl_blob, gshare_cfg);
    compressor->setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    InputTarget input(trace_path);
    OutputTarget output(output_path);

    tracezl::ContainerWriter writer(output.stream());
    writer.writeHeader();
    output.afterWrite();

    openzl::Compressor* raw_compressor = compressor.get();
    auto state_factory = [raw_compressor]() { return CompressWorkerState(raw_compressor); };

    const std::size_t max_queue_size = num_threads * 2;
    tracezl::WorkerPool<CompressWorkerState> pool(num_threads, state_factory, max_queue_size);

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

        std::unique_ptr<char[]> raw(new char[aligned_chunk]);
        in.read(raw.get(), static_cast<std::streamsize>(aligned_chunk));
        const std::streamsize got = in.gcount();
        if (got == 0) {
            if (in.bad()) {
                throw std::runtime_error("Failed reading trace input");
            }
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
                if (state.scratch.size() < bound) {
                    state.scratch.resize(bound);
                }
                ZL_Report res = ZL_CCtx_compress(state.cctx->get(), state.scratch.data(), bound,
                                                 raw_buffer.get(), raw_size);
                const std::size_t csize = state.cctx->unwrap(res, "Compression failed");
                const auto* out = reinterpret_cast<const std::uint8_t*>(state.scratch.data());
                return std::vector<std::uint8_t>(out, out + csize);
            })});

        if (in.bad()) {
            throw std::runtime_error("Failed reading trace input");
        }
        if (in.eof()) {
            break;
        }
        if (in.fail()) {
            throw std::runtime_error("Failed reading trace input");
        }
    }

    while (!pending.empty()) {
        drain_one();
    }

    writer.writeEosTrailer();
    output.afterWrite();
    output.commit();

    if (!quiet) {
        std::cerr << "Compressed " << writer.framesWritten() << " frames, "
                  << writer.totalUncompInstrsWritten() << " instructions" << std::endl;
    }
}
