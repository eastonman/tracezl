#include <CLI/CLI.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "champsim_trace.h"
#include "compressor.h"
#include "openzl/zl_compress.h"
#include "presets.h"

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

constexpr std::size_t kDefaultMaxAutoThreads = 16;

std::size_t defaultThreadCount() {
    const unsigned int hardware_threads = std::thread::hardware_concurrency();
    if (hardware_threads == 0) {
        return 1;
    }
    return std::min<std::size_t>(static_cast<std::size_t>(hardware_threads),
                                 kDefaultMaxAutoThreads);
}

void validateThreads(std::size_t num_threads) {
    if (num_threads == 0) {
        throw std::runtime_error("Thread count must be at least 1");
    }
    if (num_threads > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
        throw std::runtime_error("Thread count exceeds maximum supported value");
    }
}

void validateChunkSize(std::size_t chunk_size) {
    if (chunk_size < kTraceRecordSize) {
        throw std::runtime_error("Chunk size must be at least " + std::to_string(kTraceRecordSize) +
                                 " bytes (one trace record)");
    }
    const std::size_t max_bytes = static_cast<std::size_t>(kMaxRecordsPerFrame * kTraceRecordSize);
    if (chunk_size > max_bytes) {
        throw std::runtime_error("Chunk size exceeds maximum supported frame size (" +
                                 std::to_string(max_bytes / (1024u * 1024u)) + " MiB)");
    }
}

void rejectInPlaceOverwrite(const std::string& input_path, const std::string& output_path) {
    if (input_path == "-" || output_path == "-" || output_path.empty()) {
        return;
    }
    std::error_code ec;
    if (std::filesystem::exists(output_path, ec) && !ec &&
        std::filesystem::exists(input_path, ec) && !ec &&
        std::filesystem::equivalent(input_path, output_path, ec) && !ec) {
        throw std::runtime_error("Refusing to overwrite input file in place: " + output_path);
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

    std::uint64_t multiplier = 1;
    if (suffix.empty() || suffix == "b") {
        multiplier = 1ull;
    } else if (suffix == "k" || suffix == "kb" || suffix == "kib") {
        multiplier = 1024ull;
    } else if (suffix == "m" || suffix == "mb" || suffix == "mib") {
        multiplier = 1024ull * 1024ull;
    } else if (suffix == "g" || suffix == "gb" || suffix == "gib") {
        multiplier = 1024ull * 1024ull * 1024ull;
    } else if (suffix == "t" || suffix == "tb" || suffix == "tib") {
        multiplier = 1024ull * 1024ull * 1024ull * 1024ull;
    } else {
        throw std::runtime_error("Invalid byte size suffix: " + text);
    }

    if (value > std::numeric_limits<std::size_t>::max() / multiplier) {
        throw std::runtime_error("Byte size is too large: " + text);
    }
    return static_cast<std::size_t>(value * multiplier);
}

bool isBrokenPipe(const std::system_error& error) {
    return error.code() == std::make_error_code(std::errc::broken_pipe);
}

template <typename Fn>
void runSubcommand(int& exit_code, Fn&& fn) {
    try {
        fn();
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
    version << "openzl format version: " << tracezl::kTracezlOpenzlFormatVersion
            << " (max: " << ZL_MAX_FORMAT_VERSION << ")\n";
#if defined(TRACEZL_HAS_TRAINING)
    version << "training: enabled\n";
#else
    version << "training: disabled\n";
#endif

    CLI::App app{"tracezl - ChampSim Trace Compression Tool using OpenZL"};
    app.require_subcommand(1);
    app.set_version_flag("-V,--version", version.str());

    const std::size_t default_threads = defaultThreadCount();
    int exit_code = 0;

    // train subcommand
    std::vector<std::string> train_traces;
    std::string train_config;
    std::size_t train_threads = default_threads;
    std::size_t train_time_secs = 30;
    double train_min_decomp_mibs = 500.0;
    bool legacy_gshare = false;
    bool no_gshare = false;

    auto* train = app.add_subcommand("train", "Train a custom OpenZL ACE compressor model");
    train->add_option("inputs", train_traces, "Training trace file(s)")->required();
    train->add_option("-o,--output", train_config, "Path to save the trained model")->required();
    train->add_option("-t,--threads", train_threads,
                      "Number of threads to use (default: min(hw cores, 16))");
    CLI::Option* time_opt = train->add_option("--time", train_time_secs,
                                              "Training time budget in seconds (default: 30)");
    CLI::Option* min_decomp_opt =
        train->add_option("--min-decomp-mibs", train_min_decomp_mibs,
                          "Minimum 1T decompression speed floor in MiB/s (default: 500)");
    CLI::Option* legacy_opt =
        train->add_flag("--legacy-gshare", legacy_gshare, "Train legacy 7-field gshare codec");
    CLI::Option* no_gshare_opt = train->add_flag(
        "--no-gshare", no_gshare, "Train legacy 7-field baseline codec without gshare");
    legacy_opt->excludes(no_gshare_opt);
    time_opt->excludes(legacy_opt);
    time_opt->excludes(no_gshare_opt);
    min_decomp_opt->excludes(legacy_opt);
    min_decomp_opt->excludes(no_gshare_opt);
    train->callback([&]() {
#if defined(TRACEZL_HAS_TRAINING)
        runSubcommand(exit_code, [&]() {
            validateThreads(train_threads);
            if (train_config.empty()) {
                throw std::runtime_error("Output model path cannot be empty");
            }
            if (train_time_secs == 0) {
                throw std::runtime_error("Training time budget must be at least 1 second");
            }
            if (!std::isfinite(train_min_decomp_mibs) || train_min_decomp_mibs < 0.0) {
                throw std::runtime_error(
                    "Minimum decompression speed must be a finite non-negative number");
            }
            for (const std::string& trace_path : train_traces) {
                rejectInPlaceOverwrite(trace_path, train_config);
            }
            if (legacy_gshare || no_gshare) {
                if (train_traces.size() > 1) {
                    throw std::runtime_error(
                        "Legacy gshare training accepts only a single input trace file");
                }
                train_compressor(train_traces[0], train_config, train_threads, !no_gshare);
            } else {
                train_fused_compressor(train_traces, train_config, train_threads, train_time_secs,
                                       train_min_decomp_mibs);
            }
        });
#else
        std::cerr << "Error: training support is not enabled in this build.\n";
        exit_code = 1;
#endif
    });

    // compress subcommand
    std::string compress_trace_file;
    std::string compress_output_pos;
    std::string compress_output_named;
    std::string compress_config_pos;
    std::string compress_config_named;
    std::string compress_preset = "default";
    std::string compress_chunk_size = "16M";
    std::size_t compress_threads = default_threads;
    bool compress_quiet = false;
    bool compress_stdout = false;

    auto* compress = app.add_subcommand("compress", "Compress a ChampSim trace to TZL1 (.tzl)");
    compress->add_option("trace_file", compress_trace_file, "Input trace file (or - for stdin)")
        ->required();
    CLI::Option* compress_out_pos_opt = compress->add_option(
        "output_file", compress_output_pos, "Output .tzl file (omit with -c/--stdout)");
    CLI::Option* compress_cfg_pos_opt = compress->add_option(
        "config_file", compress_config_pos, "Optional trained model file (overrides --preset)");
    CLI::Option* compress_out_named_opt = compress->add_option(
        "-o,--output", compress_output_named, "Output .tzl file (use - for stdout)");
    CLI::Option* compress_preset_opt =
        compress->add_option("-p,--preset", compress_preset,
                             "Built-in compression preset: fast, default, max (default: default)");
    CLI::Option* compress_cfg_named_opt = compress->add_option(
        "--config", compress_config_named, "Trained model file (overrides --preset)");
    compress->add_option("-s,--chunk-size", compress_chunk_size,
                         "Frame chunk size in bytes or K/M/G suffix (default: 16M, max: 512M)");
    compress->add_option("-t,--threads", compress_threads,
                         "Number of threads to use (default: min(hw cores, 16))");
    compress->add_flag("-q,--quiet", compress_quiet, "Suppress status output");
    CLI::Option* compress_stdout_opt =
        compress->add_flag("-c,--stdout", compress_stdout, "Write compressed output to stdout");
    compress_out_pos_opt->excludes(compress_out_named_opt);
    compress_cfg_pos_opt->excludes(compress_cfg_named_opt);
    compress_cfg_pos_opt->excludes(compress_out_named_opt);
    compress_stdout_opt->excludes(compress_out_pos_opt);
    compress_preset_opt->excludes(compress_cfg_named_opt);
    compress_preset_opt->excludes(compress_cfg_pos_opt);
    compress->callback([&]() {
        runSubcommand(exit_code, [&]() {
            validateThreads(compress_threads);
            const std::size_t chunk_size = parseByteSize(compress_chunk_size);
            validateChunkSize(chunk_size);
            const std::string output_file =
                !compress_output_named.empty() ? compress_output_named : compress_output_pos;
            const std::string config_file =
                !compress_config_named.empty() ? compress_config_named : compress_config_pos;
            if (compress_stdout && !output_file.empty() && output_file != "-") {
                throw std::runtime_error("Cannot specify both -c/--stdout and an output file path");
            }
            const bool to_stdout = compress_stdout || output_file == "-";
            if (!to_stdout && output_file.empty()) {
                throw std::runtime_error("Output file is required unless -c/--stdout is used");
            }
            const std::string output = to_stdout ? std::string("-") : output_file;
            rejectInPlaceOverwrite(compress_trace_file, output);
            if (!config_file.empty()) {
                compress_trace(compress_trace_file, output, config_file, chunk_size,
                               compress_threads, compress_quiet);
            } else {
                const tracezl::CompressionPreset preset = tracezl::parsePreset(compress_preset);
                compress_trace_with_preset(compress_trace_file, output, preset, chunk_size,
                                           compress_threads, compress_quiet);
            }
        });
    });

    // decompress subcommand
    std::string decompress_input_file;
    std::string decompress_output_pos;
    std::string decompress_output_named;
    std::size_t decompress_threads = default_threads;
    std::uint64_t decompress_skip_instrs = 0;
    bool decompress_quiet = false;
    bool decompress_stdout = false;

    auto* decompress = app.add_subcommand("decompress", "Decompress a TZL1 (.tzl) trace file");
    decompress
        ->add_option("compressed_file", decompress_input_file,
                     "Compressed .tzl file (or - for stdin)")
        ->required();
    CLI::Option* decompress_out_pos_opt = decompress->add_option(
        "output_file", decompress_output_pos, "Output raw trace file (omit with -c/--stdout)");
    CLI::Option* decompress_out_named_opt = decompress->add_option(
        "-o,--output", decompress_output_named, "Output raw trace file (use - for stdout)");
    CLI::Option* decompress_threads_opt = decompress->add_option(
        "-t,--threads", decompress_threads,
        "Number of threads (default: 1 with -c/--stdout, else min(hw cores, 16))");
    decompress->add_option("--skip-instructions", decompress_skip_instrs,
                           "Skip the first N instructions (uses SEEK_INDEX when available)");
    decompress->add_flag("-q,--quiet", decompress_quiet, "Suppress status output");
    CLI::Option* decompress_stdout_opt = decompress->add_flag(
        "-c,--stdout", decompress_stdout, "Write decompressed output to stdout");
    decompress_out_pos_opt->excludes(decompress_out_named_opt);
    decompress_stdout_opt->excludes(decompress_out_pos_opt);
    decompress->callback([&]() {
        runSubcommand(exit_code, [&]() {
            const std::string output_file =
                !decompress_output_named.empty() ? decompress_output_named : decompress_output_pos;
            if (decompress_stdout && !output_file.empty() && output_file != "-") {
                throw std::runtime_error("Cannot specify both -c/--stdout and an output file path");
            }
            const bool to_stdout = decompress_stdout || output_file == "-";
            if (to_stdout) {
                if (decompress_threads_opt->count() == 0) {
                    decompress_threads = 1;
                }
            } else if (output_file.empty()) {
                throw std::runtime_error("Output file is required unless -c/--stdout is used");
            }
            validateThreads(decompress_threads);
            const std::string output = to_stdout ? std::string("-") : output_file;
            rejectInPlaceOverwrite(decompress_input_file, output);
            decompress_trace(decompress_input_file, output, decompress_threads, decompress_quiet,
                             decompress_skip_instrs);
        });
    });

    // verify subcommand
    std::string verify_file;
    std::size_t verify_threads = default_threads;
    bool verify_quiet = false;

    auto* verify =
        app.add_subcommand("verify", "Decompress and verify all TZL1 checksums without output");
    verify->add_option("compressed_file", verify_file, "Compressed .tzl file (or - for stdin)")
        ->required();
    verify->add_option("-t,--threads", verify_threads,
                       "Number of threads to use (default: min(hw cores, 16))");
    verify->add_flag("-q,--quiet", verify_quiet, "Suppress status output");
    verify->callback([&]() {
        runSubcommand(exit_code, [&]() {
            validateThreads(verify_threads);
            verify_trace(verify_file, verify_threads, verify_quiet);
        });
    });

    // info subcommand
    std::string info_file;
    bool info_verbose = false;

    auto* info = app.add_subcommand("info", "Inspect TZL1 container metadata and seek index");
    info->add_option("compressed_file", info_file, "Compressed .tzl file")->required();
    info->add_flag("-v,--verbose", info_verbose, "Print per-frame seek table");
    info->callback(
        [&]() { runSubcommand(exit_code, [&]() { inspect_trace(info_file, info_verbose); }); });

    try {
        app.parse(argc, argv);
    } catch (const CLI::ParseError& e) {
        return app.exit(e);
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }

    return exit_code;
}
