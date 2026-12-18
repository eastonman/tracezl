#include <cassert>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/CustomDecoder.hpp"
#include "openzl/cpp/CustomEncoder.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_compress.h"
#include "openzl/zl_graph_api.h"

// Minimal prototype: verify that a custom stateful encoder/decoder works with OpenZL.
// This is a trivial XOR transform (XOR each byte with 0x42) to prove the mechanism.

static constexpr uint8_t kXorKey = 0x42;

class XorEncoder : public openzl::CustomEncoder {
public:
    openzl::MultiInputCodecDescription multiInputDescription() const override {
        openzl::MultiInputCodecDescription desc;
        desc.id = 100;
        desc.name = "!XorTransform";
        desc.inputTypes = {openzl::Type::Serial};
        desc.singletonOutputTypes = {openzl::Type::Serial};
        return desc;
    }

    void encode(openzl::EncoderState& state) const override {
        const auto& input = state.inputs()[0];
        auto output = state.createOutput(0, input.numElts(), input.eltWidth());
        assert(input.eltWidth() == 1);
        auto src = openzl::poly::span<const uint8_t>{reinterpret_cast<const uint8_t*>(input.ptr()),
                                                     input.numElts()};
        auto dst =
            openzl::poly::span<uint8_t>{reinterpret_cast<uint8_t*>(output.ptr()), input.numElts()};
        for (size_t i = 0; i < src.size(); ++i) {
            dst[i] = src[i] ^ kXorKey;
        }
        output.commit(dst.size());
    }
};

class XorDecoder : public openzl::CustomDecoder {
public:
    openzl::MultiInputCodecDescription multiInputDescription() const override {
        openzl::MultiInputCodecDescription desc;
        desc.id = 100;
        desc.name = "!XorTransform";
        desc.inputTypes = {openzl::Type::Serial};
        desc.singletonOutputTypes = {openzl::Type::Serial};
        return desc;
    }

    void decode(openzl::DecoderState& state) const override {
        const auto& input = state.singletonInputs()[0];
        auto output = state.createOutput(0, input.numElts(), input.eltWidth());
        assert(input.eltWidth() == 1);
        auto src = openzl::poly::span<const uint8_t>{reinterpret_cast<const uint8_t*>(input.ptr()),
                                                     input.numElts()};
        auto dst =
            openzl::poly::span<uint8_t>{reinterpret_cast<uint8_t*>(output.ptr()), input.numElts()};
        for (size_t i = 0; i < src.size(); ++i) {
            dst[i] = src[i] ^ kXorKey;
        }
        output.commit(dst.size());
    }
};

int main() {
    std::cout << "=== Custom Codec Prototype Test ===" << std::endl;

    // Create compressor and register custom encoder
    openzl::Compressor compressor;
    auto encoderNode =
        openzl::CustomEncoder::registerCustomEncoder(compressor, std::make_shared<XorEncoder>());

    // Create a static graph: input -> XorEncoder -> ZSTD
    auto graph = ZL_Compressor_registerStaticGraph_fromNode1o(compressor.get(), encoderNode,
                                                              ZL_GRAPH_COMPRESS_GENERIC);
    openzl::unwrap(ZL_Compressor_selectStartingGraphID(compressor.get(), graph),
                   "selectStartingGraphID");
    compressor.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    // Create test data
    std::vector<uint8_t> original(1000);
    for (size_t i = 0; i < original.size(); ++i) {
        original[i] = static_cast<uint8_t>(i % 256);
    }

    // Compress
    openzl::CCtx cctx;
    cctx.refCompressor(compressor);
    size_t compBound = ZL_compressBound(original.size());
    std::vector<char> compressed(compBound);
    size_t compressedSize = openzl::unwrap(
        ZL_CCtx_compress(cctx.get(), compressed.data(), compressed.size(),
                         reinterpret_cast<const char*>(original.data()), original.size()),
        "compress");
    compressed.resize(compressedSize);
    std::cout << "  Compressed " << original.size() << " bytes -> " << compressedSize << " bytes"
              << std::endl;

    // Decompress with custom decoder
    openzl::DCtx dctx;
    dctx.registerCustomDecoder(std::make_shared<XorDecoder>());
    auto decompressed =
        dctx.decompressSerial(openzl::poly::string_view(compressed.data(), compressed.size()));
    std::cout << "  Decompressed to " << decompressed.size() << " bytes" << std::endl;

    // Verify round-trip
    assert(decompressed.size() == original.size());
    bool match = (memcmp(decompressed.data(), original.data(), original.size()) == 0);
    std::cout << "  Round-trip: " << (match ? "PASS" : "FAIL") << std::endl;

    if (!match) {
        // Show first mismatch
        for (size_t i = 0; i < original.size(); ++i) {
            if (static_cast<uint8_t>(decompressed[i]) != original[i]) {
                std::cout << "  First mismatch at byte " << i << ": expected " << (int)original[i]
                          << ", got " << (int)(uint8_t)decompressed[i] << std::endl;
                break;
            }
        }
        return 1;
    }

    std::cout << "Custom codec prototype: SUCCESS" << std::endl;
    return 0;
}
