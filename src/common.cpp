#include "common.h"

#include <cassert>
#include <memory>
#include <vector>

#include "champsim_trace.h"
#include "gshare_codec.h"
#include "openzl/codecs/zl_ace.h"
#include "openzl/zl_errors.h"

namespace tracezl {

ZL_Report traceDispatchFn(ZL_Graph* graph, ZL_Edge* inputEdges[], size_t numInputs) noexcept {
    ZL_RESULT_DECLARE_SCOPE_REPORT(graph);

    assert(numInputs == 1);
    const ZL_Input* const input = ZL_Edge_getData(inputEdges[0]);
    const size_t inputSize = ZL_Input_numElts(input);

    size_t numInstrs = inputSize / kTraceRecordSize;

    // For each instruction, emit one segment per field tag
    std::vector<unsigned> tags;
    std::vector<size_t> sizes;
    tags.reserve(numInstrs * kNumFieldTags);
    sizes.reserve(numInstrs * kNumFieldTags);

    for (size_t i = 0; i < numInstrs; ++i) {
        for (size_t t = 0; t < kNumFieldTags; ++t) {
            tags.push_back(static_cast<unsigned>(t));
            sizes.push_back(kFieldSchemas[t].byte_width);
        }
    }

    ZL_DispatchInstructions instructions = {.segmentSizes = sizes.data(),
                                            .tags = tags.data(),
                                            .nbSegments = sizes.size(),
                                            .nbTags = kNumFieldTags};

    ZL_TRY_LET(ZL_EdgeList, dispatchEdges, ZL_Edge_runDispatchNode(inputEdges[0], &instructions));

    // Edge 0: tags stream, Edge 1: sizes stream, Edge 2..: data per field tag
    ZL_ERR_IF_ERR(ZL_Edge_setDestination(dispatchEdges.edges[0], ZL_GRAPH_COMPRESS_GENERIC));
    ZL_ERR_IF_ERR(ZL_Edge_setDestination(dispatchEdges.edges[1], ZL_GRAPH_COMPRESS_GENERIC));

    std::vector<ZL_Edge*> outputEdges;
    outputEdges.reserve(kNumFieldTags);

    for (size_t i = 0; i < kNumFieldTags; ++i) {
        ZL_Edge* dataEdge = dispatchEdges.edges[2 + i];

        ZL_NodeID node = ZL_Node_interpretAsLE(kFieldSchemas[i].element_width * 8);
        ZL_TRY_LET(ZL_EdgeList, convertEdges, ZL_Edge_runNode(dataEdge, node));
        assert(convertEdges.nbEdges == 1);

        outputEdges.push_back(convertEdges.edges[0]);
    }

    ZL_GraphIDList customGraphs = ZL_Graph_getCustomGraphs(graph);
    ZL_ERR_IF_NE(customGraphs.nbGraphIDs, kNumFieldTags, graphParameter_invalid);

    for (size_t i = 0; i < kNumFieldTags; ++i) {
        ZL_ERR_IF_ERR(ZL_Edge_setDestination(outputEdges[i], customGraphs.graphids[i]));
    }

    return ZL_returnSuccess();
}

static ZL_NodeID registerGshareSplitEncoder(openzl::Compressor& compressor,
                                              const GshareConfig& config) {
    return openzl::CustomEncoder::registerCustomEncoder(
        compressor, std::make_shared<GshareSplitEncoder>(config));
}

ZL_GraphID registerGraph(openzl::Compressor& compressor, const GshareConfig& config) {
    // Build 7 ACE graphs, one per field stream
    std::vector<ZL_GraphID> aceGraphs;
    for (size_t i = 0; i < kNumFieldTags; ++i) {
        aceGraphs.push_back(ZL_Compressor_buildACEGraph(compressor.get()));
    }

    // Register the gshare split encoder as a custom node
    ZL_NodeID gshareSplitNode = registerGshareSplitEncoder(compressor, config);

    // Create a static graph: GshareSplit -> 7 ACE graphs
    return ZL_Compressor_registerStaticGraph_fromNode(
        compressor.get(), gshareSplitNode, aceGraphs.data(), aceGraphs.size());
}

void registerGshareDecoder(openzl::DCtx& dctx, const GshareConfig& config) {
    dctx.registerCustomDecoder(
        std::make_shared<GshareSplitDecoder>(config));
}

// Register the legacy function graph with ACE parameterization so old serialized
// configs (pre-wrapper, trained against "ChampSimTraceParser") can still deserialize.
// This mirrors the original registerGraph from the base branch.
static void registerLegacyGraph(openzl::Compressor& compressor) {
    auto existing = compressor.getGraph("ChampSimTraceParser");
    if (!existing) {
        ZL_Type inputTypeMask = ZL_Type_serial;
        ZL_FunctionGraphDesc desc = {.name = "ChampSimTraceParser",
                                     .graph_f = traceDispatchFn,
                                     .inputTypeMasks = &inputTypeMask,
                                     .nbInputs = 1,
                                     .customGraphs = NULL,
                                     .nbCustomGraphs = 0,
                                     .localParams = {}};
        existing = compressor.registerFunctionGraph(desc);
    }

    // Build ACE sub-graphs and parameterize (required for deserialization of
    // configs that reference the parameterized "ChampSimTraceParser" graph).
    std::vector<ZL_GraphID> aceGraphs;
    for (size_t i = 0; i < kNumFieldTags; ++i) {
        aceGraphs.push_back(ZL_Compressor_buildACEGraph(compressor.get()));
    }
    openzl::GraphParameters params = {.customGraphs = std::move(aceGraphs)};
    compressor.parameterizeGraph(existing.value(), params);
}

std::unique_ptr<openzl::Compressor> createCompressorFromSerialized(
    openzl::poly::string_view serialized, const GshareConfig& config) {
    auto compressor = std::make_unique<openzl::Compressor>();
    // Register both new and legacy graphs so deserialization succeeds
    // regardless of which graph the config was trained against.
    registerGshareSplitEncoder(*compressor, config);
    registerLegacyGraph(*compressor);
    compressor->deserialize(serialized);
    return compressor;
}

}  // namespace tracezl
