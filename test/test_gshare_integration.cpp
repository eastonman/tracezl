#include <cassert>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "config_wrapper.h"
#include "frame_reader.h"
#include "gshare_codec.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/cpp/Exception.hpp"
#include "openzl/zl_compress.h"

static int testsPassed = 0;
static int testsFailed = 0;

#define TEST(name)                                                   \
    do {                                                             \
        std::cout << "  " << #name << "... " << std::flush;         \
        try {                                                        \
            test_##name();                                           \
            std::cout << "PASS" << std::endl;                        \
            ++testsPassed;                                           \
        } catch (const std::exception& e) {                          \
            std::cout << "FAIL: " << e.what() << std::endl;          \
            ++testsFailed;                                           \
        }                                                            \
    } while (0)

static tracezl::GshareConfig makeConfig(uint8_t hb = 12) {
    return tracezl::defaultGshareConfig(hb);
}

static std::vector<char> makeTraceWithBranches(size_t numInstrs, bool allBranches = false) {
    std::vector<trace_instr_format_t> instrs(numInstrs);
    for (size_t i = 0; i < numInstrs; ++i) {
        instrs[i] = {};
        instrs[i].ip = 0x400000 + i * 4;
        instrs[i].is_branch = allBranches ? 1 : ((i % 3 == 0) ? 1 : 0);
        instrs[i].branch_taken = (i % 2 == 0) ? 1 : 0;
        instrs[i].destination_registers[0] = static_cast<uint8_t>(i % 16);
        instrs[i].source_registers[0] = static_cast<uint8_t>((i + 1) % 16);
        instrs[i].destination_memory[0] = 0x7FFF0000 + i * 64;
        instrs[i].source_memory[0] = 0x7FFF0000 + i * 128;
    }
    const char* raw = reinterpret_cast<const char*>(instrs.data());
    return std::vector<char>(raw, raw + numInstrs * kTraceRecordSize);
}

// Helper: setup compressor with config
static void setupCompressor(openzl::Compressor& comp, const tracezl::GshareConfig& cfg) {
    ZL_GraphID graph = tracezl::registerGraph(comp, cfg);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(comp.get(), graph), "select");
    comp.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
}

// Helper: compress data
static std::vector<char> compressData(openzl::Compressor& comp,
                                       const std::vector<char>& data) {
    openzl::CCtx cctx;
    cctx.refCompressor(comp);
    size_t bound = ZL_compressBound(data.size());
    std::vector<char> out(bound);
    size_t size = openzl::unwrap(
        ZL_CCtx_compress(cctx.get(), out.data(), out.size(),
                         data.data(), data.size()), "compress");
    out.resize(size);
    return out;
}

// Helper: decompress data
static std::string decompressData(const std::vector<char>& compressed,
                                   const tracezl::GshareConfig& cfg) {
    openzl::DCtx dctx;
    tracezl::registerGshareDecoder(dctx, cfg);
    return dctx.decompressSerial(std::string_view(compressed.data(), compressed.size()));
}

static bool roundTrip(const std::vector<char>& original, const tracezl::GshareConfig& cfg) {
    openzl::Compressor comp;
    setupCompressor(comp, cfg);
    auto compressed = compressData(comp, original);
    auto decompressed = decompressData(compressed, cfg);
    return decompressed.size() == original.size() &&
           std::memcmp(decompressed.data(), original.data(), original.size()) == 0;
}

// --- Tests ---

void test_roundtrip_mixed_records() {
    auto trace = makeTraceWithBranches(500, false);
    if (!roundTrip(trace, makeConfig())) {
        throw std::runtime_error("Round-trip failed for mixed records");
    }
}

void test_roundtrip_all_branches() {
    auto trace = makeTraceWithBranches(200, true);
    if (!roundTrip(trace, makeConfig())) {
        throw std::runtime_error("Round-trip failed for all-branch records");
    }
}

void test_identical_chunks_identical_output() {
    auto trace = makeTraceWithBranches(100, false);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);

    auto c1 = compressData(comp, trace);
    auto c2 = compressData(comp, trace);

    if (c1.size() != c2.size() || std::memcmp(c1.data(), c2.data(), c1.size()) != 0) {
        throw std::runtime_error("Identical input chunks produced different compressed output");
    }
}

void test_non_branch_preserved() {
    std::vector<trace_instr_format_t> instrs(100);
    for (size_t i = 0; i < 100; ++i) {
        instrs[i] = {};
        instrs[i].ip = 0x400000 + i * 4;
        instrs[i].is_branch = 0;
        instrs[i].branch_taken = 0;
        instrs[i].destination_registers[0] = static_cast<uint8_t>(i % 16);
    }
    const char* raw = reinterpret_cast<const char*>(instrs.data());
    std::vector<char> trace(raw, raw + 100 * kTraceRecordSize);
    if (!roundTrip(trace, makeConfig())) {
        throw std::runtime_error("Round-trip failed for non-branch records");
    }
}

void test_config_wrapper() {
    std::string fakeBlob = "fake_openzl_blob_data_here";
    tracezl::GshareConfig cfg = {true, 14, 2, tracezl::kResetPerFrame};

    std::string wrapped = tracezl::wrapConfig(fakeBlob, cfg);
    tracezl::GshareConfig recovered;
    std::string unwrapped = tracezl::unwrapConfig(wrapped, recovered);

    if (recovered.history_bits != 14) throw std::runtime_error("history_bits mismatch");
    if (!recovered.enabled) throw std::runtime_error("enabled mismatch");
    if (recovered.initial_counter != 2) throw std::runtime_error("initial_counter mismatch");
    if (recovered.reset_policy != tracezl::kResetPerFrame) throw std::runtime_error("reset_policy mismatch");
    if (unwrapped != fakeBlob) throw std::runtime_error("blob mismatch");
}

void test_config_invalid_magic() {
    std::string badConfig = "BADxBADxBADx";
    tracezl::GshareConfig cfg;
    try {
        tracezl::unwrapConfig(badConfig, cfg);
        throw std::runtime_error("Expected exception for bad magic");
    } catch (const std::runtime_error& e) {
        if (std::string(e.what()).find("missing tracezl magic") == std::string::npos) {
            throw std::runtime_error("Wrong error: " + std::string(e.what()));
        }
    }
}

void test_roundtrip_different_history_bits() {
    auto trace = makeTraceWithBranches(200, false);
    for (size_t bits : {4, 8, 12, 16}) {
        if (!roundTrip(trace, makeConfig(static_cast<uint8_t>(bits)))) {
            throw std::runtime_error("Round-trip failed for history_bits=" + std::to_string(bits));
        }
    }
}

// AC-3.1: Concatenated frame decode — decompress from concatenated buffer
void test_concatenated_frame_decode() {
    auto trace1 = makeTraceWithBranches(100, true);
    auto trace2 = makeTraceWithBranches(100, false);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);

    auto c1 = compressData(comp, trace1);
    auto c2 = compressData(comp, trace2);

    // Concatenate compressed frames into single buffer
    std::vector<char> concatenated;
    concatenated.insert(concatenated.end(), c1.begin(), c1.end());
    concatenated.insert(concatenated.end(), c2.begin(), c2.end());

    // Parse and decompress from the concatenated buffer using frame probing
    size_t pos = 0;
    std::vector<std::string> decompressedChunks;
    while (pos < concatenated.size()) {
        auto probe = tracezl::probeFrameBoundary(
            concatenated.data() + pos, concatenated.size() - pos);
        if (probe.status != tracezl::FrameProbeResult::kOk) {
            throw std::runtime_error("Failed to probe frame at offset " + std::to_string(pos));
        }
        std::vector<char> frame(concatenated.begin() + pos,
                                concatenated.begin() + pos + probe.compressed_size);
        decompressedChunks.push_back(decompressData(frame, cfg));
        pos += probe.compressed_size;
    }

    if (decompressedChunks.size() != 2) {
        throw std::runtime_error("Expected 2 frames, got " +
                                 std::to_string(decompressedChunks.size()));
    }
    if (decompressedChunks[0].size() != trace1.size() ||
        std::memcmp(decompressedChunks[0].data(), trace1.data(), trace1.size()) != 0) {
        throw std::runtime_error("Concatenated frame: chunk 1 mismatch");
    }
    if (decompressedChunks[1].size() != trace2.size() ||
        std::memcmp(decompressedChunks[1].data(), trace2.data(), trace2.size()) != 0) {
        throw std::runtime_error("Concatenated frame: chunk 2 mismatch");
    }
}

// AC-3: Multi-threaded compression/decompression matches single-threaded
void test_multithread_determinism() {
    auto trace = makeTraceWithBranches(300, false);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);

    // Single-threaded compress + decompress
    auto singleCompressed = compressData(comp, trace);
    auto singleDecompressed = decompressData(singleCompressed, cfg);

    // Multi-threaded: compress same data in parallel threads
    const size_t nThreads = 4;
    std::vector<std::future<std::vector<char>>> compFutures;
    for (size_t i = 0; i < nThreads; ++i) {
        compFutures.push_back(std::async(std::launch::async, [&]() {
            return compressData(comp, trace);
        }));
    }

    for (auto& f : compFutures) {
        auto threadCompressed = f.get();
        auto threadDecompressed = decompressData(threadCompressed, cfg);
        if (threadDecompressed.size() != singleDecompressed.size() ||
            std::memcmp(threadDecompressed.data(), singleDecompressed.data(),
                        singleDecompressed.size()) != 0) {
            throw std::runtime_error("Multi-thread decompressed output differs from single-thread");
        }
    }
}

void test_config_unsupported_version() {
    tracezl::ConfigHeader header;
    std::memset(&header, 0, sizeof(header));
    std::memcpy(header.magic, tracezl::kConfigMagic, 4);
    header.version = 99;
    header.history_bits = 12;
    std::string badConfig(reinterpret_cast<char*>(&header), sizeof(header));
    badConfig += "fake_blob";

    tracezl::GshareConfig cfg;
    try {
        tracezl::unwrapConfig(badConfig, cfg);
        throw std::runtime_error("Expected exception");
    } catch (const std::runtime_error& e) {
        if (std::string(e.what()).find("Unsupported config version") == std::string::npos) {
            throw std::runtime_error("Wrong error: " + std::string(e.what()));
        }
    }
}

void test_config_too_small() {
    tracezl::GshareConfig cfg;
    try {
        tracezl::unwrapConfig("TZL", cfg);
        throw std::runtime_error("Expected exception");
    } catch (const std::runtime_error& e) {
        if (std::string(e.what()).find("too small") == std::string::npos) {
            throw std::runtime_error("Wrong error: " + std::string(e.what()));
        }
    }
}

void test_bypass_gshare_inverse() {
    auto trace = makeTraceWithBranches(100, true);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);
    auto compressed = compressData(comp, trace);

    openzl::DCtx dctx;
    // NOT calling registerGshareDecoder
    try {
        auto result = dctx.decompressSerial(
            std::string_view(compressed.data(), compressed.size()));
        if (result.size() == trace.size() &&
            std::memcmp(result.data(), trace.data(), trace.size()) == 0) {
            throw std::runtime_error("Bypass: decoder not required — gshare not integrated");
        }
    } catch (const openzl::Exception&) {
        // Expected: OpenZL fails without the registered decoder
    }
}

// AC-2: Truncated compressed input produces error
void test_truncated_compressed_input() {
    auto trace = makeTraceWithBranches(200, false);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);
    auto compressed = compressData(comp, trace);

    // Truncate to half
    std::vector<char> truncated(compressed.begin(),
                                 compressed.begin() + compressed.size() / 2);
    try {
        decompressData(truncated, cfg);
        throw std::runtime_error("Expected exception for truncated input");
    } catch (const openzl::Exception&) {
        // Expected: OpenZL fails on truncated frame
    } catch (const std::runtime_error&) {
        // Also acceptable
    }
}

// AC-5: Config with non-default initial_counter affects runtime
void test_config_initial_counter_honored() {
    auto trace = makeTraceWithBranches(200, true);
    auto cfg0 = tracezl::GshareConfig{true, 12, 0, tracezl::kResetPerFrame};
    auto cfg3 = tracezl::GshareConfig{true, 12, 3, tracezl::kResetPerFrame};

    // Both should produce correct round-trips
    if (!roundTrip(trace, cfg0)) {
        throw std::runtime_error("Round-trip failed with initial_counter=0");
    }
    if (!roundTrip(trace, cfg3)) {
        throw std::runtime_error("Round-trip failed with initial_counter=3");
    }

    // Compress with cfg0, decompress with cfg3 should produce wrong output or error
    // (proving initial_counter is actually used at runtime)
    openzl::Compressor comp0;
    setupCompressor(comp0, cfg0);
    auto compressed = compressData(comp0, trace);

    try {
        auto wrongDecompressed = decompressData(compressed, cfg3);
        if (wrongDecompressed.size() == trace.size() &&
            std::memcmp(wrongDecompressed.data(), trace.data(), trace.size()) == 0) {
            throw std::runtime_error(
                "Different initial_counter produced identical output — not honored at runtime");
        }
        // Wrong output is acceptable — proves initial_counter affects behavior
    } catch (const openzl::Exception&) {
        // Checksum mismatch is also acceptable — proves mismatched config is detected
    }
}

// AC-5: Unsupported reset_policy rejected
void test_config_unsupported_reset_policy() {
    tracezl::ConfigHeader header;
    std::memset(&header, 0, sizeof(header));
    std::memcpy(header.magic, tracezl::kConfigMagic, 4);
    header.version = tracezl::kConfigVersion;
    header.flags = tracezl::kGshareEnabledFlag;
    header.history_bits = 12;
    header.initial_counter = 2;
    header.reset_policy = 99;  // unsupported
    std::string badConfig(reinterpret_cast<char*>(&header), sizeof(header));
    badConfig += "fake_blob";

    tracezl::GshareConfig cfg;
    try {
        tracezl::unwrapConfig(badConfig, cfg);
        throw std::runtime_error("Expected exception for unsupported reset_policy");
    } catch (const std::runtime_error& e) {
        if (std::string(e.what()).find("Unsupported reset_policy") == std::string::npos) {
            throw std::runtime_error("Wrong error: " + std::string(e.what()));
        }
    }
}

// AC-2: End-to-end truncated file through the frame-probing path used by decompress_trace.
// Exercises probeFrameBoundary + DCtx::decompressSerial on truncated compressed data,
// which is the same logic decompress_trace uses internally.
void test_truncated_file_decompress_trace() {
    // Create multi-frame compressed data (two frames concatenated)
    auto trace1 = makeTraceWithBranches(100, true);
    auto trace2 = makeTraceWithBranches(100, false);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);
    auto c1 = compressData(comp, trace1);
    auto c2 = compressData(comp, trace2);

    // Concatenate and then truncate in the middle of the second frame
    std::vector<char> fullData;
    fullData.insert(fullData.end(), c1.begin(), c1.end());
    fullData.insert(fullData.end(), c2.begin(), c2.end());
    size_t truncateAt = c1.size() + c2.size() / 2;
    std::vector<char> truncated(fullData.begin(), fullData.begin() + truncateAt);

    // Walk through the truncated data using the same frame-probing loop as decompress_trace
    size_t pos = 0;
    size_t framesDecoded = 0;
    bool hitError = false;

    while (pos < truncated.size()) {
        auto probe = tracezl::probeFrameBoundary(
            truncated.data() + pos, truncated.size() - pos);

        if (probe.status == tracezl::FrameProbeResult::kNeedMoreData) {
            // This is what decompress_trace would see: tries to read more, hits EOF,
            // throws "Corrupt or truncated compressed data"
            hitError = true;
            break;
        }

        if (probe.status != tracezl::FrameProbeResult::kOk) {
            hitError = true;
            break;
        }

        if (pos + probe.compressed_size > truncated.size()) {
            // Frame requires more data than available — "Unexpected EOF" in decompress_trace
            hitError = true;
            break;
        }

        std::vector<char> frame(truncated.begin() + pos,
                                truncated.begin() + pos + probe.compressed_size);
        try {
            decompressData(frame, cfg);
            ++framesDecoded;
        } catch (...) {
            hitError = true;
            break;
        }

        pos += probe.compressed_size;
    }

    // First frame should decode fine, second frame should fail
    if (framesDecoded < 1) {
        throw std::runtime_error("Expected at least 1 frame to decode before truncation");
    }
    if (!hitError) {
        throw std::runtime_error(
            "Truncated data decoded without error — frame probing path did not detect truncation");
    }
}

int main() {
    std::cout << "=== Gshare Integration Tests ===" << std::endl;

    TEST(roundtrip_mixed_records);
    TEST(roundtrip_all_branches);
    TEST(identical_chunks_identical_output);
    TEST(non_branch_preserved);
    TEST(config_wrapper);
    TEST(config_invalid_magic);
    TEST(roundtrip_different_history_bits);
    TEST(concatenated_frame_decode);
    TEST(multithread_determinism);
    TEST(config_unsupported_version);
    TEST(config_too_small);
    TEST(bypass_gshare_inverse);
    TEST(truncated_compressed_input);
    TEST(config_initial_counter_honored);
    TEST(config_unsupported_reset_policy);
    TEST(truncated_file_decompress_trace);

    std::cout << std::endl;
    std::cout << "Results: " << testsPassed << " passed, " << testsFailed << " failed"
              << std::endl;
    return testsFailed > 0 ? 1 : 0;
}
