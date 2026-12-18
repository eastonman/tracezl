#pragma once

#include <cstddef>
#include <fstream>
#include <iosfwd>
#include <string>

namespace tracezl {

// Throw std::system_error(broken_pipe) when errno is EPIPE, otherwise throw std::runtime_error.
[[noreturn]] void throwWriteFailure(int err, const char* context);

// Check whether an input stream supports seeking to end and back to its current position.
bool isSeekableStream(std::istream& in);

// RAII input wrapper supporting regular files and "-" (stdin in binary mode).
class InputTarget {
public:
    explicit InputTarget(const std::string& path, const char* label = "input file");

    InputTarget(const InputTarget&) = delete;
    InputTarget& operator=(const InputTarget&) = delete;

    std::istream& stream() noexcept { return *stream_; }
    bool isStdin() const noexcept { return is_stdin_; }

private:
    std::ifstream file_;
    std::istream* stream_ = nullptr;
    bool is_stdin_ = false;
};

// RAII output wrapper supporting "-" (stdout), non-regular targets (/dev/null, FIFOs),
// discard mode (verify), and atomic temp-file-plus-rename for regular files.
class OutputTarget {
public:
    explicit OutputTarget(const std::string& path, bool discard_output = false);

    OutputTarget(const OutputTarget&) = delete;
    OutputTarget& operator=(const OutputTarget&) = delete;

    ~OutputTarget();

    std::ostream& stream() noexcept { return *stream_; }
    bool isStdout() const noexcept { return is_stdout_; }

    void write(const char* data, std::size_t size);
    void afterWrite();
    void commit();

private:
    std::string final_path_;
    std::string temp_path_;
    std::ofstream file_;
    std::ostream* stream_ = nullptr;
    bool discard_ = false;
    bool is_stdout_ = false;
    bool direct_non_regular_ = false;
    bool committed_ = false;
};

}  // namespace tracezl
