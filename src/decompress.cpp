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
#include <string_view>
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
#include "config_wrapper.h"
#include "container.h"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_decompress.h"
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
            throw std::runtime_error("Cannot open compressed file: " + path);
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

    bool isStdout() const noexcept { return is_stdout_; }

    void write(const char* data, std::size_t size) {
        if (size == 0) {
            return;
        }
        errno = 0;
        stream_->write(data, static_cast<std::streamsize>(size));
        if (!*stream_) {
            failWrite();
        }
        if (is_stdout_) {
            errno = 0;
            stream_->flush();
            if (!*stream_) {
                failWrite();
            }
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

struct DecompressWorkerState {
    std::unique_ptr<openzl::DCtx> dctx;

    DecompressWorkerState() : dctx(std::make_unique<openzl::DCtx>()) {
        tracezl::registerGshareDecoder(*dctx);
    }

    DecompressWorkerState(DecompressWorkerState&&) noexcept = default;
    DecompressWorkerState& operator=(DecompressWorkerState&&) noexcept = default;
    DecompressWorkerState(const DecompressWorkerState&) = delete;
    DecompressWorkerState& operator=(const DecompressWorkerState&) = delete;
};

}  // namespace

void decompress_trace(const std::string& compressed_path, const std::string& output_path,
                      size_t num_threads, bool quiet) {
    if (num_threads == 0) {
        throw std::invalid_argument("Thread count must be at least 1");
    }

    if (!quiet) {
        std::cerr << "Decompressing " << compressed_path << " to " << output_path << " with "
                  << num_threads << " threads" << std::endl;
    }

    InputTarget input(compressed_path);
    OutputTarget output(output_path);

    tracezl::ContainerReader reader(input.stream());
    const tracezl::StreamHeader& header = reader.readHeader();
    if (header.schema_id != tracezl::kSchemaChampsimStd64B ||
        header.record_size != tracezl::kRecordSizeChampsimStd64B) {
        throw std::runtime_error("Unsupported container schema or record size: schema_id=" +
                                 std::to_string(header.schema_id) +
                                 ", record_size=" + std::to_string(header.record_size));
    }

    auto state_factory = []() { return DecompressWorkerState{}; };
    const std::size_t max_queue_size = num_threads * 2;
    tracezl::WorkerPool<DecompressWorkerState> pool(num_threads, state_factory, max_queue_size);

    struct PendingFrame {
        std::uint32_t uncomp_instrs;
        std::future<std::string> future;
    };
    std::deque<PendingFrame> pending;

    std::uint64_t total_bytes = 0;
    std::uint64_t total_instrs = 0;

    auto drain_one = [&]() {
        PendingFrame& front = pending.front();
        std::string decoded = front.future.get();
        const std::size_t expected =
            static_cast<std::size_t>(front.uncomp_instrs) * kTraceRecordSize;
        if (decoded.size() != expected) {
            throw std::runtime_error("Decoded frame size (" + std::to_string(decoded.size()) +
                                     " bytes) does not match declared instruction count (" +
                                     std::to_string(front.uncomp_instrs) + " instructions)");
        }
        reader.updateStreamChecksum(decoded.data(), decoded.size());
        output.write(decoded.data(), decoded.size());
        total_bytes += decoded.size();
        total_instrs += front.uncomp_instrs;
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
        std::vector<std::uint8_t> frame_bytes = std::move(frame.openzl_frame);
        pending.push_back(PendingFrame{
            expected_instrs, pool.submit([frame_data = std::move(frame_bytes), expected_instrs](
                                             DecompressWorkerState& state) -> std::string {
                const char* data_ptr =
                    frame_data.empty() ? "" : reinterpret_cast<const char*>(frame_data.data());
                const std::string_view view(data_ptr, frame_data.size());
                std::string decoded = state.dctx->decompressSerial(view);
                const std::size_t expected =
                    static_cast<std::size_t>(expected_instrs) * kTraceRecordSize;
                if (decoded.size() != expected) {
                    throw std::runtime_error("Decoded frame size mismatch: expected " +
                                             std::to_string(expected) + " bytes, got " +
                                             std::to_string(decoded.size()));
                }
                return decoded;
            })});
    }

    while (!pending.empty()) {
        drain_one();
    }

    reader.verifyStreamChecksum();

    if (compressed_path != "-") {
        reader.requireEof();
    }

    output.commit();

    if (!quiet) {
        std::cerr << "Decompressed " << total_instrs << " instructions (" << total_bytes
                  << " bytes)" << std::endl;
    }
}
