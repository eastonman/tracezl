#pragma once

#include <fstream>
#include <stdexcept>
#include <string>

#include "champsim_trace.h"

namespace tracezl {

// Load a binary file into a string. Throws on failure.
inline std::string loadBinaryFile(const std::string& path, const std::string& description) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        throw std::runtime_error("Cannot open " + description + ": " + path);
    }
    size_t size = file.tellg();
    file.seekg(0);
    std::string data(size, '\0');
    file.read(&data[0], size);
    return data;
}

// Validate that a trace file size contains whole records. Throws on failure.
inline void validateTraceAlignment(size_t fileSize, const std::string& context) {
    if (fileSize == 0) {
        throw std::runtime_error(context + ": file is empty");
    }
    if (fileSize % kTraceRecordSize != 0) {
        throw std::runtime_error(context + ": file size (" + std::to_string(fileSize) +
                                 " bytes) is not a multiple of the record size (" +
                                 std::to_string(kTraceRecordSize) + " bytes). File may be corrupt.");
    }
}

// Open a file for reading. Throws on failure.
inline std::ifstream openInputFile(const std::string& path, const std::string& description) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        throw std::runtime_error("Cannot open " + description + ": " + path);
    }
    return file;
}

// Open a file for writing. Throws on failure.
inline std::ofstream openOutputFile(const std::string& path, const std::string& description) {
    std::ofstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Cannot open " + description + ": " + path);
    }
    return file;
}

}  // namespace tracezl
