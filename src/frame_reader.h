#pragma once

#include <cstddef>
#include <cstdint>

namespace tracezl {

// Result of probing a compressed frame in a buffer.
struct FrameProbeResult {
    enum Status {
        kOk,              // Frame found, compressed_size is valid
        kNeedMoreData,    // Buffer too small to determine frame boundary
        kCorrupt,         // Data is corrupt (not a valid frame header)
    };

    Status status;
    size_t compressed_size;  // Valid only when status == kOk
};

// Probe a buffer for the next OpenZL compressed frame boundary.
// Returns the compressed frame size if the header is readable,
// or a status indicating more data is needed or corruption was detected.
// This function does NOT perform any I/O.
FrameProbeResult probeFrameBoundary(const char* data, size_t available);

}  // namespace tracezl
