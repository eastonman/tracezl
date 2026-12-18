#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "presets.h"

void train_compressor(const std::string& trace_path, const std::string& config_path,
                      size_t num_threads, bool gshare_enabled = true);

void train_fused_compressor(const std::vector<std::string>& trace_paths,
                            const std::string& config_path, size_t num_threads,
                            size_t max_time_secs = 30, double min_decomp_mibs = 500.0);

void compress_trace(const std::string& trace_path, const std::string& output_path,
                    const std::string& config_path, size_t chunk_size, size_t num_threads,
                    bool quiet = false);

void compress_trace_with_preset(const std::string& trace_path, const std::string& output_path,
                                tracezl::CompressionPreset preset, size_t chunk_size,
                                size_t num_threads, bool quiet = false);

void decompress_trace(const std::string& compressed_path, const std::string& output_path,
                      size_t num_threads, bool quiet = false, std::uint64_t skip_instructions = 0);

void verify_trace(const std::string& compressed_path, size_t num_threads, bool quiet = false);

void inspect_trace(const std::string& compressed_path, bool verbose = false);
