#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "container.h"
#include "presets.h"

namespace {

// Bounds that keep fuzzing bounded on adversarial inputs.
constexpr std::uint64_t kFuzzMaxTotalDecodedBytes = 256ull * 1024ull * 1024ull;
constexpr std::uint32_t kFuzzMaxFrames = 4096;

// A single thread-local decoder with all custom decoders registered once.
struct DecoderHolder {
    openzl::DCtx dctx;

    DecoderHolder() { tracezl::registerAllDecoders(dctx); }
};

DecoderHolder& decoder() {
    static thread_local DecoderHolder holder;
    return holder;
}

void runOne(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size == 0) {
        return;
    }

    std::istringstream iss{std::string(reinterpret_cast<const char*>(data), size)};
    tracezl::ContainerReader reader(iss);

    const tracezl::StreamHeader& hdr = reader.readHeader();
    if (hdr.schema_id != tracezl::kSchemaChampsimStd64B) {
        return;
    }
    if (hdr.record_size != kTraceRecordSize) {
        return;
    }

    std::uint64_t frame_max = hdr.max_frame_uncomp_bytes;
    if (frame_max > tracezl::kMaxFrameUncompBytesHardCap) {
        frame_max = tracezl::kMaxFrameUncompBytesHardCap;
    }
    if (frame_max < kTraceRecordSize) {
        frame_max = 0;
    }

    openzl::DCtx& dctx = decoder().dctx;

    std::uint64_t total_decoded = 0;
    std::uint32_t frame_count = 0;

    while (true) {
        tracezl::FrameData frame;
        const tracezl::ReadStatus status = reader.readNextFrame(frame);
        if (status == tracezl::kEos) {
            reader.verifyStreamChecksum();
            reader.requireEof();
            return;
        }
        if (status != tracezl::kFrame) {
            return;
        }

        if (++frame_count > kFuzzMaxFrames) {
            return;
        }

        const std::uint64_t decoded_bytes =
            static_cast<std::uint64_t>(frame.uncomp_instrs) * kTraceRecordSize;

        if (decoded_bytes > frame_max) {
            return;
        }
        if (decoded_bytes > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
            return;
        }
        if (total_decoded + decoded_bytes > kFuzzMaxTotalDecodedBytes) {
            return;
        }

        const std::size_t expected = static_cast<std::size_t>(decoded_bytes);
        std::vector<char> decoded_buf(expected);
        char dummy = 0;
        char* const dst = expected > 0 ? decoded_buf.data() : &dummy;
        const void* const src = frame.openzl_frame.empty() ? nullptr : frame.openzl_frame.data();
        const ZL_Report rep =
            ZL_DCtx_decompress(dctx.get(), dst, expected, src, frame.openzl_frame.size());
        if (ZL_isError(rep)) {
            return;
        }
        if (ZL_RES_value(rep) != expected) {
            return;
        }

        reader.updateStreamChecksum(decoded_buf.data(), expected);
        total_decoded += decoded_bytes;
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    try {
        runOne(data, size);
    } catch (const std::exception&) {
        // Malformed or unsupported inputs are rejected without crashing.
    } catch (...) {
        // Defensive catch for non-standard exceptions from external code.
    }
    return 0;
}

#ifdef TRACEZL_FUZZ_STANDALONE
namespace {

void feed(const std::uint8_t* data, std::size_t size) { LLVMFuzzerTestOneInput(data, size); }

std::vector<std::uint8_t> readAll(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file),
                                     std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
    static const std::uint8_t kEmpty[] = {0};
    static const std::uint8_t kZeros[64] = {};
    static const std::uint8_t kHeaderish[] = {
        'T',  'Z',  'L',  '1',   // magic
        0x01, 0x00,              // version
        0x18, 0x00,              // header length
        0x01, 0x00,              // schema id
        0x40, 0x00,              // record size
        0x03, 0x00, 0x00, 0x00,  // flags
        0x00, 0x00, 0x00, 0x04,  // max frame uncompressed bytes
        0x00, 0x00, 0x00, 0x00,  // header checksum placeholder
        0xFF, 0x00, 0x00, 0x00,  // trailing bytes
        0x00, 0x00, 0x00, 0x00,
    };

    feed(kEmpty, 0);
    feed(kZeros, sizeof(kZeros));
    feed(kHeaderish, sizeof(kHeaderish));

    for (int i = 1; i < argc; ++i) {
        const std::vector<std::uint8_t> bytes = readAll(argv[i]);
        if (bytes.empty()) {
            std::cerr << "unable to read input: " << argv[i] << "\n";
            continue;
        }
        feed(bytes.data(), bytes.size());
    }
    return 0;
}
#endif  // TRACEZL_FUZZ_STANDALONE
