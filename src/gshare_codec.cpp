#include "gshare_codec.h"

#include <cassert>
#include <cstring>
#include <vector>

#include "champsim_trace.h"
#include "common.h"

namespace tracezl {

namespace {

openzl::MultiInputCodecDescription makeDescription() {
    // 7 numeric outputs, one per field stream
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

GshareSplitEncoder::GshareSplitEncoder(size_t history_bits) : history_bits_(history_bits) {}

openzl::MultiInputCodecDescription GshareSplitEncoder::multiInputDescription() const {
    return makeDescription();
}

void GshareSplitEncoder::encode(openzl::EncoderState& state) const {
    const auto& input = state.inputs()[0];
    const size_t inputSize = input.numElts();  // serial: numElts = byte count
    const size_t numInstrs = inputSize / kTraceRecordSize;
    assert(inputSize % kTraceRecordSize == 0);

    const auto* rawBytes = reinterpret_cast<const uint8_t*>(input.ptr());

    // Create gshare predictor for this frame
    GsharePredictor predictor(history_bits_);

    // Compute output sizes: numElts = numInstrs * (byte_width / element_width)
    // Create outputs for each field
    std::vector<openzl::OutputRef> outputs;
    outputs.reserve(kNumFieldTags);
    for (size_t t = 0; t < kNumFieldTags; ++t) {
        size_t eltsPerInstr = kFieldSchemas[t].byte_width / kFieldSchemas[t].element_width;
        size_t totalElts = numInstrs * eltsPerInstr;
        outputs.push_back(state.createOutput(
            static_cast<int>(t), totalElts, kFieldSchemas[t].element_width));
    }

    // Process each instruction
    for (size_t i = 0; i < numInstrs; ++i) {
        const auto* record = reinterpret_cast<const trace_instr_format_t*>(
            rawBytes + i * kTraceRecordSize);

        // Apply gshare transform to branch_taken if this is a branch
        uint8_t branchTakenValue = record->branch_taken;
        if (record->is_branch) {
            branchTakenValue = predictor.transformBranch(record->ip, record->branch_taken);
        }

        // Write each field to its output stream
        // Field offsets within the 64-byte record (must match struct layout)
        size_t fieldOffset = 0;
        for (size_t t = 0; t < kNumFieldTags; ++t) {
            const size_t byteWidth = kFieldSchemas[t].byte_width;
            const size_t elemWidth = kFieldSchemas[t].element_width;
            const size_t eltsPerInstr = byteWidth / elemWidth;
            auto* dst = reinterpret_cast<uint8_t*>(outputs[t].ptr());
            size_t dstOffset = i * byteWidth;

            if (t == TAG_BRANCH_TAKEN) {
                // Use the transformed value
                dst[dstOffset] = branchTakenValue;
            } else {
                // Copy raw field bytes
                std::memcpy(dst + dstOffset, rawBytes + i * kTraceRecordSize + fieldOffset,
                            byteWidth);
            }
            fieldOffset += byteWidth;
        }
    }

    // Commit all outputs
    for (size_t t = 0; t < kNumFieldTags; ++t) {
        size_t eltsPerInstr = kFieldSchemas[t].byte_width / kFieldSchemas[t].element_width;
        outputs[t].commit(numInstrs * eltsPerInstr);
    }
}

// --- Decoder ---

GshareSplitDecoder::GshareSplitDecoder(size_t history_bits) : history_bits_(history_bits) {}

openzl::MultiInputCodecDescription GshareSplitDecoder::multiInputDescription() const {
    return makeDescription();
}

void GshareSplitDecoder::decode(openzl::DecoderState& state) const {
    // Read field streams from singleton inputs
    auto inputs = state.singletonInputs();
    assert(inputs.size() == kNumFieldTags);

    // Determine number of instructions from the IP field (first input)
    // ip field: each instruction has 1 element of 8 bytes
    const size_t numInstrs = inputs[TAG_IP].numElts();
    const size_t outputSize = numInstrs * kTraceRecordSize;

    // Create serial output for reassembled trace records
    auto output = state.createOutput(0, outputSize, 1);
    auto* outBytes = reinterpret_cast<uint8_t*>(output.ptr());

    // Create gshare predictor for inverse transform
    GsharePredictor predictor(history_bits_);

    // Reassemble each instruction
    for (size_t i = 0; i < numInstrs; ++i) {
        size_t fieldOffset = 0;
        uint64_t ip = 0;
        uint8_t isBranch = 0;

        for (size_t t = 0; t < kNumFieldTags; ++t) {
            const size_t byteWidth = kFieldSchemas[t].byte_width;
            const auto* src = reinterpret_cast<const uint8_t*>(inputs[t].ptr());
            size_t srcOffset = i * byteWidth;

            // Copy field bytes to output record
            std::memcpy(outBytes + i * kTraceRecordSize + fieldOffset, src + srcOffset, byteWidth);

            // Track ip and is_branch for gshare inverse
            if (t == TAG_IP) {
                std::memcpy(&ip, src + srcOffset, sizeof(ip));
            } else if (t == TAG_IS_BRANCH) {
                isBranch = src[srcOffset];
            } else if (t == TAG_BRANCH_TAKEN && isBranch) {
                // Apply inverse gshare transform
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
