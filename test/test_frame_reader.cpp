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
#include "presets.h"
#include "test_helpers.h"

namespace {

std::vector<char> makeTraceBuffer(size_t numInstrs) {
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

std::string compressTraceBuffer(const std::vector<char>& traceData) {
    openzl::Compressor compressor;
    ZL_GraphID startGraph = tracezl::registerGraph(compressor, tracezl::defaultGshareConfig());
    compressor.selectStartingGraph(startGraph);
    compressor.setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);

    openzl::CCtx cctx;
    cctx.refCompressor(compressor);
    cctx.setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);
    cctx.setParameter(openzl::CParam::StickyParameters, 1);

    size_t bound = ZL_compressBound(traceData.size());
    std::string compressed(bound, '\0');
    ZL_Report res =
        ZL_CCtx_compress(cctx.get(), compressed.data(), bound, traceData.data(), traceData.size());
    size_t cSize = cctx.unwrap(res, "Test compression failed");
    compressed.resize(cSize);
    return compressed;
}

void test_empty_buffer() {
    auto result = tracezl::probeFrameBoundary(nullptr, 0);
    ASSERT_EQ(result.status, tracezl::FrameProbeResult::kNeedMoreData);

    char dummy = 0;
    result = tracezl::probeFrameBoundary(&dummy, 0);
    ASSERT_EQ(result.status, tracezl::FrameProbeResult::kNeedMoreData);
}

void test_tiny_buffer() {
    const char buf[4] = {0x01, 0x02, 0x03, 0x04};
    auto result = tracezl::probeFrameBoundary(buf, sizeof(buf));
    ASSERT_EQ(result.status, tracezl::FrameProbeResult::kNeedMoreData);
}

void test_garbage_data() {
    std::vector<char> buf(256, '\xff');
    auto result = tracezl::probeFrameBoundary(buf.data(), buf.size());
    ASSERT_EQ(result.status, tracezl::FrameProbeResult::kNeedMoreData);
}

void test_real_frame() {
    auto trace = makeTraceBuffer(100);
    std::string compressed = compressTraceBuffer(trace);
    ASSERT_TRUE(!compressed.empty());

    auto result = tracezl::probeFrameBoundary(compressed.data(), compressed.size());
    ASSERT_EQ(result.status, tracezl::FrameProbeResult::kOk);
    ASSERT_EQ(result.compressed_size, compressed.size());
}

void test_concatenated_frames() {
    auto trace1 = makeTraceBuffer(50);
    auto trace2 = makeTraceBuffer(80);
    std::string frame1 = compressTraceBuffer(trace1);
    std::string frame2 = compressTraceBuffer(trace2);

    std::string combined = frame1 + frame2;

    auto result1 = tracezl::probeFrameBoundary(combined.data(), combined.size());
    ASSERT_EQ(result1.status, tracezl::FrameProbeResult::kOk);
    ASSERT_EQ(result1.compressed_size, frame1.size());

    auto result2 = tracezl::probeFrameBoundary(combined.data() + frame1.size(),
                                               combined.size() - frame1.size());
    ASSERT_EQ(result2.status, tracezl::FrameProbeResult::kOk);
    ASSERT_EQ(result2.compressed_size, frame2.size());
}

void test_truncated_frame() {
    auto trace = makeTraceBuffer(100);
    std::string compressed = compressTraceBuffer(trace);
    ASSERT_TRUE(compressed.size() > 10u);

    bool foundNeedMore = false;
    bool foundOk = false;
    for (size_t len = 1; len <= compressed.size(); ++len) {
        auto result = tracezl::probeFrameBoundary(compressed.data(), len);
        if (result.status == tracezl::FrameProbeResult::kNeedMoreData) {
            foundNeedMore = true;
        } else if (result.status == tracezl::FrameProbeResult::kOk) {
            foundOk = true;
            ASSERT_EQ(result.compressed_size, compressed.size());
            break;
        }
    }
    ASSERT_TRUE(foundNeedMore);
    ASSERT_TRUE(foundOk);
}

}  // namespace

int main() {
    std::cout << "Running frame_reader unit tests:\n";
    TEST(empty_buffer);
    TEST(tiny_buffer);
    TEST(garbage_data);
    TEST(real_frame);
    TEST(concatenated_frames);
    TEST(truncated_frame);
    return testResult();
}
