#pragma once

#include <memory>

#include "champsim_trace.h"
#include "config_wrapper.h"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_graph_api.h"

namespace tracezl {

// Field tag indices (must match kFieldSchemas order in champsim_trace.h)
enum FieldTag {
    TAG_IP = 0,
    TAG_IS_BRANCH,
    TAG_BRANCH_TAKEN,
    TAG_DEST_REGS,
    TAG_SOURCE_REGS,
    TAG_DEST_MEM,
    TAG_SOURCE_MEM,
};

static_assert(TAG_SOURCE_MEM + 1 == kNumFieldTags,
              "FieldTag enum must have exactly kNumFieldTags entries");

// Graph registration and dispatch
ZL_Report traceDispatchFn(ZL_Graph* graph, ZL_Edge* inputEdges[], size_t numInputs) noexcept;
ZL_GraphID registerGraph(openzl::Compressor& compressor, const GshareConfig& config);
std::unique_ptr<openzl::Compressor> createCompressorFromSerialized(
    openzl::poly::string_view serialized, const GshareConfig& config);

// Register the gshare decoder on a DCtx (required before decompression)
void registerGshareDecoder(openzl::DCtx& dctx, const GshareConfig& config);

}  // namespace tracezl
