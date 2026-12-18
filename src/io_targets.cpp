#include "io_targets.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <system_error>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tracezl {

namespace {

std::atomic<unsigned long long> g_temp_counter{0};

std::string makeUniqueTempPath(const std::string& path) {
#if defined(_WIN32)
    const unsigned long long pid = static_cast<unsigned long long>(_getpid());
#else
    const unsigned long long pid = static_cast<unsigned long long>(::getpid());
#endif
    const unsigned long long seq = g_temp_counter.fetch_add(1, std::memory_order_relaxed);
    return path + ".tmp." + std::to_string(pid) + "." + std::to_string(seq);
}

#if !defined(_WIN32)
bool isExistingNonRegularFile(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return false;
    }
    return !S_ISREG(st.st_mode);
}

std::string createExclusiveTempFile(const std::string& final_path) {
    constexpr int kMaxAttempts = 64;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        std::string candidate = makeUniqueTempPath(final_path);
        const int flags = O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW;
        const int fd = ::open(candidate.c_str(), flags, 0666);
        if (fd >= 0) {
            ::close(fd);
            return candidate;
        }
        if (errno == EEXIST) {
            continue;
        }
        throw std::runtime_error("Cannot create temporary output file '" + candidate +
                                 "': " + std::strerror(errno));
    }
    throw std::runtime_error("Failed to create unique temporary output file for: " + final_path);
}
#endif

}  // namespace

[[noreturn]] void throwWriteFailure(int err, const char* context) {
#if defined(EPIPE)
    if (err == EPIPE) {
        throw std::system_error(std::make_error_code(std::errc::broken_pipe), "stdout pipe closed");
    }
#endif
    std::string message = context != nullptr ? context : "Failed writing output";
    if (err != 0) {
        message += ": ";
        message += std::strerror(err);
    }
    throw std::runtime_error(message);
}

bool isSeekableStream(std::istream& in) {
    const std::ios::iostate saved_state = in.rdstate();
    in.clear();
    const std::streampos orig = in.tellg();
    if (!in || orig == std::streampos(-1)) {
        in.clear(saved_state);
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streampos end_pos = in.tellg();
    if (!in || end_pos == std::streampos(-1)) {
        in.clear(saved_state);
        return false;
    }
    in.seekg(orig);
    const bool ok = static_cast<bool>(in);
    in.clear(saved_state);
    return ok;
}

InputTarget::InputTarget(const std::string& path, const char* label) {
    if (path == "-") {
        is_stdin_ = true;
        stream_ = &std::cin;
#if defined(_WIN32)
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        return;
    }
    file_.open(path, std::ios::binary);
    if (!file_) {
        throw std::runtime_error(std::string("Cannot open ") + label + ": " + path);
    }
    stream_ = &file_;
}

OutputTarget::OutputTarget(const std::string& path, bool discard_output)
    : discard_(discard_output) {
    if (discard_) {
        committed_ = true;
        return;
    }
    if (path == "-") {
        is_stdout_ = true;
        stream_ = &std::cout;
#if defined(_WIN32)
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        return;
    }
    final_path_ = path;
#if !defined(_WIN32)
    if (isExistingNonRegularFile(path)) {
        direct_non_regular_ = true;
        file_.open(path, std::ios::binary | std::ios::out);
        if (!file_) {
            throw std::runtime_error("Cannot open output path: " + path);
        }
        stream_ = &file_;
        return;
    }
    temp_path_ = createExclusiveTempFile(path);
#else
    temp_path_ = makeUniqueTempPath(path);
#endif
    file_.open(temp_path_, std::ios::binary | std::ios::trunc);
    if (!file_) {
        const int err = errno;
        std::remove(temp_path_.c_str());
        temp_path_.clear();
        throw std::runtime_error("Cannot open temporary output file for '" + path +
                                 "': " + std::strerror(err));
    }
    stream_ = &file_;
}

OutputTarget::~OutputTarget() {
    if (!committed_ && !temp_path_.empty()) {
        file_.close();
        std::remove(temp_path_.c_str());
    }
}

void OutputTarget::write(const char* data, std::size_t size) {
    if (discard_ || size == 0) {
        return;
    }
    errno = 0;
    stream_->write(data, static_cast<std::streamsize>(size));
    if (!*stream_) {
        throwWriteFailure(errno, "Failed writing output");
    }
    if (is_stdout_) {
        errno = 0;
        stream_->flush();
        if (!*stream_) {
            throwWriteFailure(errno, "Failed flushing stdout");
        }
    }
}

void OutputTarget::afterWrite() {
    if (discard_) {
        return;
    }
    if (!*stream_) {
        throwWriteFailure(errno, "Failed writing output");
    }
    if (is_stdout_) {
        errno = 0;
        stream_->flush();
        if (!*stream_) {
            throwWriteFailure(errno, "Failed flushing stdout");
        }
    }
}

void OutputTarget::commit() {
    if (discard_) {
        return;
    }
    if (is_stdout_) {
        errno = 0;
        std::cout.flush();
        if (!std::cout) {
            throwWriteFailure(errno, "Failed flushing stdout");
        }
        committed_ = true;
        return;
    }
    errno = 0;
    file_.flush();
    if (!file_) {
        throwWriteFailure(errno, "Failed flushing output file");
    }
    errno = 0;
    file_.close();
    if (file_.fail()) {
        throwWriteFailure(errno, "Failed closing output file");
    }
    if (direct_non_regular_) {
        committed_ = true;
        return;
    }
#if defined(_WIN32)
    if (!MoveFileExA(temp_path_.c_str(), final_path_.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        throw std::runtime_error("Failed to replace output file '" + final_path_ + "'");
    }
#else
    if (std::rename(temp_path_.c_str(), final_path_.c_str()) != 0) {
        throw std::runtime_error("Failed to replace output file '" + final_path_ +
                                 "': " + std::strerror(errno));
    }
#endif
    committed_ = true;
}

}  // namespace tracezl
