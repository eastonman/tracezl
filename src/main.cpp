#include <CLI/CLI.hpp>
#include <cctype>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>

#include "champsim_trace.h"
#include "compressor.h"
#include "openzl/zl_compress.h"

#ifndef TRACEZL_VERSION
#define TRACEZL_VERSION "unknown"
#endif

#ifndef TRACEZL_BUILD_TYPE
#define TRACEZL_BUILD_TYPE "unknown"
#endif

#ifndef TRACEZL_COMPILER_ID
#define TRACEZL_COMPILER_ID "unknown"
#endif

namespace {

std::size_t defaultThreadCount() {
    const unsigned int hardware_threads = std::thread::hardware_concurrency();
    return hardware_threads == 0 ? 1 : static_cast<std::size_t>(hardware_threads);
}

void validateThreads(std::size_t num_threads) {
    if (num_threads == 0) {
        throw std::runtime_error("Thread count must be at least 1");
    }
}

void validateChunkSize(std::size_t chunk_size) {
    if (chunk_size == 0) {
        throw std::runtime_error("Chunk size must be greater than 0");
    }
    if (chunk_size < kTraceRecordSize) {
        throw std::runtime_error("Chunk size must be at least " + std::to_string(kTraceRecordSize) +
                                 " bytes (one trace record)");
    }
}

std::size_t parseByteSize(const std::string& text) {
    if (text.empty()) {
        throw std::runtime_error("Invalid byte size: empty string");
    }

    std::size_t digits_end = 0;
    std::uint64_t value = 0;
    while (digits_end < text.size() &&
           std::isdigit(static_cast<unsigned char>(text[digits_end])) != 0) {
        const unsigned int digit = static_cast<unsigned int>(text[digits_end] - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) {
            throw std::runtime_error("Byte size is too large: " + text);
        }
        value = value * 10 + digit;
        ++digits_end;
    }
    if (digits_end == 0) {
        throw std::runtime_error("Invalid byte size: " + text);
    }

    std::string suffix = text.substr(digits_end);
    for (char& ch : suffix) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (!suffix.empty() && suffix.back() == 'b') {
        suffix.pop_back();
    }
    if (!suffix.empty() && suffix.back() == 'i') {
        suffix.pop_back();
    }

    std::uint64_t multiplier = 1;
    if (!suffix.empty()) {
        if (suffix.size() != 1) {
            throw std::runtime_error("Invalid byte size suffix: " + text);
        }
        switch (suffix[0]) {
            case 'k':
                multiplier = 1024ull;
                break;
            case 'm':
                multiplier = 1024ull * 1024ull;
                break;
            case 'g':
                multiplier = 1024ull * 1024ull * 1024ull;
                break;
            case 't':
                multiplier = 1024ull * 1024ull * 1024ull * 1024ull;
                break;
            default:
                throw std::runtime_error("Invalid byte size suffix: " + text);
        }
    }

    if (value > std::numeric_limits<std::size_t>::max() / multiplier) {
        throw std::runtime_error("Byte size is too large: " + text);
    }
    const std::uint64_t result = value * multiplier;
    if (result > std::numeric_limits<std::size_t>::max()) {
        throw std::runtime_error("Byte size is too large: " + text);
    }
    return static_cast<std::size_t>(result);
}

bool isBrokenPipe(const std::system_error& error) {
    return error.code() == std::make_error_code(std::errc::broken_pipe);
}

}  // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

#if defined(SIGPIPE)
    std::signal(SIGPIPE, SIG_IGN);
#endif

    std::ostringstream version;
    version << "tracezl " << TRACEZL_VERSION << "\n";
    version << "build type: " << TRACEZL_BUILD_TYPE << "\n";
    version << "compiler: " << TRACEZL_COMPILER_ID << "\n";
    version << "openzl max format version: " << ZL_MAX_FORMAT_VERSION << "\n";
#if defined(TRACEZL_HAS_TRAINING)
    version << "training: enabled\n";
#else
    version << "training: disabled\n";
#endif

    CLI::App app{"tracezl - Trace Compression Tool using OpenZL"};
    app.require_subcommand(1);
    app.set_version_flag("-V,--version", version.str());

    const std::size_t default_threads = defaultThreadCount();
    int exit_code = 0;

    std::string train_trace;
    std::string train_config;
    std::size_t train_threads = default_threads;
    bool no_gshare = false;

    auto* train = app.add_subcommand("train", "Train the compressor model");
#if defined(TRACEZL_HAS_TRAINING)
    train->add_option("trace_file", train_trace, "Path to the input trace file")->required();
    train->add_option("output_config", train_config, "Path to save the output configuration")
        ->required();
#else
    train->add_option("trace_file", train_trace, "Path to the input trace file");
    train->add_option("output_config", train_config, "Path to save the output configuration");
#endif
    train->add_option("-t,--threads", train_threads,
                      "Number of threads to use (default: hardware concurrency)");
    train->add_flag("--no-gshare", no_gshare, "Disable gshare branch predictor (baseline mode)");
    train->callback([&]() {
#if defined(TRACEZL_HAS_TRAINING)
        try {
            validateThreads(train_threads);
            train_compressor(train_trace, train_config, train_threads, !no_gshare);
        } catch (const std::system_error& e) {
            if (isBrokenPipe(e)) {
                exit_code = 141;
                return;
            }
            std::cerr << "Error: " << e.what() << "\n";
            exit_code = 1;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            exit_code = 1;
        }
#else
        std::cerr << "Error: training support is not enabled in this build.\n";
        exit_code = 1;
#endif
    });

    std::string compress_trace_file;
    std::string compress_output_file;
    std::string compress_config_file;
    std::string compress_chunk_size = "4M";
    std::size_t compress_threads = default_threads;
    bool compress_quiet = false;
    bool compress_stdout = false;

    auto* compress = app.add_subcommand("compress", "Compress a trace file");
    compress->add_option("trace_file", compress_trace_file, "Path to the input trace file")
        ->required();
    compress->add_option("output_file", compress_output_file,
                         "Path to save the compressed output (omit with -c/--stdout)");
    compress->add_option("config_file", compress_config_file, "Path to the configuration file");
    compress->add_option("-o,--output", compress_output_file,
                         "Path to save the compressed output (use - for stdout)");
    compress->add_option("--config", compress_config_file, "Path to the configuration file");
    compress->add_option("-s,--chunk-size", compress_chunk_size,
                         "Chunk size in bytes or with K/M/G suffix (default: 4MiB)");
    compress->add_option("-t,--threads", compress_threads,
                         "Number of threads to use (default: hardware concurrency)");
    compress->add_flag("-q,--quiet", compress_quiet, "Suppress status output");
    compress->add_flag("-c,--stdout", compress_stdout, "Write compressed output to stdout");
    compress->callback([&]() {
        try {
            validateThreads(compress_threads);
            const std::size_t chunk_size = parseByteSize(compress_chunk_size);
            validateChunkSize(chunk_size);
            if (compress_stdout && compress_config_file.empty() && !compress_output_file.empty()) {
                compress_config_file = compress_output_file;
                compress_output_file.clear();
            }
            const bool to_stdout = compress_stdout || compress_output_file == "-";
            if (!to_stdout && compress_output_file.empty()) {
                throw std::runtime_error("Output file is required unless --stdout is used");
            }
            if (compress_config_file.empty()) {
                throw std::runtime_error("Configuration file is required");
            }
            const std::string output = to_stdout ? std::string("-") : compress_output_file;
            compress_trace(compress_trace_file, output, compress_config_file, chunk_size,
                           compress_threads, compress_quiet);
        } catch (const std::system_error& e) {
            if (isBrokenPipe(e)) {
                exit_code = 141;
                return;
            }
            std::cerr << "Error: " << e.what() << "\n";
            exit_code = 1;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            exit_code = 1;
        }
    });

    std::string decompress_input_file;
    std::string decompress_output_file;
    std::size_t decompress_threads = default_threads;
    bool decompress_quiet = false;
    bool decompress_stdout = false;

    auto* decompress = app.add_subcommand("decompress", "Decompress a trace file");
    decompress
        ->add_option("compressed_file", decompress_input_file, "Path to the compressed input file")
        ->required();
    decompress->add_option("output_file", decompress_output_file,
                           "Path to save the decompressed trace");
    CLI::Option* decompress_threads_opt =
        decompress->add_option("-t,--threads", decompress_threads,
                               "Number of threads to use (default: hardware concurrency)");
    decompress->add_flag("-q,--quiet", decompress_quiet, "Suppress status output");
    decompress->add_flag("-c,--stdout", decompress_stdout, "Write decompressed output to stdout");
    decompress->callback([&]() {
        try {
            const bool to_stdout = decompress_stdout || decompress_output_file == "-";
            if (to_stdout) {
                if (decompress_threads_opt->count() == 0) {
                    decompress_threads = 1;
                }
            } else if (decompress_output_file.empty()) {
                throw std::runtime_error("Output file is required unless --stdout is used");
            }
            validateThreads(decompress_threads);
            const std::string output = to_stdout ? std::string("-") : decompress_output_file;
            decompress_trace(decompress_input_file, output, decompress_threads, decompress_quiet);
        } catch (const std::system_error& e) {
            if (isBrokenPipe(e)) {
                exit_code = 141;
                return;
            }
            std::cerr << "Error: " << e.what() << "\n";
            exit_code = 1;
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            exit_code = 1;
        }
    });

    try {
        app.parse(argc, argv);
    } catch (const CLI::ParseError& e) {
        return app.exit(e);
    }

    return exit_code;
}
