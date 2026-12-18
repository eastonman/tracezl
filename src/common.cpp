#include "common.h"

#include <memory>
#include <vector>

#include "gshare_codec.h"
#include "openzl/codecs/zl_ace.h"

namespace tracezl {

ZL_GraphID registerGraph(openzl::Compressor& compressor, const GshareConfig& config) {
    std::vector<ZL_GraphID> aceGraphs;
    aceGraphs.reserve(kNumFieldTags);
    for (size_t i = 0; i < kNumFieldTags; ++i) {
        aceGraphs.push_back(ZL_Compressor_buildACEGraph(compressor.get()));
    }

    ZL_NodeID gshareSplitNode = openzl::CustomEncoder::registerCustomEncoder(
        compressor, std::make_shared<GshareSplitEncoder>(config));

    return ZL_Compressor_registerStaticGraph_fromNode(compressor.get(), gshareSplitNode,
                                                      aceGraphs.data(), aceGraphs.size());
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
