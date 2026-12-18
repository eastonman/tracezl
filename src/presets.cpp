#include "presets.h"

#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "builtin_models.h"
#include "common.h"
#include "fused_codec.h"
#include "openzl/codecs/zl_brute_force_selector.h"
#include "openzl/codecs/zl_delta.h"
#include "openzl/codecs/zl_field_lz.h"
#include "openzl/codecs/zl_generic.h"
#include "openzl/codecs/zl_sparse_num.h"
#include "openzl/codecs/zl_tokenize.h"
#include "openzl/codecs/zl_transformer.h"
#include "openzl/codecs/zl_transpose.h"
#include "openzl/codecs/zl_zstd.h"
#include "openzl/zl_compress.h"
#include "openzl/zl_compressor.h"
#include "openzl/zl_graph_api.h"

namespace tracezl {

namespace {

constexpr int kFastLevel = 6;
constexpr int kDefaultFallbackLevel = 9;
constexpr int kMaxLevel = 19;

// Number of data streams emitted by the fused microarchitecture encoder node:
// 0: ctrl (u8), 1: pc_miss (u64), 2: ip (u64), 3: branch (u8), 4: store (u64), 5: load (u64).
constexpr std::size_t kFusedStreamCount = FusedMicroarchEncoder::kNumOutputs;

ZL_GraphID requireValidGraph(ZL_GraphID g, const char* context) {
    if (!ZL_GraphID_isValid(g)) {
        throw std::runtime_error(std::string("Failed to register OpenZL graph: ") + context);
    }
    return g;
}

std::string toLower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

// Sparse numeric transform with two subordinate graphs.
ZL_GraphID sparseGraph(openzl::Compressor& comp, ZL_GraphID distGraph, ZL_GraphID literalGraph) {
    const std::array<ZL_GraphID, 2> dst = {distGraph, literalGraph};
    return requireValidGraph(ZL_Compressor_registerStaticGraph_fromNode(
                                 comp.get(), ZL_NODE_SPARSE_NUM, dst.data(), dst.size()),
                             "sparse numeric graph");
}

// Transpose-split feeding a Zstd graph at the given level.
ZL_GraphID transposeZstdGraph(openzl::Compressor& comp, int zstdLevel) {
    ZL_GraphID z = requireValidGraph(
        ZL_Compressor_registerZstdGraph_withLevel(comp.get(), zstdLevel), "zstd graph");
    return requireValidGraph(ZL_Compressor_registerTransposeSplitGraph(comp.get(), z),
                             "transpose split graph");
}

// Sorted tokenize where the token stream is delta-coded before Zstd.
ZL_GraphID tokenizeSortedGraph(openzl::Compressor& comp, int zstdLevel) {
    ZL_GraphID z = requireValidGraph(
        ZL_Compressor_registerZstdGraph_withLevel(comp.get(), zstdLevel), "zstd graph");
    ZL_GraphID deltaZ = requireValidGraph(
        ZL_Compressor_registerStaticGraph_fromNode1o(comp.get(), ZL_NODE_DELTA_INT, z),
        "delta int graph");
    return comp.unwrap(
        ZL_Compressor_buildTokenizeGraph(comp.get(), ZL_Type_numeric, true, deltaZ, z),
        "tokenize sorted graph");
}

// Unsorted tokenize with both streams compressed by Zstd at the given level.
ZL_GraphID tokenizeUnsortedGraph(openzl::Compressor& comp, int zstdLevel) {
    ZL_GraphID z = requireValidGraph(
        ZL_Compressor_registerZstdGraph_withLevel(comp.get(), zstdLevel), "zstd graph");
    return comp.unwrap(ZL_Compressor_buildTokenizeGraph(comp.get(), ZL_Type_numeric, false, z, z),
                       "tokenize unsorted graph");
}

ZL_GraphID bruteForceSelector(openzl::Compressor& comp, const std::vector<ZL_GraphID>& candidates) {
    return comp.unwrap(ZL_Compressor_buildBruteForceSelectorGraph(comp.get(), candidates.data(),
                                                                  candidates.size()),
                       "brute force selector");
}

void attachStreamsAndSelect(openzl::Compressor& comp, openzl::NodeID node,
                            const std::array<ZL_GraphID, kFusedStreamCount>& dst) {
    ZL_GraphID g = requireValidGraph(
        ZL_Compressor_registerStaticGraph_fromNode(comp.get(), node, dst.data(), dst.size()),
        "fused static graph");
    comp.selectStartingGraph(g);
}

std::unique_ptr<openzl::Compressor> makeCompressor(int level) {
    auto compressor = std::make_unique<openzl::Compressor>();
    compressor->setParameter(openzl::CParam::FormatVersion, kTracezlOpenzlFormatVersion);
    compressor->setParameter(openzl::CParam::CompressionLevel, level);
    return compressor;
}

std::unique_ptr<openzl::Compressor> makeFastCompressor() {
    auto compressor = makeCompressor(kFastLevel);

    openzl::NodeID node = registerFusedEncoder(
        *compressor, std::make_shared<FusedMicroarchEncoder>(defaultFusedCodecConfig()));

    ZL_GraphID z =
        requireValidGraph(ZL_Compressor_registerZstdGraph_withLevel(compressor->get(), kFastLevel),
                          "fast zstd graph");
    std::array<ZL_GraphID, kFusedStreamCount> dst = {
        z,                 // ctrl (u8)
        ZL_GRAPH_NUMERIC,  // pc_miss (u64)
        ZL_GRAPH_NUMERIC,  // ip (u64)
        z,                 // branch (u8)
        ZL_GRAPH_NUMERIC,  // store (u64)
        ZL_GRAPH_NUMERIC,  // load (u64)
    };
    attachStreamsAndSelect(*compressor, node, dst);
    return compressor;
}

void buildDefaultFallbackGraph(openzl::Compressor& comp, openzl::NodeID node) {
    constexpr int level = kDefaultFallbackLevel;

    ZL_GraphID z = requireValidGraph(ZL_Compressor_registerZstdGraph_withLevel(comp.get(), level),
                                     "fallback zstd graph");
    ZL_GraphID transZ = transposeZstdGraph(comp, level);
    ZL_GraphID sparseZ = sparseGraph(comp, z, z);
    ZL_GraphID tokSort = tokenizeSortedGraph(comp, level);

    ZL_GraphID bf1 =
        bruteForceSelector(comp, {z, ZL_GRAPH_NUMERIC, ZL_GRAPH_TRANSFORMER_NUMERIC, sparseZ});
    ZL_GraphID bf8 = bruteForceSelector(comp, {z, ZL_GRAPH_NUMERIC, ZL_GRAPH_TRANSFORMER_NUMERIC,
                                               ZL_GRAPH_FIELD_LZ, transZ, sparseZ, tokSort});

    std::array<ZL_GraphID, kFusedStreamCount> dst = {
        bf1,  // ctrl (u8)
        bf8,  // pc_miss (u64)
        bf8,  // ip (u64)
        bf1,  // branch (u8)
        bf8,  // store (u64)
        bf8,  // load (u64)
    };
    attachStreamsAndSelect(comp, node, dst);
}

std::unique_ptr<openzl::Compressor> makeDefaultCompressor() {
    auto compressor = makeCompressor(kDefaultFallbackLevel);
    if (tryLoadBuiltinDefaultModel(*compressor)) {
        return compressor;
    }

    static std::atomic<bool> warned_fallback{false};
    if (!warned_fallback.exchange(true, std::memory_order_relaxed)) {
        std::cerr << "Warning: failed to load embedded default model; falling back to "
                     "hand-built selector graph\n";
    }

    auto fallback = makeCompressor(kDefaultFallbackLevel);
    openzl::NodeID node = registerFusedEncoder(
        *fallback, std::make_shared<FusedMicroarchEncoder>(defaultFusedCodecConfig()));
    buildDefaultFallbackGraph(*fallback, node);
    return fallback;
}

std::unique_ptr<openzl::Compressor> makeMaxCompressor() {
    auto compressor = makeCompressor(kMaxLevel);

    openzl::NodeID node = registerFusedEncoder(
        *compressor, std::make_shared<FusedMicroarchEncoder>(defaultFusedCodecConfig()));

    ZL_GraphID z = requireValidGraph(
        ZL_Compressor_registerZstdGraph_withLevel(compressor->get(), kMaxLevel), "max zstd graph");
    ZL_GraphID transZ = transposeZstdGraph(*compressor, kMaxLevel);
    ZL_GraphID sparseZ = sparseGraph(*compressor, z, z);
    ZL_GraphID sparseTransZ = sparseGraph(*compressor, z, transZ);
    ZL_GraphID tokSort = tokenizeSortedGraph(*compressor, kMaxLevel);
    ZL_GraphID tokUnsort = tokenizeUnsortedGraph(*compressor, kMaxLevel);

    ZL_GraphID bf1 = bruteForceSelector(
        *compressor, {z, ZL_GRAPH_NUMERIC, ZL_GRAPH_TRANSFORMER_NUMERIC, sparseZ});
    ZL_GraphID bf8 = bruteForceSelector(
        *compressor, {z, ZL_GRAPH_NUMERIC, ZL_GRAPH_TRANSFORMER_NUMERIC, ZL_GRAPH_FIELD_LZ, transZ,
                      sparseZ, sparseTransZ, tokSort, tokUnsort});

    std::array<ZL_GraphID, kFusedStreamCount> dst = {bf1, bf8, bf8, bf1, bf8, bf8};
    attachStreamsAndSelect(*compressor, node, dst);
    return compressor;
}

}  // namespace

bool tryLoadBuiltinDefaultModel(openzl::Compressor& compressor) {
    const std::size_t modelSize = builtin::defaultModelSize();
    if (modelSize == 0) {
        return false;
    }
    try {
        // The embedded model binds the custom fused encoder node by name, so
        // register it before deserializing the graph.
        registerFusedEncoder(compressor,
                             std::make_shared<FusedMicroarchEncoder>(defaultFusedCodecConfig()));
        compressor.deserialize(openzl::poly::string_view(
            reinterpret_cast<const char*>(builtin::defaultModelData()), modelSize));
        compressor.setParameter(openzl::CParam::FormatVersion, kTracezlOpenzlFormatVersion);
        return true;
    } catch (const openzl::Exception&) {
        return false;
    }
}

CompressionPreset parsePreset(const std::string& name) {
    const std::string key = toLower(name);
    if (key == "fast") {
        return CompressionPreset::kFast;
    }
    if (key == "default") {
        return CompressionPreset::kDefault;
    }
    if (key == "max") {
        return CompressionPreset::kMax;
    }
    throw std::invalid_argument("unknown compression preset: " + name);
}

std::string presetName(CompressionPreset preset) {
    switch (preset) {
        case CompressionPreset::kFast:
            return "fast";
        case CompressionPreset::kDefault:
            return "default";
        case CompressionPreset::kMax:
            return "max";
    }
    throw std::invalid_argument("unknown compression preset");
}

std::unique_ptr<openzl::Compressor> createCompressorForPreset(CompressionPreset preset) {
    switch (preset) {
        case CompressionPreset::kFast:
            return makeFastCompressor();
        case CompressionPreset::kDefault:
            return makeDefaultCompressor();
        case CompressionPreset::kMax:
            return makeMaxCompressor();
    }
    throw std::invalid_argument("unknown compression preset");
}

void registerAllDecoders(openzl::DCtx& dctx) {
    registerFusedDecoder(dctx);
    registerGshareDecoder(dctx);
}

}  // namespace tracezl
