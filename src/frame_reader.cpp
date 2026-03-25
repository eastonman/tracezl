#include "frame_reader.h"

#include "openzl/zl_decompress.h"

namespace tracezl {

FrameProbeResult probeFrameBoundary(const char* data, size_t available) {
    if (data == nullptr || available == 0) {
        return {FrameProbeResult::kNeedMoreData, 0};
    }

    ZL_Report sizeReport = ZL_getCompressedSize(data, available);

    if (ZL_isError(sizeReport)) {
        // OpenZL returns an error if the header is incomplete or corrupt.
        // We distinguish: if there's very little data, assume we need more;
        // otherwise treat it as corrupt.
        // OpenZL frames need at least a few bytes for the header.
        // A safe heuristic: if we have < 8 bytes, assume incomplete header.
        if (available < 8) {
            return {FrameProbeResult::kNeedMoreData, 0};
        }
        return {FrameProbeResult::kCorrupt, 0};
    }

    size_t frameSize = ZL_RES_value(sizeReport);
    return {FrameProbeResult::kOk, frameSize};
}

}  // namespace tracezl
