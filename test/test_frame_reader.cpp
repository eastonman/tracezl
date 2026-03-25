#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "frame_reader.h"

// Test that an empty buffer returns kNeedMoreData
void testEmptyBuffer() {
    auto result = tracezl::probeFrameBoundary(nullptr, 0);
    assert(result.status == tracezl::FrameProbeResult::kNeedMoreData);

    char dummy = 0;
    result = tracezl::probeFrameBoundary(&dummy, 0);
    assert(result.status == tracezl::FrameProbeResult::kNeedMoreData);

    std::cout << "  testEmptyBuffer: passed" << std::endl;
}

// Test that a very small buffer (< 8 bytes) returns kNeedMoreData
void testTinyBuffer() {
    char buf[4] = {0x01, 0x02, 0x03, 0x04};
    auto result = tracezl::probeFrameBoundary(buf, sizeof(buf));
    // With < 8 bytes, should return kNeedMoreData (header incomplete)
    assert(result.status == tracezl::FrameProbeResult::kNeedMoreData);
    std::cout << "  testTinyBuffer: passed" << std::endl;
}

// Test that random garbage with enough bytes returns kCorrupt
void testCorruptData() {
    // Fill with clearly invalid data that can't be a valid OpenZL frame header
    std::vector<char> buf(256, '\xff');
    auto result = tracezl::probeFrameBoundary(buf.data(), buf.size());
    // With 256 bytes of garbage, this should be kCorrupt (not kNeedMoreData)
    assert(result.status == tracezl::FrameProbeResult::kCorrupt);
    std::cout << "  testCorruptData: passed" << std::endl;
}

int main() {
    std::cout << "Running frame_reader unit tests..." << std::endl;
    testEmptyBuffer();
    testTinyBuffer();
    testCorruptData();
    std::cout << "All frame_reader tests passed." << std::endl;
    return 0;
}
