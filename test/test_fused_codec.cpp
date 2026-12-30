#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "champsim_trace.h"
#include "compressor.h"
#include "container.h"
#include "fused_codec.h"
#include "openzl/codecs/zl_generic.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_compress.h"
#include "openzl/zl_compressor.h"
#include "openzl/zl_decompress.h"
#include "presets.h"
#include "test_helpers.h"

namespace {

std::uint32_t rotr(std::uint32_t x, std::uint32_t n) { return (x >> n) | (x << (32u - n)); }

class Sha256 {
public:
    Sha256() { reset(); }

    void update(const std::uint8_t* data, std::size_t len) {
        for (std::size_t i = 0; i < len; ++i) {
            buffer_[buffer_len_++] = data[i];
            if (buffer_len_ == 64) {
                processBlock(buffer_);
                total_len_ += 64;
                buffer_len_ = 0;
            }
        }
    }

    std::array<std::uint8_t, 32> final() {
        total_len_ += buffer_len_;
        buffer_[buffer_len_++] = 0x80;
        if (buffer_len_ > 56) {
            while (buffer_len_ < 64) {
                buffer_[buffer_len_++] = 0;
            }
            processBlock(buffer_);
            buffer_len_ = 0;
        }
        while (buffer_len_ < 56) {
            buffer_[buffer_len_++] = 0;
        }
        std::uint64_t bit_len = total_len_ * 8;
        for (int i = 7; i >= 0; --i) {
            buffer_[buffer_len_++] = static_cast<std::uint8_t>((bit_len >> (i * 8)) & 0xFF);
        }
        processBlock(buffer_);

        std::array<std::uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xFF);
            out[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16) & 0xFF);
            out[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8) & 0xFF);
            out[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFF);
        }
        return out;
    }

private:
    void reset() {
        state_[0] = 0x6a09e667;
        state_[1] = 0xbb67ae85;
        state_[2] = 0x3c6ef372;
        state_[3] = 0xa54ff53a;
        state_[4] = 0x510e527f;
        state_[5] = 0x9b05688c;
        state_[6] = 0x1f83d9ab;
        state_[7] = 0x5be0cd19;
        total_len_ = 0;
        buffer_len_ = 0;
    }

    void processBlock(const std::uint8_t* block) {
        static const std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
            0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
            0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
            0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
            0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
            0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
            0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
            0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
            0xc67178f2};

        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                   (static_cast<std::uint32_t>(block[i * 4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            std::uint32_t ch = (e & f) ^ ((~e) & g);
            std::uint32_t temp1 = h + s1 + ch + k[i] + w[i];
            std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::uint32_t state_[8];
    std::uint8_t buffer_[64];
    std::size_t buffer_len_;
    std::uint64_t total_len_;
};

std::string sha256Hex(const std::vector<std::uint8_t>& data) {
    Sha256 sha;
    sha.update(data.data(), data.size());
    auto digest = sha.final();
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (auto b : digest) {
        oss << std::setw(2) << static_cast<int>(b);
    }
    return oss.str();
}

std::string makeTempName(const std::string& suffix) {
    static int counter = 0;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream oss;
    oss << "tracezl_fused_test_" << now << "_" << counter++ << "_" << suffix;
    return oss.str();
}

std::string tempFilePath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}

void writeFile(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) {
        throw std::runtime_error("Failed to open for writing: " + path);
    }
    if (!data.empty()) {
        ofs.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
    if (!ofs) {
        throw std::runtime_error("Failed to write: " + path);
    }
}

std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        throw std::runtime_error("Failed to open for reading: " + path);
    }
    ifs.seekg(0, std::ios::end);
    std::streamoff size = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    if (size > 0) {
        ifs.read(reinterpret_cast<char*>(data.data()), size);
        if (!ifs) {
            throw std::runtime_error("Failed to read: " + path);
        }
    }
    return data;
}

std::unique_ptr<openzl::Compressor> createFusedCompressor(const tracezl::FusedCodecConfig& cfg) {
    auto compressor = std::make_unique<openzl::Compressor>();
    compressor->setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
    auto encoder = std::make_shared<tracezl::FusedMicroarchEncoder>(cfg);
    openzl::NodeID node = tracezl::registerFusedEncoder(*compressor, encoder);
    std::array<ZL_GraphID, 6> dst = {ZL_GRAPH_NUMERIC, ZL_GRAPH_NUMERIC, ZL_GRAPH_NUMERIC,
                                     ZL_GRAPH_NUMERIC, ZL_GRAPH_NUMERIC, ZL_GRAPH_NUMERIC};
    ZL_GraphID g =
        ZL_Compressor_registerStaticGraph_fromNode(compressor->get(), node, dst.data(), dst.size());
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(compressor->get(), g), "select");
    return compressor;
}

std::vector<std::uint8_t> compressWith(const openzl::Compressor& compressor,
                                       const std::vector<std::uint8_t>& input) {
    openzl::CCtx cctx;
    cctx.refCompressor(compressor);
    cctx.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
    const std::size_t bound = ZL_compressBound(input.size());
    std::vector<std::uint8_t> out(bound);
    const char* src = input.empty() ? "" : reinterpret_cast<const char*>(input.data());
    ZL_Report rep = ZL_CCtx_compress(cctx.get(), out.data(), out.size(), src, input.size());
    const std::size_t csize = cctx.unwrap(rep, "compress");
    out.resize(csize);
    return out;
}

std::vector<std::uint8_t> decompressWith(openzl::DCtx& dctx,
                                         const std::vector<std::uint8_t>& compressed) {
    const char* ptr = compressed.empty() ? "" : reinterpret_cast<const char*>(compressed.data());
    std::string decoded = dctx.decompressSerial(openzl::poly::string_view(ptr, compressed.size()));
    return std::vector<std::uint8_t>(decoded.begin(), decoded.end());
}

void test_fused_edge_sizes() {
    const std::size_t sizes[] = {0, 1, 2, 3, 7, 17, 232, 4096};
    const tracezl::CompressionPreset presets[] = {
        tracezl::CompressionPreset::kFast,
        tracezl::CompressionPreset::kDefault,
        tracezl::CompressionPreset::kMax,
    };

    for (auto preset : presets) {
        auto compressor = tracezl::createCompressorForPreset(preset);
        ASSERT_TRUE(compressor != nullptr);

        for (std::size_t n : sizes) {
            std::vector<std::uint8_t> input(n * 64);
            for (std::size_t i = 0; i < input.size(); ++i) {
                input[i] = static_cast<std::uint8_t>((i * 131 + 17) & 0xFF);
            }

            auto compressed = compressWith(*compressor, input);
            openzl::DCtx dctx;
            tracezl::registerAllDecoders(dctx);
            auto decompressed = decompressWith(dctx, compressed);

            ASSERT_EQ(decompressed.size(), input.size());
            if (!input.empty()) {
                ASSERT_TRUE(std::memcmp(decompressed.data(), input.data(), input.size()) == 0);
            }
        }
    }
}

void test_fused_arbitrary_bytes() {
    std::mt19937_64 rng(0x123456789ABCDEF0ULL);
    std::vector<std::uint8_t> input(5000 * 64);
    for (auto& b : input) {
        b = static_cast<std::uint8_t>(rng() & 0xFF);
    }

    const std::uint64_t special_ips[] = {
        0ULL,
        1ULL << 63,
        std::numeric_limits<std::uint64_t>::max(),
    };
    for (std::size_t i = 0; i < 3; ++i) {
        std::size_t offset = i * 64;
        std::memcpy(&input[offset], &special_ips[i], 8);
    }

    std::array<bool, 256> seen{};
    for (auto b : input) {
        seen[b] = true;
    }
    for (int i = 0; i < 256; ++i) {
        if (!seen[i]) {
            input[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
        }
    }

    const tracezl::BranchPredMode modes[] = {
        tracezl::BranchPredMode::kNone,
        tracezl::BranchPredMode::kGshare,
        tracezl::BranchPredMode::kBimodal,
        tracezl::BranchPredMode::kTournament,
    };

    for (auto mode : modes) {
        tracezl::FusedCodecConfig cfg = tracezl::defaultFusedCodecConfig();
        cfg.branch_mode = mode;
        auto compressor = createFusedCompressor(cfg);

        auto compressed = compressWith(*compressor, input);
        openzl::DCtx dctx;
        tracezl::registerFusedDecoder(dctx);
        auto decompressed = decompressWith(dctx, compressed);

        ASSERT_EQ(decompressed.size(), input.size());
        ASSERT_TRUE(std::memcmp(decompressed.data(), input.data(), input.size()) == 0);
    }
}

void test_fused_call_depth_and_aliasing() {
    tracezl::FusedCodecConfig cfg = tracezl::defaultFusedCodecConfig();
    cfg.pc_sets_log2 = 2;
    cfg.enable_ras = true;
    cfg.enable_btb_next_ip = true;
    cfg.enable_rsp_tracker = true;

    auto compressor = createFusedCompressor(cfg);

    const std::size_t num_instrs = 2000;
    std::vector<std::uint8_t> input(num_instrs * 64);
    std::memset(input.data(), 0, input.size());

    std::vector<std::uint64_t> call_stack;
    std::uint64_t rsp = 0x7FFFFFFFE000ULL;
    const std::uint64_t base_ip = 0x400000ULL;
    const std::uint64_t alias_step = 1ULL << (cfg.pc_sets_log2 + 2);
    const std::uint64_t alias_ips[4] = {
        base_ip,
        base_ip + alias_step,
        base_ip + 2 * alias_step,
        base_ip + 3 * alias_step,
    };

    std::size_t idx = 0;
    std::size_t depth = 0;
    const std::size_t max_depth = 30;
    while (idx < num_instrs) {
        std::uint8_t* rec = &input[idx * 64];
        std::uint64_t ip = 0;
        std::uint8_t is_branch = 0;
        std::uint8_t branch_taken = 0;

        if (depth < max_depth && (idx % 11 == 0)) {
            ip = alias_ips[depth % 4];
            is_branch = 1;
            branch_taken = 1;
            call_stack.push_back(ip);
            rsp -= 8;
            ++depth;
        } else if (depth > 0 && (idx % 7 == 0)) {
            ip = alias_ips[(depth - 1) % 4] + 0x100;
            is_branch = 1;
            branch_taken = 1;
            call_stack.pop_back();
            rsp += 8;
            --depth;
        } else {
            ip = alias_ips[idx % 4];
            is_branch = (idx % 5 == 0) ? 1 : 0;
            branch_taken = (idx % 3 == 0) ? 1 : 0;
        }

        std::memcpy(rec, &ip, 8);
        rec[8] = is_branch;
        rec[9] = branch_taken;
        std::memcpy(rec + 16, &rsp, 8);
        for (std::size_t j = 24; j < 64; ++j) {
            rec[j] = static_cast<std::uint8_t>((idx * 31 + j * 17) & 0xFF);
        }
        ++idx;
    }

    auto compressed = compressWith(*compressor, input);
    openzl::DCtx dctx;
    tracezl::registerFusedDecoder(dctx);
    auto decompressed = decompressWith(dctx, compressed);

    ASSERT_EQ(decompressed.size(), input.size());
    ASSERT_TRUE(std::memcmp(decompressed.data(), input.data(), input.size()) == 0);
}

void test_presets_roundtrip() {
    const std::size_t num_instrs = 10000;
    std::vector<std::uint8_t> input(num_instrs * 64);
    for (std::size_t i = 0; i < num_instrs; ++i) {
        std::uint64_t ip = 0x400000ULL + (i * 4);
        std::memcpy(&input[i * 64], &ip, 8);
        input[i * 64 + 8] = static_cast<std::uint8_t>((i % 7 == 0) ? 1 : 0);
        input[i * 64 + 9] = static_cast<std::uint8_t>((i % 3 == 0) ? 1 : 0);
        for (std::size_t j = 10; j < 64; ++j) {
            input[i * 64 + j] = static_cast<std::uint8_t>((i * 131 + j * 17) & 0xFF);
        }
    }

    const tracezl::CompressionPreset presets[] = {
        tracezl::CompressionPreset::kFast,
        tracezl::CompressionPreset::kDefault,
        tracezl::CompressionPreset::kMax,
    };

    for (auto preset : presets) {
        auto compressor = tracezl::createCompressorForPreset(preset);
        ASSERT_TRUE(compressor != nullptr);

        auto compressed = compressWith(*compressor, input);
        openzl::DCtx dctx;
        tracezl::registerAllDecoders(dctx);
        auto decompressed = decompressWith(dctx, compressed);

        ASSERT_EQ(decompressed.size(), input.size());
        ASSERT_TRUE(std::memcmp(decompressed.data(), input.data(), input.size()) == 0);
    }
}

void test_seek_index_and_skip() {
    const std::size_t num_instrs = 1000;
    const std::size_t chunk_size = 64 * 200;
    std::vector<std::uint8_t> original(num_instrs * 64);
    for (std::size_t i = 0; i < num_instrs; ++i) {
        std::uint64_t ip = 0x400000ULL + i * 4;
        std::memcpy(&original[i * 64], &ip, 8);
        original[i * 64 + 8] = static_cast<std::uint8_t>((i % 5 == 0) ? 1 : 0);
        original[i * 64 + 9] = static_cast<std::uint8_t>((i % 2 == 0) ? 1 : 0);
        for (std::size_t j = 10; j < 64; ++j) {
            original[i * 64 + j] = static_cast<std::uint8_t>((i * 37 + j * 13) & 0xFF);
        }
    }

    const std::string trace_path = tempFilePath(makeTempName("trace.bin"));
    const std::string tzl_path = tempFilePath(makeTempName("trace.tzl"));
    writeFile(trace_path, original);

    compress_trace_with_preset(trace_path, tzl_path, tracezl::CompressionPreset::kDefault,
                               chunk_size, 1, true);

    {
        std::ifstream ifs(tzl_path, std::ios::binary);
        ASSERT_TRUE(ifs.good());
        tracezl::StreamInfo info = tracezl::inspectContainer(ifs);
        ASSERT_TRUE(info.has_seek_index);
        ASSERT_EQ(info.total_frames, 5u);
        ASSERT_EQ(info.total_uncomp_instrs, 1000ull);
        ASSERT_EQ(info.seek_entries.size(), 5u);

        std::uint64_t prev_offset = 0;
        for (const auto& entry : info.seek_entries) {
            ASSERT_TRUE(entry.file_offset >= prev_offset);
            ASSERT_TRUE(entry.file_offset < info.file_size);
            ASSERT_EQ(entry.uncomp_instrs, 200u);
            ASSERT_TRUE(entry.record_bytes > 0);
            prev_offset = entry.file_offset;
        }
    }

    verify_trace(tzl_path, 1, true);

    const std::uint64_t skips[] = {0, 1, 199, 200, 350, 999, 1000, 5000};
    for (std::uint64_t skip : skips) {
        for (std::size_t threads : {std::size_t{1}, std::size_t{2}}) {
            const std::string out_path = tempFilePath(makeTempName("out.bin"));
            decompress_trace(tzl_path, out_path, threads, true, skip);
            std::vector<std::uint8_t> out = readFile(out_path);
            std::filesystem::remove(out_path);

            std::size_t expected_start = 0;
            if (skip < num_instrs) {
                expected_start = static_cast<std::size_t>(skip) * 64;
            } else {
                expected_start = original.size();
            }
            std::size_t expected_size = original.size() - expected_start;
            ASSERT_EQ(out.size(), expected_size);
            if (expected_size > 0) {
                ASSERT_TRUE(
                    std::memcmp(out.data(), original.data() + expected_start, expected_size) == 0);
            }
        }
    }

    {
        std::ifstream ifs(tzl_path, std::ios::binary);
        ASSERT_TRUE(ifs.good());
        tracezl::ContainerReader reader(ifs);
        reader.readHeader();
        tracezl::FrameData frame;
        for (int i = 0; i < 5; ++i) {
            auto status = reader.readNextFrame(frame);
            ASSERT_EQ(status, tracezl::ContainerReader::kFrame);
        }
        std::streampos pos_before = ifs.tellg();
        auto status = reader.readNextFrame(frame);
        ASSERT_EQ(status, tracezl::ContainerReader::kEos);
        ifs.close();

        // Flip a byte inside the SEEK_INDEX payload (after the 8-byte record prefix).
        std::streamoff offset = static_cast<std::streamoff>(pos_before) + 12;
        std::fstream fs(tzl_path, std::ios::in | std::ios::out | std::ios::binary);
        ASSERT_TRUE(fs.good());
        fs.seekg(offset, std::ios::beg);
        char byte = 0;
        fs.read(&byte, 1);
        byte = static_cast<char>(byte ^ 0xFF);
        fs.seekp(offset, std::ios::beg);
        fs.write(&byte, 1);
        fs.close();

        std::ifstream ifs2(tzl_path, std::ios::binary);
        ASSERT_TRUE(ifs2.good());
        ASSERT_THROWS(tracezl::inspectContainer(ifs2));
        // Streaming verify must also reject corrupted SEEK_INDEX checksums.
        ASSERT_THROWS(verify_trace(tzl_path, 1, true));
    }

    std::filesystem::remove(trace_path);
    std::filesystem::remove(tzl_path);
}

void test_builtin_default_model_loads() {
    openzl::Compressor comp;
    ASSERT_TRUE(tracezl::tryLoadBuiltinDefaultModel(comp));
}

void test_golden_fixture_check() {
#ifdef TRACEZL_GOLDEN_DIR
    const std::filesystem::path golden_dir(TRACEZL_GOLDEN_DIR);
#else
    const std::filesystem::path golden_dir = std::filesystem::path("test") / "golden";
#endif
    ASSERT_TRUE(std::filesystem::exists(golden_dir) && std::filesystem::is_directory(golden_dir));

    std::size_t verified_count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(golden_dir)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        if (entry.path().extension() != ".tzl") {
            continue;
        }
        const std::filesystem::path tzl_path = entry.path();
        std::filesystem::path sha_path = tzl_path;
        sha_path.replace_extension(".sha256");
        ASSERT_TRUE(std::filesystem::exists(sha_path));

        std::ifstream sha_ifs(sha_path);
        ASSERT_TRUE(sha_ifs.good());
        std::string expected_hex;
        sha_ifs >> expected_hex;
        ASSERT_TRUE(expected_hex.size() >= 64u);
        expected_hex = expected_hex.substr(0, 64);

        verify_trace(tzl_path.string(), 2, true);

        const std::string out_path = tempFilePath(makeTempName("golden_out.bin"));
        decompress_trace(tzl_path.string(), out_path, 1, true, 0);
        std::vector<std::uint8_t> out = readFile(out_path);
        std::filesystem::remove(out_path);

        std::string actual_hex = sha256Hex(out);
        ASSERT_TRUE(actual_hex == expected_hex);
        ++verified_count;
    }

    ASSERT_TRUE(verified_count >= 3u);
}

}  // namespace

int main() {
    std::cout << "Running fused codec tests:\n";
    TEST(fused_edge_sizes);
    TEST(fused_arbitrary_bytes);
    TEST(fused_call_depth_and_aliasing);
    TEST(presets_roundtrip);
    TEST(builtin_default_model_loads);
    TEST(seek_index_and_skip);
    TEST(golden_fixture_check);
    return testResult();
}
