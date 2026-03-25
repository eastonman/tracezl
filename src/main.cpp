#include <CLI/CLI.hpp>
#include <iostream>
#include <string>
#include <thread>

#include "champsim_trace.h"
#include "compressor.h"

namespace {

void validateThreads(size_t num_threads) {
    if (num_threads == 0) {
        throw std::runtime_error("Thread count must be at least 1");
    }
}

void validateChunkSize(size_t chunk_size) {
    if (chunk_size == 0) {
        throw std::runtime_error("Chunk size must be greater than 0");
    }
    if (chunk_size < kTraceRecordSize) {
        throw std::runtime_error("Chunk size must be at least " +
                                 std::to_string(kTraceRecordSize) + " bytes (one trace record)");
    }
}

}  // namespace

int main(int argc, char** argv) {
    CLI::App app{"tracezl - Trace Compression Tool using OpenZL"};
    app.require_subcommand(1);

    std::string trace_path;
    std::string config_path;
    std::string output_path;
    std::string compressed_path;
    size_t chunk_size = 100 * 1024 * 1024;
    size_t num_threads = std::thread::hardware_concurrency();
    if (num_threads == 0) num_threads = 4;

    // Train
    bool no_gshare = false;
    auto train = app.add_subcommand("train", "Train the compressor model");
    train->add_option("trace_file", trace_path, "Path to the input trace file")->required();
    train->add_option("output_config", config_path, "Path to save the output configuration")
        ->required();
    train->add_option("-t,--threads", num_threads,
                      "Number of threads to use (default: hardware concurrency)");
    train->add_flag("--no-gshare", no_gshare, "Disable gshare branch predictor (baseline mode)");
    train->callback([&]() {
        try {
            validateThreads(num_threads);
            train_compressor(trace_path, config_path, num_threads, !no_gshare);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            exit(1);
        }
    });

    // Compress
    auto compress = app.add_subcommand("compress", "Compress a trace file");
    compress->add_option("trace_file", trace_path, "Path to the input trace file")->required();
    compress->add_option("output_file", output_path, "Path to save the compressed output")
        ->required();
    compress->add_option("config_file", config_path, "Path to the configuration file")->required();
    compress->add_option("-s,--chunk-size", chunk_size, "Chunk size in bytes (default: 100MB)");
    compress->add_option("-t,--threads", num_threads,
                         "Number of threads to use (default: hardware concurrency)");
    compress->callback([&]() {
        try {
            validateThreads(num_threads);
            validateChunkSize(chunk_size);
            compress_trace(trace_path, output_path, config_path, chunk_size, num_threads);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            exit(1);
        }
    });

    // Decompress
    auto decompress = app.add_subcommand("decompress", "Decompress a trace file");
    decompress->add_option("compressed_file", compressed_path, "Path to the compressed input file")
        ->required();
    decompress->add_option("output_file", output_path, "Path to save the decompressed trace")
        ->required();
    decompress->add_option("config_file", config_path, "Path to the configuration file")
        ->required();
    decompress->add_option("-s,--chunk-size", chunk_size, "Chunk size in bytes (default: 100MB)");
    decompress->add_option("-t,--threads", num_threads,
                           "Number of threads to use (default: hardware concurrency)");
    decompress->callback([&]() {
        try {
            validateThreads(num_threads);
            // Decompress allows any positive chunk size (no record-alignment needed)
            if (chunk_size == 0) {
                throw std::runtime_error("Chunk size must be greater than 0");
            }
            decompress_trace(compressed_path, output_path, config_path, chunk_size, num_threads);
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            exit(1);
        }
    });

    CLI11_PARSE(app, argc, argv);

    return 0;
}
