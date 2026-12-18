#include "frame_reader.h"

#include "openzl/zl_decompress.h"

namespace tracezl {

FrameProbeResult probeFrameBoundary(const char* data, size_t available) {
    if (data == nullptr || available == 0) {
        return {FrameProbeResult::kNeedMoreData, 0};
    }

    ZL_Report sizeReport = ZL_getCompressedSize(data, available);

    if (ZL_isError(sizeReport)) {
        // ZL_getCompressedSize fails for both truncated headers and corrupt data.
        // We cannot distinguish locally -- always report kNeedMoreData so the caller
        // can retry with a larger buffer. The caller should declare corruption only
        // after all input has been exhausted (EOF reached and retries produce no progress).
        return {FrameProbeResult::kNeedMoreData, 0};
    }

    size_t frameSize = ZL_RES_value(sizeReport);
    if (frameSize == 0 || frameSize > available) {
        return {FrameProbeResult::kNeedMoreData, 0};
    }
    return {FrameProbeResult::kOk, frameSize};
}

}  // namespace tracezl
