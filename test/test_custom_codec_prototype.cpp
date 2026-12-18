#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/CustomDecoder.hpp"
#include "openzl/cpp/CustomEncoder.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_compress.h"
#include "openzl/zl_graph_api.h"
#include "presets.h"

namespace {

constexpr uint8_t kXorKey = 0x42;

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
        if (input.eltWidth() != 1) {
            throw std::runtime_error("XorEncoder expects byte-width input");
        }
        auto output = state.createOutput(0, input.numElts(), input.eltWidth());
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
        if (input.eltWidth() != 1) {
            throw std::runtime_error("XorDecoder expects byte-width input");
        }
        auto output = state.createOutput(0, input.numElts(), input.eltWidth());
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

}  // namespace

int main() {
    std::cout << "=== Custom Codec Prototype Test ===\n";

    openzl::Compressor compressor;
    auto encoderNode =
        openzl::CustomEncoder::registerCustomEncoder(compressor, std::make_shared<XorEncoder>());

    auto graph = ZL_Compressor_registerStaticGraph_fromNode1o(compressor.get(), encoderNode,
                                                              ZL_GRAPH_COMPRESS_GENERIC);
    compressor.selectStartingGraph(graph);
    compressor.setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);

    std::vector<uint8_t> original(1000);
    for (size_t i = 0; i < original.size(); ++i) {
        original[i] = static_cast<uint8_t>(i % 256);
    }

    openzl::CCtx cctx;
    cctx.refCompressor(compressor);
    const size_t compBound = ZL_compressBound(original.size());
    std::vector<char> compressed(compBound);
    const size_t compressedSize = cctx.unwrap(
        ZL_CCtx_compress(cctx.get(), compressed.data(), compressed.size(),
                         reinterpret_cast<const char*>(original.data()), original.size()),
        "compress");
    compressed.resize(compressedSize);
    std::cout << "  Compressed " << original.size() << " bytes -> " << compressedSize << " bytes\n";

    openzl::DCtx dctx;
    dctx.registerCustomDecoder(std::make_shared<XorDecoder>());
    const auto decompressed =
        dctx.decompressSerial(openzl::poly::string_view(compressed.data(), compressed.size()));
    std::cout << "  Decompressed to " << decompressed.size() << " bytes\n";

    if (decompressed.size() != original.size()) {
        std::cerr << "  Size mismatch: expected " << original.size() << ", got "
                  << decompressed.size() << "\n";
        return 1;
    }

    const bool match = (std::memcmp(decompressed.data(), original.data(), original.size()) == 0);
    std::cout << "  Round-trip: " << (match ? "PASS" : "FAIL") << "\n";

    if (!match) {
        for (size_t i = 0; i < original.size(); ++i) {
            const uint8_t actual = static_cast<uint8_t>(decompressed[i]);
            if (actual != original[i]) {
                std::cerr << "  First mismatch at byte " << i << ": expected "
                          << static_cast<unsigned>(original[i]) << ", got "
                          << static_cast<unsigned>(actual) << "\n";
                break;
            }
        }
        return 1;
    }

    std::cout << "Custom codec prototype: SUCCESS\n";
    return 0;
}
