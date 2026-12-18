#include "gshare_codec.h"

#include <array>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "gshare_predictor.h"

namespace tracezl {

namespace {

constexpr uint8_t kCodecWireVersion = 1;
constexpr size_t kCodecWireHeaderSize = 8;
constexpr uint8_t kFlagGshareEnabled = 0x01;
constexpr uint8_t kKnownFlagsMask = kFlagGshareEnabled;

void writeLE32(uint8_t* dst, uint32_t value) noexcept {
    dst[0] = static_cast<uint8_t>(value & 0xFFu);
    dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

uint32_t readLE32(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) | (static_cast<uint32_t>(src[3]) << 24);
}

uint64_t checkedMulU64(uint64_t a, uint64_t b, const char* what) {
    if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a) {
        throw std::runtime_error(std::string("Integer overflow computing ") + what);
    }
    return a * b;
}

size_t checkedToSizeT(uint64_t value, const char* what) {
    if (value > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        throw std::runtime_error(std::string("Value exceeds host size limit while computing ") +
                                 what);
    }
    return static_cast<size_t>(value);
}

uint64_t elementsPerInstruction(size_t tag) {
    return static_cast<uint64_t>(kFieldSchemas[tag].byte_width / kFieldSchemas[tag].element_width);
}

void validateGshareConfig(const GshareConfig& config) {
    if (config.history_bits < GsharePredictor::kMinHistoryBits ||
        config.history_bits > GsharePredictor::kMaxHistoryBits) {
        std::ostringstream oss;
        oss << "Invalid gshare history_bits: " << static_cast<unsigned>(config.history_bits);
        throw std::runtime_error(oss.str());
    }
    if (config.initial_counter > GsharePredictor::kMaxCounter) {
        std::ostringstream oss;
        oss << "Invalid gshare initial_counter: " << static_cast<unsigned>(config.initial_counter);
        throw std::runtime_error(oss.str());
    }
}

std::array<uint8_t, kCodecWireHeaderSize> makeWireHeader(const GshareConfig& config) {
    std::array<uint8_t, kCodecWireHeaderSize> header{};
    header[0] = kCodecWireVersion;
    header[1] = config.enabled ? kFlagGshareEnabled : static_cast<uint8_t>(0);
    header[2] = static_cast<uint8_t>(config.history_bits);
    header[3] = static_cast<uint8_t>(config.initial_counter);
    writeLE32(header.data() + 4, 0u);
    return header;
}

openzl::MultiInputCodecDescription makeDescription() {
    std::vector<openzl::Type> outputTypes(kNumFieldTags, openzl::Type::Numeric);
    openzl::MultiInputCodecDescription desc;
    desc.id = kGshareSplitCodecId;
    desc.name = std::string(kGshareSplitCodecName);
    desc.inputTypes = {openzl::Type::Serial};
    desc.singletonOutputTypes = std::move(outputTypes);
    return desc;
}

}  // namespace

// --- Encoder ---

GshareSplitEncoder::GshareSplitEncoder(const GshareConfig& config) : config_(config) {}

openzl::MultiInputCodecDescription GshareSplitEncoder::multiInputDescription() const {
    return makeDescription();
}

void GshareSplitEncoder::encode(openzl::EncoderState& state) const {
    const auto inputs = state.inputs();
    if (inputs.size() != 1 || inputs[0].eltWidth() != 1) {
        throw std::runtime_error("Corrupted frame: gshare encoder expects a single byte stream");
    }
    const auto& input = inputs[0];
    const size_t inputSize = input.numElts();
    if (inputSize % kTraceRecordSize != 0) {
        throw std::runtime_error("Corrupted frame: input size " + std::to_string(inputSize) +
                                 " is not a multiple of trace record size " +
                                 std::to_string(kTraceRecordSize));
    }
    validateGshareConfig(config_);

    const uint64_t numInstrs64 = static_cast<uint64_t>(inputSize / kTraceRecordSize);
    if (numInstrs64 > kMaxRecordsPerFrame) {
        throw std::runtime_error("Input frame has " + std::to_string(numInstrs64) +
                                 " records, exceeding the maximum of " +
                                 std::to_string(kMaxRecordsPerFrame));
    }
    const size_t numInstrs = static_cast<size_t>(numInstrs64);

    const bool gshareEnabled = config_.enabled;
    thread_local GsharePredictor predictor(GsharePredictor::kMinHistoryBits,
                                           GsharePredictor::kDefaultInitialCounter);
    if (gshareEnabled) {
        predictor.reinit(config_.history_bits, config_.initial_counter);
    }

    const auto header = makeWireHeader(config_);
    state.sendCodecHeader(header.data(), header.size());

    std::array<size_t, kNumFieldTags> outputElts{};
    std::vector<openzl::OutputRef> outputs;
    outputs.reserve(kNumFieldTags);
    for (size_t t = 0; t < kNumFieldTags; ++t) {
        const uint64_t expectedElts64 =
            checkedMulU64(numInstrs64, elementsPerInstruction(t), "output element count");
        outputElts[t] = checkedToSizeT(expectedElts64, "output element count");
        outputs.push_back(
            state.createOutput(static_cast<int>(t), outputElts[t], kFieldSchemas[t].element_width));
    }

    const auto* const rawBytes = reinterpret_cast<const uint8_t*>(input.ptr());

    uint8_t* const ipOut = reinterpret_cast<uint8_t*>(outputs[TAG_IP].ptr());
    uint8_t* const isBranchOut = reinterpret_cast<uint8_t*>(outputs[TAG_IS_BRANCH].ptr());
    uint8_t* const branchTakenOut = reinterpret_cast<uint8_t*>(outputs[TAG_BRANCH_TAKEN].ptr());
    uint8_t* const destRegsOut = reinterpret_cast<uint8_t*>(outputs[TAG_DEST_REGS].ptr());
    uint8_t* const sourceRegsOut = reinterpret_cast<uint8_t*>(outputs[TAG_SOURCE_REGS].ptr());
    uint8_t* const destMemOut = reinterpret_cast<uint8_t*>(outputs[TAG_DEST_MEM].ptr());
    uint8_t* const sourceMemOut = reinterpret_cast<uint8_t*>(outputs[TAG_SOURCE_MEM].ptr());

    constexpr size_t kIpWidth = kFieldSchemas[TAG_IP].byte_width;
    constexpr size_t kIsBranchWidth = kFieldSchemas[TAG_IS_BRANCH].byte_width;
    constexpr size_t kBranchTakenWidth = kFieldSchemas[TAG_BRANCH_TAKEN].byte_width;
    constexpr size_t kDestRegsWidth = kFieldSchemas[TAG_DEST_REGS].byte_width;
    constexpr size_t kSourceRegsWidth = kFieldSchemas[TAG_SOURCE_REGS].byte_width;
    constexpr size_t kDestMemWidth = kFieldSchemas[TAG_DEST_MEM].byte_width;
    constexpr size_t kSourceMemWidth = kFieldSchemas[TAG_SOURCE_MEM].byte_width;
    static_assert(kIsBranchWidth == 1 && kBranchTakenWidth == 1,
                  "Flag fields must be one byte wide");

    for (size_t i = 0; i < numInstrs; ++i) {
        const uint8_t* const record = rawBytes + i * kTraceRecordSize;

        uint64_t ip = 0;
        std::memcpy(&ip, record + kFieldOffsets[TAG_IP], sizeof(ip));
        const uint8_t isBranch = record[kFieldOffsets[TAG_IS_BRANCH]];
        uint8_t branchTaken = record[kFieldOffsets[TAG_BRANCH_TAKEN]];

        if (gshareEnabled && isBranch != 0) {
            branchTaken = predictor.transformBranch(ip, branchTaken);
        }

        std::memcpy(ipOut + i * kIpWidth, record + kFieldOffsets[TAG_IP], kIpWidth);
        isBranchOut[i] = isBranch;
        branchTakenOut[i] = branchTaken;
        std::memcpy(destRegsOut + i * kDestRegsWidth, record + kFieldOffsets[TAG_DEST_REGS],
                    kDestRegsWidth);
        std::memcpy(sourceRegsOut + i * kSourceRegsWidth, record + kFieldOffsets[TAG_SOURCE_REGS],
                    kSourceRegsWidth);
        std::memcpy(destMemOut + i * kDestMemWidth, record + kFieldOffsets[TAG_DEST_MEM],
                    kDestMemWidth);
        std::memcpy(sourceMemOut + i * kSourceMemWidth, record + kFieldOffsets[TAG_SOURCE_MEM],
                    kSourceMemWidth);
    }

    for (size_t t = 0; t < kNumFieldTags; ++t) {
        outputs[t].commit(outputElts[t]);
    }
}

// --- Decoder ---

openzl::MultiInputCodecDescription GshareSplitDecoder::multiInputDescription() const {
    return makeDescription();
}

void GshareSplitDecoder::decode(openzl::DecoderState& state) const {
    const auto header = state.getCodecHeader();
    if (header.size() < 1) {
        throw std::runtime_error("Corrupted frame: missing gshare codec header");
    }

    const uint8_t* const headerData = header.data();
    const uint8_t version = headerData[0];
    if (version != kCodecWireVersion) {
        throw std::runtime_error("Unsupported gshare codec header version: " +
                                 std::to_string(static_cast<unsigned>(version)));
    }
    if (header.size() != kCodecWireHeaderSize) {
        throw std::runtime_error("Invalid gshare codec header: expected " +
                                 std::to_string(kCodecWireHeaderSize) + " bytes, got " +
                                 std::to_string(header.size()));
    }

    const uint8_t flags = headerData[1];
    if ((flags & static_cast<uint8_t>(~kKnownFlagsMask)) != 0) {
        throw std::runtime_error("Invalid gshare codec header flags: " +
                                 std::to_string(static_cast<unsigned>(flags)));
    }
    const bool gshareEnabled = (flags & kFlagGshareEnabled) != 0;

    const size_t historyBits = static_cast<size_t>(headerData[2]);
    if (historyBits < GsharePredictor::kMinHistoryBits ||
        historyBits > GsharePredictor::kMaxHistoryBits) {
        throw std::runtime_error("Invalid gshare history_bits in header: " +
                                 std::to_string(historyBits));
    }

    const uint8_t initialCounter = headerData[3];
    if (initialCounter > GsharePredictor::kMaxCounter) {
        throw std::runtime_error("Invalid gshare initial_counter in header: " +
                                 std::to_string(static_cast<unsigned>(initialCounter)));
    }

    const uint32_t reserved = readLE32(headerData + 4);
    if (reserved != 0u) {
        throw std::runtime_error("Invalid gshare codec header reserved field: " +
                                 std::to_string(reserved));
    }

    auto inputs = state.singletonInputs();
    if (inputs.size() != kNumFieldTags) {
        throw std::runtime_error("Corrupted frame: expected " + std::to_string(kNumFieldTags) +
                                 " field streams, got " + std::to_string(inputs.size()));
    }

    // Validate stream element widths before interpreting any stream metadata
    // or reading through stream pointers.
    for (size_t t = 0; t < kNumFieldTags; ++t) {
        const size_t expectedWidth = kFieldSchemas[t].element_width;
        const size_t actualWidth = inputs[t].eltWidth();
        if (actualWidth != expectedWidth) {
            throw std::runtime_error("Corrupted frame: field stream " + std::to_string(t) +
                                     " has element width " + std::to_string(actualWidth) +
                                     ", expected " + std::to_string(expectedWidth));
        }
    }

    const uint64_t numInstrs64 = static_cast<uint64_t>(inputs[TAG_IP].numElts());
    if (numInstrs64 > kMaxRecordsPerFrame) {
        throw std::runtime_error("Corrupted frame: record count " + std::to_string(numInstrs64) +
                                 " exceeds the maximum of " + std::to_string(kMaxRecordsPerFrame));
    }

    const uint64_t outputSize64 =
        checkedMulU64(numInstrs64, static_cast<uint64_t>(kTraceRecordSize), "decoded frame size");
    const size_t outputSize = checkedToSizeT(outputSize64, "decoded frame size");
    const size_t numInstrs = checkedToSizeT(numInstrs64, "decoded record count");

    for (size_t t = 0; t < kNumFieldTags; ++t) {
        const uint64_t expectedElts64 =
            checkedMulU64(numInstrs64, elementsPerInstruction(t), "field element count");
        const uint64_t actualElts64 = static_cast<uint64_t>(inputs[t].numElts());
        if (actualElts64 != expectedElts64) {
            throw std::runtime_error("Corrupted frame: field stream " + std::to_string(t) +
                                     " has " + std::to_string(actualElts64) +
                                     " elements, expected " + std::to_string(expectedElts64));
        }
    }

    thread_local GsharePredictor predictor(GsharePredictor::kMinHistoryBits,
                                           GsharePredictor::kDefaultInitialCounter);
    if (gshareEnabled) {
        predictor.reinit(historyBits, initialCounter);
    }

    auto output = state.createOutput(0, outputSize, 1);
    uint8_t* const outBytes = reinterpret_cast<uint8_t*>(output.ptr());

    const uint8_t* const ipIn = reinterpret_cast<const uint8_t*>(inputs[TAG_IP].ptr());
    const uint8_t* const isBranchIn = reinterpret_cast<const uint8_t*>(inputs[TAG_IS_BRANCH].ptr());
    const uint8_t* const branchTakenIn =
        reinterpret_cast<const uint8_t*>(inputs[TAG_BRANCH_TAKEN].ptr());
    const uint8_t* const destRegsIn = reinterpret_cast<const uint8_t*>(inputs[TAG_DEST_REGS].ptr());
    const uint8_t* const sourceRegsIn =
        reinterpret_cast<const uint8_t*>(inputs[TAG_SOURCE_REGS].ptr());
    const uint8_t* const destMemIn = reinterpret_cast<const uint8_t*>(inputs[TAG_DEST_MEM].ptr());
    const uint8_t* const sourceMemIn =
        reinterpret_cast<const uint8_t*>(inputs[TAG_SOURCE_MEM].ptr());

    constexpr size_t kIpWidth = kFieldSchemas[TAG_IP].byte_width;
    constexpr size_t kIsBranchWidth = kFieldSchemas[TAG_IS_BRANCH].byte_width;
    constexpr size_t kBranchTakenWidth = kFieldSchemas[TAG_BRANCH_TAKEN].byte_width;
    constexpr size_t kDestRegsWidth = kFieldSchemas[TAG_DEST_REGS].byte_width;
    constexpr size_t kSourceRegsWidth = kFieldSchemas[TAG_SOURCE_REGS].byte_width;
    constexpr size_t kDestMemWidth = kFieldSchemas[TAG_DEST_MEM].byte_width;
    constexpr size_t kSourceMemWidth = kFieldSchemas[TAG_SOURCE_MEM].byte_width;
    static_assert(kIsBranchWidth == 1 && kBranchTakenWidth == 1,
                  "Flag fields must be one byte wide");

    for (size_t i = 0; i < numInstrs; ++i) {
        const uint8_t* const ipSrc = ipIn + i * kIpWidth;
        uint64_t ip = 0;
        std::memcpy(&ip, ipSrc, sizeof(ip));

        const uint8_t isBranch = isBranchIn[i];
        uint8_t branchTaken = branchTakenIn[i];
        if (gshareEnabled && isBranch != 0) {
            branchTaken = predictor.inverseTransformBranch(ip, branchTaken);
        }

        uint8_t* const record = outBytes + i * kTraceRecordSize;
        std::memcpy(record + kFieldOffsets[TAG_IP], ipSrc, kIpWidth);
        record[kFieldOffsets[TAG_IS_BRANCH]] = isBranch;
        record[kFieldOffsets[TAG_BRANCH_TAKEN]] = branchTaken;
        std::memcpy(record + kFieldOffsets[TAG_DEST_REGS], destRegsIn + i * kDestRegsWidth,
                    kDestRegsWidth);
        std::memcpy(record + kFieldOffsets[TAG_SOURCE_REGS], sourceRegsIn + i * kSourceRegsWidth,
                    kSourceRegsWidth);
        std::memcpy(record + kFieldOffsets[TAG_DEST_MEM], destMemIn + i * kDestMemWidth,
                    kDestMemWidth);
        std::memcpy(record + kFieldOffsets[TAG_SOURCE_MEM], sourceMemIn + i * kSourceMemWidth,
                    kSourceMemWidth);
    }

    output.commit(outputSize);
}

}  // namespace tracezl
