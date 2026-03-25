#include "gshare_codec.h"

#include <cassert>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "champsim_trace.h"
#include "common.h"

namespace tracezl {

namespace {

openzl::MultiInputCodecDescription makeDescription() {
    std::vector<openzl::Type> outputTypes(kNumFieldTags, openzl::Type::Numeric);
    return openzl::MultiInputCodecDescription{
        .id = kGshareSplitCodecId,
        .name = std::string(kGshareSplitCodecName),
        .inputTypes = {openzl::Type::Serial},
        .singletonOutputTypes = std::move(outputTypes),
    };
}

}  // namespace

// --- Encoder ---

GshareSplitEncoder::GshareSplitEncoder(const GshareConfig& config) : config_(config) {}

openzl::MultiInputCodecDescription GshareSplitEncoder::multiInputDescription() const {
    return makeDescription();
}

void GshareSplitEncoder::encode(openzl::EncoderState& state) const {
    const auto& input = state.inputs()[0];
    const size_t inputSize = input.numElts();
    const size_t numInstrs = inputSize / kTraceRecordSize;
    assert(inputSize % kTraceRecordSize == 0);

    const auto* rawBytes = reinterpret_cast<const uint8_t*>(input.ptr());

    // Create gshare predictor with config-specified initial counter
    GsharePredictor predictor(config_.history_bits, config_.initial_counter);

    // Create outputs for each field
    std::vector<openzl::OutputRef> outputs;
    outputs.reserve(kNumFieldTags);
    for (size_t t = 0; t < kNumFieldTags; ++t) {
        size_t eltsPerInstr = kFieldSchemas[t].byte_width / kFieldSchemas[t].element_width;
        size_t totalElts = numInstrs * eltsPerInstr;
        outputs.push_back(state.createOutput(
            static_cast<int>(t), totalElts, kFieldSchemas[t].element_width));
    }

    // Field byte offsets within the 64-byte record (must match struct layout order).
    // Precompute once to avoid recalculating per-instruction.
    size_t fieldOffsets[kNumFieldTags];
    fieldOffsets[0] = 0;
    for (size_t t = 1; t < kNumFieldTags; ++t) {
        fieldOffsets[t] = fieldOffsets[t - 1] + kFieldSchemas[t - 1].byte_width;
    }

    for (size_t i = 0; i < numInstrs; ++i) {
        const uint8_t* recordBase = rawBytes + i * kTraceRecordSize;

        // Read fields via memcpy to avoid unaligned access UB
        uint64_t ip;
        uint8_t isBranch;
        uint8_t branchTaken;
        std::memcpy(&ip, recordBase + fieldOffsets[TAG_IP], sizeof(ip));
        isBranch = recordBase[fieldOffsets[TAG_IS_BRANCH]];
        branchTaken = recordBase[fieldOffsets[TAG_BRANCH_TAKEN]];

        uint8_t branchTakenValue = branchTaken;
        if (config_.enabled && isBranch) {
            branchTakenValue = predictor.transformBranch(ip, branchTaken);
        }

        for (size_t t = 0; t < kNumFieldTags; ++t) {
            const size_t byteWidth = kFieldSchemas[t].byte_width;
            auto* dst = reinterpret_cast<uint8_t*>(outputs[t].ptr());
            size_t dstOffset = i * byteWidth;

            if (t == TAG_BRANCH_TAKEN) {
                dst[dstOffset] = branchTakenValue;
            } else {
                std::memcpy(dst + dstOffset, recordBase + fieldOffsets[t], byteWidth);
            }
        }
    }

    for (size_t t = 0; t < kNumFieldTags; ++t) {
        size_t eltsPerInstr = kFieldSchemas[t].byte_width / kFieldSchemas[t].element_width;
        outputs[t].commit(numInstrs * eltsPerInstr);
    }
}

// --- Decoder ---

GshareSplitDecoder::GshareSplitDecoder(const GshareConfig& config) : config_(config) {}

openzl::MultiInputCodecDescription GshareSplitDecoder::multiInputDescription() const {
    return makeDescription();
}

void GshareSplitDecoder::decode(openzl::DecoderState& state) const {
    auto inputs = state.singletonInputs();
    assert(inputs.size() == kNumFieldTags);

    const size_t numInstrs = inputs[TAG_IP].numElts();
    const size_t outputSize = numInstrs * kTraceRecordSize;

    // Validate all field streams have exact element counts before accessing them.
    // Both short and overlong substreams indicate corruption or config mismatch.
    for (size_t t = 0; t < kNumFieldTags; ++t) {
        size_t eltsPerInstr = kFieldSchemas[t].byte_width / kFieldSchemas[t].element_width;
        size_t expectedElts = numInstrs * eltsPerInstr;
        size_t actualElts = inputs[t].numElts();
        if (actualElts != expectedElts) {
            throw std::runtime_error(
                "Corrupted frame: field stream " + std::to_string(t) + " has " +
                std::to_string(actualElts) + " elements, expected " +
                std::to_string(expectedElts));
        }
    }

    auto output = state.createOutput(0, outputSize, 1);
    auto* outBytes = reinterpret_cast<uint8_t*>(output.ptr());

    GsharePredictor predictor(config_.history_bits, config_.initial_counter);

    for (size_t i = 0; i < numInstrs; ++i) {
        size_t fieldOffset = 0;
        uint64_t ip = 0;
        uint8_t isBranch = 0;

        for (size_t t = 0; t < kNumFieldTags; ++t) {
            const size_t byteWidth = kFieldSchemas[t].byte_width;
            const auto* src = reinterpret_cast<const uint8_t*>(inputs[t].ptr());
            size_t srcOffset = i * byteWidth;

            std::memcpy(outBytes + i * kTraceRecordSize + fieldOffset, src + srcOffset, byteWidth);

            if (t == TAG_IP) {
                std::memcpy(&ip, src + srcOffset, sizeof(ip));
            } else if (t == TAG_IS_BRANCH) {
                isBranch = src[srcOffset];
            } else if (t == TAG_BRANCH_TAKEN && config_.enabled && isBranch) {
                uint8_t residual = src[srcOffset];
                uint8_t original = predictor.inverseTransformBranch(ip, residual);
                outBytes[i * kTraceRecordSize + fieldOffset] = original;
            }

            fieldOffset += byteWidth;
        }
    }

    output.commit(outputSize);
}

}  // namespace tracezl
