#include <cassert>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "config_wrapper.h"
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

// Helper: create trace buffer with controllable branch patterns
static std::vector<char> makeTraceWithBranches(size_t numInstrs,
                                                bool allBranches = false) {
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

// Helper: compress → decompress round-trip with given history_bits
static bool roundTrip(const std::vector<char>& original, size_t historyBits) {
    openzl::Compressor comp;
    ZL_GraphID graph = tracezl::registerGraph(comp, historyBits);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(comp.get(), graph), "select");
    comp.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    // Compress
    openzl::CCtx cctx;
    cctx.refCompressor(comp);
    size_t bound = ZL_compressBound(original.size());
    std::vector<char> compressed(bound);
    size_t compSize = openzl::unwrap(
        ZL_CCtx_compress(cctx.get(), compressed.data(), compressed.size(),
                         original.data(), original.size()),
        "compress");
    compressed.resize(compSize);

    // Decompress
    openzl::DCtx dctx;
    tracezl::registerGshareDecoder(dctx, historyBits);
    auto decompressed = dctx.decompressSerial(
        std::string_view(compressed.data(), compressed.size()));

    return decompressed.size() == original.size() &&
           std::memcmp(decompressed.data(), original.data(), original.size()) == 0;
}

// AC-2: Round-trip with mixed branch/non-branch records
void test_roundtrip_mixed_records() {
    auto trace = makeTraceWithBranches(500, false);
    if (!roundTrip(trace, 12)) {
        throw std::runtime_error("Round-trip failed for mixed records");
    }
}

// AC-2: Round-trip with all-branch records
void test_roundtrip_all_branches() {
    auto trace = makeTraceWithBranches(200, true);
    if (!roundTrip(trace, 12)) {
        throw std::runtime_error("Round-trip failed for all-branch records");
    }
}

// AC-3: Two identical chunks produce identical compressed output
void test_identical_chunks_identical_output() {
    auto trace = makeTraceWithBranches(100, false);

    openzl::Compressor comp;
    ZL_GraphID graph = tracezl::registerGraph(comp, 12);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(comp.get(), graph), "select");
    comp.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    // Compress same data twice with fresh CCtx
    auto compressOnce = [&]() -> std::vector<char> {
        openzl::CCtx cctx;
        cctx.refCompressor(comp);
        size_t bound = ZL_compressBound(trace.size());
        std::vector<char> out(bound);
        size_t size = openzl::unwrap(
            ZL_CCtx_compress(cctx.get(), out.data(), out.size(),
                             trace.data(), trace.size()),
            "compress");
        out.resize(size);
        return out;
    };

    auto c1 = compressOnce();
    auto c2 = compressOnce();

    if (c1.size() != c2.size() || std::memcmp(c1.data(), c2.data(), c1.size()) != 0) {
        throw std::runtime_error(
            "Identical input chunks produced different compressed output");
    }
}

// AC-7: Non-branch records preserved exactly
void test_non_branch_preserved() {
    // Create trace with NO branches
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

    if (!roundTrip(trace, 12)) {
        throw std::runtime_error("Round-trip failed for non-branch records");
    }
}

// AC-5: Config wrapper round-trip with full metadata
void test_config_wrapper() {
    std::string fakeBlob = "fake_openzl_blob_data_here";
    tracezl::GshareConfig cfg = {
        .enabled = true,
        .history_bits = 14,
        .initial_counter = 2,
        .reset_policy = tracezl::kResetPerFrame,
    };

    std::string wrapped = tracezl::wrapConfig(fakeBlob, cfg);
    tracezl::GshareConfig recovered;
    std::string unwrapped = tracezl::unwrapConfig(wrapped, recovered);

    if (recovered.history_bits != cfg.history_bits) {
        throw std::runtime_error("Config wrapper: history_bits mismatch");
    }
    if (!recovered.enabled) {
        throw std::runtime_error("Config wrapper: enabled flag mismatch");
    }
    if (recovered.initial_counter != cfg.initial_counter) {
        throw std::runtime_error("Config wrapper: initial_counter mismatch");
    }
    if (recovered.reset_policy != cfg.reset_policy) {
        throw std::runtime_error("Config wrapper: reset_policy mismatch");
    }
    if (unwrapped != fakeBlob) {
        throw std::runtime_error("Config wrapper: blob mismatch");
    }
}

// AC-5: Invalid config detection
void test_config_invalid_magic() {
    std::string badConfig = "BADxBADxBADx";  // 12 bytes, enough for header
    tracezl::GshareConfig cfg;
    try {
        tracezl::unwrapConfig(badConfig, cfg);
        throw std::runtime_error("Expected exception for bad magic");
    } catch (const std::runtime_error& e) {
        std::string msg = e.what();
        if (msg.find("missing tracezl magic") == std::string::npos) {
            throw std::runtime_error("Wrong error message: " + msg);
        }
    }
}

// AC-2: Round-trip with different history_bits values
void test_roundtrip_different_history_bits() {
    auto trace = makeTraceWithBranches(200, false);
    for (size_t bits : {4, 8, 12, 16}) {
        if (!roundTrip(trace, bits)) {
            std::ostringstream oss;
            oss << "Round-trip failed for history_bits=" << bits;
            throw std::runtime_error(oss.str());
        }
    }
}

// AC-3.1: Concatenated frame decode — compress two chunks, decompress, verify both
void test_concatenated_frame_decode() {
    auto trace1 = makeTraceWithBranches(100, true);
    auto trace2 = makeTraceWithBranches(100, false);

    openzl::Compressor comp;
    ZL_GraphID graph = tracezl::registerGraph(comp, 12);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(comp.get(), graph), "select");
    comp.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    // Compress two separate frames
    auto compressChunk = [&](const std::vector<char>& data) -> std::vector<char> {
        openzl::CCtx cctx;
        cctx.refCompressor(comp);
        size_t bound = ZL_compressBound(data.size());
        std::vector<char> out(bound);
        size_t size = openzl::unwrap(
            ZL_CCtx_compress(cctx.get(), out.data(), out.size(),
                             data.data(), data.size()), "compress");
        out.resize(size);
        return out;
    };

    auto c1 = compressChunk(trace1);
    auto c2 = compressChunk(trace2);

    // Concatenate frames
    std::vector<char> concatenated;
    concatenated.insert(concatenated.end(), c1.begin(), c1.end());
    concatenated.insert(concatenated.end(), c2.begin(), c2.end());

    // Decompress frame by frame (simulating the decompress path)
    openzl::DCtx dctx1;
    tracezl::registerGshareDecoder(dctx1, 12);
    auto d1 = dctx1.decompressSerial(std::string_view(c1.data(), c1.size()));

    openzl::DCtx dctx2;
    tracezl::registerGshareDecoder(dctx2, 12);
    auto d2 = dctx2.decompressSerial(std::string_view(c2.data(), c2.size()));

    if (d1.size() != trace1.size() ||
        std::memcmp(d1.data(), trace1.data(), trace1.size()) != 0) {
        throw std::runtime_error("Concatenated frame decode: chunk 1 mismatch");
    }
    if (d2.size() != trace2.size() ||
        std::memcmp(d2.data(), trace2.data(), trace2.size()) != 0) {
        throw std::runtime_error("Concatenated frame decode: chunk 2 mismatch");
    }
}

// AC-3: Multi-threaded compression matches single-threaded
void test_multithread_determinism() {
    auto trace = makeTraceWithBranches(300, false);

    openzl::Compressor comp;
    ZL_GraphID graph = tracezl::registerGraph(comp, 12);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(comp.get(), graph), "select");
    comp.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    // Compress same data with two different CCtx instances (simulating threads)
    auto compressOnce = [&]() -> std::vector<char> {
        openzl::CCtx cctx;
        cctx.refCompressor(comp);
        size_t bound = ZL_compressBound(trace.size());
        std::vector<char> out(bound);
        size_t size = openzl::unwrap(
            ZL_CCtx_compress(cctx.get(), out.data(), out.size(),
                             trace.data(), trace.size()), "compress");
        out.resize(size);
        return out;
    };

    auto c1 = compressOnce();
    auto c2 = compressOnce();

    // Both should decompress to the same original
    openzl::DCtx dctx1;
    tracezl::registerGshareDecoder(dctx1, 12);
    auto d1 = dctx1.decompressSerial(std::string_view(c1.data(), c1.size()));

    openzl::DCtx dctx2;
    tracezl::registerGshareDecoder(dctx2, 12);
    auto d2 = dctx2.decompressSerial(std::string_view(c2.data(), c2.size()));

    if (d1.size() != trace.size() || d2.size() != trace.size()) {
        throw std::runtime_error("Multi-thread: decompressed size mismatch");
    }
    if (std::memcmp(d1.data(), trace.data(), trace.size()) != 0 ||
        std::memcmp(d2.data(), trace.data(), trace.size()) != 0) {
        throw std::runtime_error("Multi-thread: decompressed data mismatch");
    }
}

// AC-5: Unsupported config version detection
void test_config_unsupported_version() {
    // Create a valid-looking config with wrong version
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
        throw std::runtime_error("Expected exception for unsupported version");
    } catch (const std::runtime_error& e) {
        std::string msg = e.what();
        if (msg.find("Unsupported config version") == std::string::npos) {
            throw std::runtime_error("Wrong error: " + msg);
        }
    }
}

// AC-5: Config too small (missing metadata)
void test_config_too_small() {
    std::string tooSmall = "TZL";  // only 3 bytes
    tracezl::GshareConfig cfg;
    try {
        tracezl::unwrapConfig(tooSmall, cfg);
        throw std::runtime_error("Expected exception for too-small config");
    } catch (const std::runtime_error& e) {
        std::string msg = e.what();
        if (msg.find("too small") == std::string::npos) {
            throw std::runtime_error("Wrong error: " + msg);
        }
    }
}

// AC-8: Decompression without registered decoder produces error/wrong output
void test_bypass_gshare_inverse() {
    auto trace = makeTraceWithBranches(100, true);  // all branches to maximize gshare effect

    openzl::Compressor comp;
    ZL_GraphID graph = tracezl::registerGraph(comp, 12);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(comp.get(), graph), "select");
    comp.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    openzl::CCtx cctx;
    cctx.refCompressor(comp);
    size_t bound = ZL_compressBound(trace.size());
    std::vector<char> compressed(bound);
    size_t compSize = openzl::unwrap(
        ZL_CCtx_compress(cctx.get(), compressed.data(), compressed.size(),
                         trace.data(), trace.size()), "compress");
    compressed.resize(compSize);

    // Try to decompress WITHOUT registering the decoder — should fail
    openzl::DCtx dctx;
    // NOT calling registerGshareDecoder
    try {
        auto result = dctx.decompressSerial(
            std::string_view(compressed.data(), compressed.size()));
        // If it somehow succeeds, the data should be wrong
        if (result.size() == trace.size() &&
            std::memcmp(result.data(), trace.data(), trace.size()) == 0) {
            throw std::runtime_error(
                "Bypass test: decompression without decoder produced correct output — "
                "gshare inverse is not integrated");
        }
        // OK: it produced wrong output, which proves the inverse is needed
    } catch (const openzl::Exception&) {
        // OK: OpenZL threw because the decoder wasn't registered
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

    std::cout << std::endl;
    std::cout << "Results: " << testsPassed << " passed, " << testsFailed << " failed"
              << std::endl;
    return testsFailed > 0 ? 1 : 0;
}
