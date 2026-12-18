#pragma once

#include <cstddef>
#include <string>

void train_compressor(const std::string& trace_path, const std::string& config_path,
                      size_t num_threads, bool gshare_enabled = true);
void compress_trace(const std::string& trace_path, const std::string& output_path,
                    const std::string& config_path, size_t chunk_size, size_t num_threads,
                    bool quiet = false);
void decompress_trace(const std::string& compressed_path, const std::string& output_path,
                      size_t num_threads, bool quiet = false);
