#include <unistd.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_wrapper.h"
#include "frame_reader.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/cpp/Exception.hpp"
#include "openzl/zl_compress.h"
#include "test_helpers.h"

namespace {

struct TempDirCleanup {
    std::string dir;
    ~TempDirCleanup() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::string makeTempDir(const std::string& tag) {
    std::string dir = "/tmp/tracezl_test_" + tag + "_" + std::to_string(getpid());
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::vector<char> readAllFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        throw std::runtime_error("Failed to open file: " + path);
    }
    std::streamsize size = f.tellg();
    f.seekg(0, std::ios::beg);
    std::vector<char> buf(static_cast<size_t>(size));
    if (size > 0 && !f.read(buf.data(), size)) {
        throw std::runtime_error("Failed to read file: " + path);
    }
    return buf;
}

}  // namespace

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

// Build fully random 64-byte records, deterministically seeded, and explicitly
// ensure some records carry branch_taken > 1 and is_branch > 1.
static std::vector<char> makeRandomRecords(size_t numRecords, uint32_t seed) {
    std::vector<char> data(numRecords * kTraceRecordSize);
    uint32_t state = seed;
    for (size_t i = 0; i < data.size(); ++i) {
        state = state * 1664525u + 1013904223u;
        data[i] = static_cast<char>((state >> 16) & 0xFFu);
    }
    for (size_t r = 0; r < numRecords; ++r) {
        if (r % 7 == 0) {
            trace_instr_format_t rec;
            std::memcpy(&rec, data.data() + r * kTraceRecordSize, kTraceRecordSize);
            rec.is_branch = static_cast<uint8_t>(2 + (r % 254));
            rec.branch_taken = static_cast<uint8_t>(3 + (r % 253));
            std::memcpy(data.data() + r * kTraceRecordSize, &rec, kTraceRecordSize);
        }
    }
    return data;
}

// Helper: setup compressor with config
static void setupCompressor(openzl::Compressor& comp, const tracezl::GshareConfig& cfg) {
    ZL_GraphID graph = tracezl::registerGraph(comp, cfg);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(comp.get(), graph), "select");
    comp.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
}

// Helper: compress data
static std::vector<char> compressData(openzl::Compressor& comp, const std::vector<char>& data) {
    openzl::CCtx cctx;
    cctx.refCompressor(comp);
    size_t bound = ZL_compressBound(data.size());
    std::vector<char> out(bound);
    size_t size = openzl::unwrap(
        ZL_CCtx_compress(cctx.get(), out.data(), out.size(), data.data(), data.size()), "compress");
    out.resize(size);
    return out;
}

// Helper: decompress data (zero-sidecar: decoder is stateless, no config needed)
static std::string decompressData(const std::vector<char>& compressed) {
    openzl::DCtx dctx;
    tracezl::registerGshareDecoder(dctx);
    return dctx.decompressSerial(std::string_view(compressed.data(), compressed.size()));
}

static bool roundTrip(const std::vector<char>& original, const tracezl::GshareConfig& cfg) {
    openzl::Compressor comp;
    setupCompressor(comp, cfg);
    auto compressed = compressData(comp, original);
    auto decompressed = decompressData(compressed);
    if (original.empty()) {
        return decompressed.empty();
    }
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
    if (recovered.reset_policy != tracezl::kResetPerFrame)
        throw std::runtime_error("reset_policy mismatch");
    if (unwrapped != fakeBlob) throw std::runtime_error("blob mismatch");
}

// unwrapConfig now rejects non-TZL config data instead of treating it as legacy.
void test_config_non_tzl_rejected() {
    std::string notTzl = "this_is_not_a_tzl_config_blob";
    tracezl::GshareConfig cfg;
    bool threw = false;
    try {
        tracezl::unwrapConfig(notTzl, cfg);
    } catch (const std::exception&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("unwrapConfig must reject non-TZL config data");
    }
}

// Too-small config data must be rejected (no legacy fallback).
void test_config_too_small() {
    tracezl::GshareConfig cfg;
    bool threw = false;
    try {
        tracezl::unwrapConfig("TZL", cfg);
    } catch (const std::exception&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("unwrapConfig must reject too-small config data");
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

// Concatenated frame decode -- decompress from concatenated buffer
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
        auto probe =
            tracezl::probeFrameBoundary(concatenated.data() + pos, concatenated.size() - pos);
        if (probe.status != tracezl::FrameProbeResult::kOk) {
            throw std::runtime_error("Failed to probe frame at offset " + std::to_string(pos));
        }
        std::vector<char> frame(concatenated.begin() + pos,
                                concatenated.begin() + pos + probe.compressed_size);
        decompressedChunks.push_back(decompressData(frame));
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

// Multi-threaded compression/decompression matches single-threaded
void test_multithread_determinism() {
    auto trace = makeTraceWithBranches(300, false);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);

    auto singleCompressed = compressData(comp, trace);
    auto singleDecompressed = decompressData(singleCompressed);

    const size_t nThreads = 4;
    std::vector<std::future<std::vector<char>>> compFutures;
    for (size_t i = 0; i < nThreads; ++i) {
        compFutures.push_back(
            std::async(std::launch::async, [&]() { return compressData(comp, trace); }));
    }

    for (auto& f : compFutures) {
        auto threadCompressed = f.get();
        auto threadDecompressed = decompressData(threadCompressed);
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

void test_bypass_gshare_inverse() {
    auto trace = makeTraceWithBranches(100, true);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);
    auto compressed = compressData(comp, trace);

    openzl::DCtx dctx;
    // NOT calling registerGshareDecoder
    try {
        auto result = dctx.decompressSerial(std::string_view(compressed.data(), compressed.size()));
        if (result.size() == trace.size() &&
            std::memcmp(result.data(), trace.data(), trace.size()) == 0) {
            throw std::runtime_error("Bypass: decoder not required -- gshare not integrated");
        }
    } catch (const openzl::Exception&) {
        // Expected: OpenZL fails without the registered decoder
    }
}

// Truncated compressed input produces an error
void test_truncated_compressed_input() {
    auto trace = makeTraceWithBranches(200, false);
    auto cfg = makeConfig();

    openzl::Compressor comp;
    setupCompressor(comp, cfg);
    auto compressed = compressData(comp, trace);

    std::vector<char> truncated(compressed.begin(), compressed.begin() + compressed.size() / 2);
    bool threw = false;
    try {
        decompressData(truncated);
    } catch (const std::exception&) {
        threw = true;
    }
    if (!threw) {
        throw std::runtime_error("Expected exception for truncated input");
    }
}

// Different initial_counter values affect runtime behavior and produce distinct
// self-contained streams; each still round-trips with a stateless decoder.
void test_config_initial_counter_honored() {
    auto trace = makeTraceWithBranches(200, true);
    auto cfg0 = tracezl::GshareConfig{true, 12, 0, tracezl::kResetPerFrame};
    auto cfg3 = tracezl::GshareConfig{true, 12, 3, tracezl::kResetPerFrame};

    if (!roundTrip(trace, cfg0)) {
        throw std::runtime_error("Round-trip failed with initial_counter=0");
    }
    if (!roundTrip(trace, cfg3)) {
        throw std::runtime_error("Round-trip failed with initial_counter=3");
    }

    openzl::Compressor comp0;
    setupCompressor(comp0, cfg0);
    auto compressed0 = compressData(comp0, trace);

    openzl::Compressor comp3;
    setupCompressor(comp3, cfg3);
    auto compressed3 = compressData(comp3, trace);

    if (compressed0.size() == compressed3.size() &&
        std::memcmp(compressed0.data(), compressed3.data(), compressed0.size()) == 0) {
        throw std::runtime_error(
            "Different initial_counter produced identical compressed output -- not honored");
    }
}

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

// Zero-sidecar self-contained round-trip with gshare enabled.
void test_zero_sidecar_roundtrip_enabled() {
    auto trace = makeTraceWithBranches(500, false);
    auto cfg = tracezl::GshareConfig{true, 12, 2, tracezl::kResetPerFrame};
    if (!roundTrip(trace, cfg)) {
        throw std::runtime_error("Zero-sidecar round-trip failed (gshare enabled)");
    }
}

// Zero-sidecar self-contained round-trip with gshare disabled.
void test_zero_sidecar_roundtrip_disabled() {
    auto trace = makeTraceWithBranches(500, false);
    auto cfg = tracezl::GshareConfig{false, 12, 2, tracezl::kResetPerFrame};
    if (!roundTrip(trace, cfg)) {
        throw std::runtime_error("Zero-sidecar round-trip failed (gshare disabled)");
    }
}

// Zero-sidecar round-trip for an empty (0-byte) trace.
void test_zero_sidecar_roundtrip_empty() {
    std::vector<char> empty;
    auto cfg = makeConfig();
    if (!roundTrip(empty, cfg)) {
        throw std::runtime_error("Zero-sidecar round-trip failed (empty trace)");
    }
}

// Zero-sidecar round-trip for a single instruction.
void test_zero_sidecar_roundtrip_single_instruction() {
    auto trace = makeTraceWithBranches(1, true);
    auto cfg = makeConfig();
    if (!roundTrip(trace, cfg)) {
        throw std::runtime_error("Zero-sidecar round-trip failed (single instruction)");
    }
}

// Zero-sidecar round-trip for random 64-byte records, including out-of-range
// branch_taken and is_branch values.
void test_zero_sidecar_roundtrip_random_records() {
    auto trace = makeRandomRecords(500, 0x12345678u);
    auto cfg = makeConfig();
    if (!roundTrip(trace, cfg)) {
        throw std::runtime_error("Zero-sidecar round-trip failed (random records)");
    }
}

// Thread-count determinism: -t 1 and -t 4 produce byte-identical output.
void test_thread_count_determinism() {
    std::string tmpDir = makeTempDir("threads");
    TempDirCleanup cleanup{tmpDir};

    std::string tracePath = tmpDir + "/input.trace";
    std::string configPath = tmpDir + "/config.tzl";
    std::string out1 = tmpDir + "/out1.zl";
    std::string out4 = tmpDir + "/out4.zl";

    auto trace = makeTraceWithBranches(2000, false);
    {
        std::ofstream f(tracePath, std::ios::binary);
        f.write(trace.data(), static_cast<std::streamsize>(trace.size()));
    }

    train_compressor(tracePath, configPath, 1, true);
    compress_trace(tracePath, out1, configPath, 10240, 1, true);
    compress_trace(tracePath, out4, configPath, 10240, 4, true);

    auto b1 = readAllFile(out1);
    auto b4 = readAllFile(out4);
    if (b1.size() != b4.size() || std::memcmp(b1.data(), b4.data(), b1.size()) != 0) {
        throw std::runtime_error("Thread count affects compressed output");
    }
}

// Exact truncation detection at header, mid-frame, exact frame boundary before
// the EOS trailer, and mid-EOS.
void test_truncation_detection_all_points() {
    std::string tmpDir = makeTempDir("trunc");
    TempDirCleanup cleanup{tmpDir};

    std::string tracePath = tmpDir + "/input.trace";
    std::string configPath = tmpDir + "/config.tzl";
    std::string compressedPath = tmpDir + "/compressed.zl";

    auto trace = makeTraceWithBranches(2000, false);
    {
        std::ofstream f(tracePath, std::ios::binary);
        f.write(trace.data(), static_cast<std::streamsize>(trace.size()));
    }

    train_compressor(tracePath, configPath, 1, true);
    compress_trace(tracePath, compressedPath, configPath, 10240, 1, true);

    std::vector<char> data = readAllFile(compressedPath);
    size_t fullSize = data.size();

    // Scan TZL1 frame boundaries starting after the 24-byte StreamHeader
    size_t dataStart = 24;
    std::vector<size_t> frameBoundaries;
    frameBoundaries.push_back(dataStart);
    size_t pos = dataStart;
    while (pos + 8 <= fullSize) {
        uint8_t recType = static_cast<uint8_t>(data[pos]);
        if (recType == 0xFF) break;  // EOS_TRAILER
        uint32_t payloadLen = static_cast<uint32_t>(static_cast<uint8_t>(data[pos + 4])) |
                              (static_cast<uint32_t>(static_cast<uint8_t>(data[pos + 5])) << 8) |
                              (static_cast<uint32_t>(static_cast<uint8_t>(data[pos + 6])) << 16) |
                              (static_cast<uint32_t>(static_cast<uint8_t>(data[pos + 7])) << 24);
        pos += 8 + static_cast<size_t>(payloadLen);
        if (recType == 0x01) {
            frameBoundaries.push_back(pos);
        } else if (recType < 0x80 || recType > 0xFE) {
            throw std::runtime_error("Unexpected record type in TZL1 stream");
        }
    }
    size_t trailerStart = pos;
    size_t numFrames = frameBoundaries.size() - 1;
    if (numFrames < 2) {
        throw std::runtime_error("Need at least 2 complete frames for truncation tests");
    }
    if (trailerStart >= fullSize) {
        throw std::runtime_error("Expected an EOS trailer after the last frame");
    }

    auto expectThrow = [&](size_t truncateAt, const std::string& label) {
        std::string truncPath = tmpDir + "/trunc_" + label + ".zl";
        std::string outPath = tmpDir + "/out_" + label + ".trace";
        {
            std::ofstream tf(truncPath, std::ios::binary);
            tf.write(data.data(), static_cast<std::streamsize>(truncateAt));
        }
        bool threw = false;
        try {
            decompress_trace(truncPath, outPath, 1);
        } catch (const std::exception&) {
            threw = true;
        }
        if (!threw) {
            throw std::runtime_error("Expected throw for truncation: " + label);
        }
    };

    // Header truncation (within the compressed prefix)
    expectThrow(2, "header");

    // Mid first frame
    size_t firstFrameStart = frameBoundaries[0];
    size_t firstFrameEnd = frameBoundaries[1];
    expectThrow(firstFrameStart + (firstFrameEnd - firstFrameStart) / 2, "mid_first_frame");

    // Exact frame boundary at start of last frame (drops last frame and trailer)
    expectThrow(frameBoundaries[numFrames - 1], "before_last_frame");

    // Exact frame boundary right before the EOS trailer (all frames present)
    expectThrow(trailerStart, "before_eos_trailer");

    // Mid-EOS trailer
    expectThrow(trailerStart + (fullSize - trailerStart) / 2, "mid_eos");

    // Last byte missing (inside the trailer)
    expectThrow(fullSize - 1, "last_byte");

    // Control: the full, untruncated file decompresses correctly
    std::string fullOutPath = tmpDir + "/full_out.trace";
    decompress_trace(compressedPath, fullOutPath, 1);
    std::vector<char> restored = readAllFile(fullOutPath);
    if (restored.size() != trace.size() ||
        std::memcmp(restored.data(), trace.data(), trace.size()) != 0) {
        throw std::runtime_error("Control decompression of untruncated file failed");
    }
}

// Misaligned trace (size not a multiple of the 64-byte record) is rejected.
void test_misaligned_trace_rejected() {
    std::string tmpDir = makeTempDir("misaligned");
    TempDirCleanup cleanup{tmpDir};

    std::string validTracePath = tmpDir + "/valid.trace";
    std::string configPath = tmpDir + "/config.tzl";
    std::string badTracePath = tmpDir + "/bad.trace";
    std::string outPath = tmpDir + "/out.zl";

    auto valid = makeTraceWithBranches(200, false);
    {
        std::ofstream f(validTracePath, std::ios::binary);
        f.write(valid.data(), static_cast<std::streamsize>(valid.size()));
    }
    train_compressor(validTracePath, configPath, 1, true);

    // Size 100 is not a multiple of kTraceRecordSize (64)
    {
        std::ofstream f(badTracePath, std::ios::binary);
        std::vector<char> bad(100, 0);
        f.write(bad.data(), static_cast<std::streamsize>(bad.size()));
    }

    bool compressThrew = false;
    try {
        compress_trace(badTracePath, outPath, configPath, 10240, 1, true);
    } catch (const std::exception&) {
        compressThrew = true;
    }
    if (!compressThrew) {
        throw std::runtime_error("compress_trace must reject misaligned trace");
    }

    bool trainThrew = false;
    std::string badConfigPath = tmpDir + "/bad.tzl";
    try {
        train_compressor(badTracePath, badConfigPath, 1, true);
    } catch (const std::exception&) {
        trainThrew = true;
    }
    if (!trainThrew) {
        throw std::runtime_error("train_compressor must reject misaligned trace");
    }
}

// Fused ACE training must never emit a model that fails on arbitrary or prime frame sizes.
void test_fused_trained_model_arbitrary_frame_sizes() {
    std::string tmpDir = makeTempDir("fused_train_sizes");
    TempDirCleanup cleanup{tmpDir};

    const std::string trainPath = tmpDir + "/train_1000.trace";
    const std::string modelPath = tmpDir + "/fused.model";
    auto trainTrace = makeTraceWithBranches(1000, false);
    {
        std::ofstream f(trainPath, std::ios::binary);
        f.write(trainTrace.data(), static_cast<std::streamsize>(trainTrace.size()));
    }

    train_fused_compressor({trainPath}, modelPath, 2, 2, 100.0);

    // Compress and round-trip across frame sizes that hit 232-record tail frames (-s 16K)
    // as well as single-record, prime-length, empty, and arbitrary-byte inputs.
    for (std::size_t numInstrs : {std::size_t{0}, std::size_t{1}, std::size_t{7}, std::size_t{17},
                                  std::size_t{232}, std::size_t{1000}}) {
        const std::string inPath = tmpDir + "/in_" + std::to_string(numInstrs) + ".trace";
        const std::string tzlPath = tmpDir + "/out_" + std::to_string(numInstrs) + ".tzl";
        const std::string rawPath = tmpDir + "/restored_" + std::to_string(numInstrs) + ".trace";
        auto input = (numInstrs == 17) ? makeRandomRecords(17, 0xCAFEBABEu)
                                       : makeTraceWithBranches(numInstrs, false);
        {
            std::ofstream f(inPath, std::ios::binary);
            if (!input.empty()) {
                f.write(input.data(), static_cast<std::streamsize>(input.size()));
            }
        }

        compress_trace(inPath, tzlPath, modelPath, 16u * 1024u, 2, true);
        decompress_trace(tzlPath, rawPath, 1, true, 0);
        auto restored = readAllFile(rawPath);
        if (restored.size() != input.size() ||
            (!input.empty() && std::memcmp(restored.data(), input.data(), input.size()) != 0)) {
            throw std::runtime_error("Trained fused model failed round-trip for " +
                                     std::to_string(numInstrs) + " instructions");
        }
    }
}

int main() {
    std::cout << "=== Gshare Integration Tests ===" << std::endl;

    TEST(roundtrip_mixed_records);
    TEST(roundtrip_all_branches);
    TEST(identical_chunks_identical_output);
    TEST(non_branch_preserved);
    TEST(config_wrapper);
    TEST(config_non_tzl_rejected);
    TEST(config_too_small);
    TEST(roundtrip_different_history_bits);
    TEST(concatenated_frame_decode);
    TEST(multithread_determinism);
    TEST(config_unsupported_version);
    TEST(bypass_gshare_inverse);
    TEST(truncated_compressed_input);
    TEST(config_initial_counter_honored);
    TEST(config_unsupported_reset_policy);
    TEST(zero_sidecar_roundtrip_enabled);
    TEST(zero_sidecar_roundtrip_disabled);
    TEST(zero_sidecar_roundtrip_empty);
    TEST(zero_sidecar_roundtrip_single_instruction);
    TEST(zero_sidecar_roundtrip_random_records);
    TEST(thread_count_determinism);
    TEST(truncation_detection_all_points);
    TEST(misaligned_trace_rejected);
    TEST(fused_trained_model_arbitrary_frame_sizes);

    return testResult();
}
