#include "common.h"

#include <array>
#include <cstddef>
#include <memory>
#include <stdexcept>

#include "gshare_codec.h"
#include "openzl/codecs/zl_ace.h"

namespace tracezl {

ZL_GraphID registerGraph(openzl::Compressor& compressor, const GshareConfig& config) {
    std::array<ZL_GraphID, kNumFieldTags> aceGraphs{};
    for (std::size_t i = 0; i < kNumFieldTags; ++i) {
        aceGraphs[i] = ZL_Compressor_buildACEGraph(compressor.get());
        if (!ZL_GraphID_isValid(aceGraphs[i])) {
            throw std::runtime_error("Failed to build ACE graph for gshare stream");
        }
    }

    ZL_NodeID gshareSplitNode = openzl::CustomEncoder::registerCustomEncoder(
        compressor, std::make_shared<GshareSplitEncoder>(config));

    ZL_GraphID graph = ZL_Compressor_registerStaticGraph_fromNode(
        compressor.get(), gshareSplitNode, aceGraphs.data(), aceGraphs.size());
    if (!ZL_GraphID_isValid(graph)) {
        throw std::runtime_error("Failed to register gshare static graph");
    }
    return graph;
}

void registerGshareDecoder(openzl::DCtx& dctx) {
    dctx.registerCustomDecoder(std::make_shared<GshareSplitDecoder>());
}

std::unique_ptr<openzl::Compressor> createCompressorFromSerialized(
    openzl::poly::string_view serialized, const GshareConfig& config,
    openzl::poly::string_view fatBundle) {
    auto compressor = std::make_unique<openzl::Compressor>();
    openzl::CustomEncoder::registerCustomEncoder(*compressor,
                                                 std::make_shared<GshareSplitEncoder>(config));
    compressor->deserialize(serialized, fatBundle);
    return compressor;
}

}  // namespace tracezl
