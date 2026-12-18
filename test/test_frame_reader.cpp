#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "frame_reader.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/zl_compress.h"

// Helper: create a minimal trace buffer of N instructions filled with test patterns.
// Uses vector<trace_instr_format_t> to guarantee proper alignment for uint64_t fields.
static std::vector<char> makeTraceBuffer(size_t numInstrs) {
    std::vector<trace_instr_format_t> instrs(numInstrs);
    for (size_t i = 0; i < numInstrs; ++i) {
        instrs[i] = {};
        instrs[i].ip = 0x400000 + i * 4;
        instrs[i].is_branch = (i % 5 == 0) ? 1 : 0;
        instrs[i].branch_taken = (i % 10 == 0) ? 1 : 0;
        instrs[i].destination_registers[0] = static_cast<uint8_t>(i % 16);
        instrs[i].source_registers[0] = static_cast<uint8_t>((i + 1) % 16);
    }
    const char* raw = reinterpret_cast<const char*>(instrs.data());
    return std::vector<char>(raw, raw + numInstrs * kTraceRecordSize);
}

// Helper: compress a trace buffer into a single OpenZL frame
static std::string compressTraceBuffer(const std::vector<char>& traceData) {
    openzl::Compressor compressor;
    ZL_GraphID startGraph = tracezl::registerGraph(compressor, tracezl::defaultGshareConfig());
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(compressor.get(), startGraph),
                   "Failed to select starting graph in test");

    openzl::CCtx cctx;
    cctx.refCompressor(compressor);
    cctx.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
    cctx.setParameter(openzl::CParam::StickyParameters, 1);

    size_t bound = ZL_compressBound(traceData.size());
    std::string compressed(bound, '\0');
    ZL_Report res =
        ZL_CCtx_compress(cctx.get(), compressed.data(), bound, traceData.data(), traceData.size());
    size_t cSize = cctx.unwrap(res, "Test compression failed");
    compressed.resize(cSize);
    return compressed;
}

// Test: empty/null buffer returns kNeedMoreData
void testEmptyBuffer() {
    auto result = tracezl::probeFrameBoundary(nullptr, 0);
    assert(result.status == tracezl::FrameProbeResult::kNeedMoreData);

    char dummy = 0;
    result = tracezl::probeFrameBoundary(&dummy, 0);
    assert(result.status == tracezl::FrameProbeResult::kNeedMoreData);

    std::cout << "  testEmptyBuffer: passed" << std::endl;
}

// Test: a very small buffer returns kNeedMoreData
void testTinyBuffer() {
    char buf[4] = {0x01, 0x02, 0x03, 0x04};
    auto result = tracezl::probeFrameBoundary(buf, sizeof(buf));
    assert(result.status == tracezl::FrameProbeResult::kNeedMoreData);
    std::cout << "  testTinyBuffer: passed" << std::endl;
}

// Test: garbage data returns kNeedMoreData (caller decides corruption after EOF)
void testGarbageData() {
    std::vector<char> buf(256, '\xff');
    auto result = tracezl::probeFrameBoundary(buf.data(), buf.size());
    assert(result.status == tracezl::FrameProbeResult::kNeedMoreData);
    std::cout << "  testGarbageData: passed" << std::endl;
}

// Test: a real compressed frame is correctly probed with exact size
void testRealFrame() {
    auto trace = makeTraceBuffer(100);
    std::string compressed = compressTraceBuffer(trace);
    assert(!compressed.empty());

    auto result = tracezl::probeFrameBoundary(compressed.data(), compressed.size());
    assert(result.status == tracezl::FrameProbeResult::kOk);
    assert(result.compressed_size == compressed.size());

    std::cout << "  testRealFrame: passed (frame size=" << compressed.size() << ")" << std::endl;
}

// Test: two concatenated frames are probed correctly one at a time
void testConcatenatedFrames() {
    auto trace1 = makeTraceBuffer(50);
    auto trace2 = makeTraceBuffer(80);
    std::string frame1 = compressTraceBuffer(trace1);
    std::string frame2 = compressTraceBuffer(trace2);

    // Concatenate
    std::string combined = frame1 + frame2;

    // Probe first frame
    auto result1 = tracezl::probeFrameBoundary(combined.data(), combined.size());
    assert(result1.status == tracezl::FrameProbeResult::kOk);
    assert(result1.compressed_size == frame1.size());

    // Probe second frame at offset
    auto result2 = tracezl::probeFrameBoundary(combined.data() + frame1.size(),
                                               combined.size() - frame1.size());
    assert(result2.status == tracezl::FrameProbeResult::kOk);
    assert(result2.compressed_size == frame2.size());

    std::cout << "  testConcatenatedFrames: passed (frame1=" << frame1.size()
              << ", frame2=" << frame2.size() << ")" << std::endl;
}

// Test: truncated prefixes of a real frame return kNeedMoreData
void testTruncatedFrame() {
    auto trace = makeTraceBuffer(100);
    std::string compressed = compressTraceBuffer(trace);
    assert(compressed.size() > 10);

    // Try progressively larger prefixes until the full frame is available
    bool foundNeedMore = false;
    bool foundOk = false;
    for (size_t len = 1; len <= compressed.size(); ++len) {
        auto result = tracezl::probeFrameBoundary(compressed.data(), len);
        if (result.status == tracezl::FrameProbeResult::kNeedMoreData) {
            foundNeedMore = true;
        } else if (result.status == tracezl::FrameProbeResult::kOk) {
            foundOk = true;
            assert(result.compressed_size == compressed.size());
            break;
        }
    }
    assert(foundNeedMore);
    assert(foundOk);

    std::cout << "  testTruncatedFrame: passed" << std::endl;
}

int main() {
    std::cout << "Running frame_reader unit tests..." << std::endl;
    testEmptyBuffer();
    testTinyBuffer();
    testGarbageData();
    testRealFrame();
    testConcatenatedFrames();
    testTruncatedFrame();
    std::cout << "All frame_reader tests passed." << std::endl;
    return 0;
}
