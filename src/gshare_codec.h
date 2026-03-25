#pragma once

#include <cstddef>

#include "gshare_predictor.h"
#include "openzl/cpp/CustomDecoder.hpp"
#include "openzl/cpp/CustomEncoder.hpp"

namespace tracezl {

// Custom codec ID for the gshare split transform.
// Must be unique within the compressor and match between encoder and decoder.
constexpr unsigned kGshareSplitCodecId = 100;
constexpr const char* kGshareSplitCodecName = "!GshareSplit";

// Default gshare parameters
constexpr size_t kDefaultHistoryBits = 12;

// Custom MI encoder that takes raw trace bytes, applies gshare transform
// to branch_taken, and splits into 7 field streams for ACE compression.
class GshareSplitEncoder : public openzl::CustomEncoder {
public:
    explicit GshareSplitEncoder(size_t history_bits = kDefaultHistoryBits);

    openzl::MultiInputCodecDescription multiInputDescription() const override;
    void encode(openzl::EncoderState& state) const override;

private:
    size_t history_bits_;
};

// Matching MI decoder that takes 7 decoded field streams, applies inverse
// gshare transform, and reassembles into raw trace bytes.
class GshareSplitDecoder : public openzl::CustomDecoder {
public:
    explicit GshareSplitDecoder(size_t history_bits = kDefaultHistoryBits);

    openzl::MultiInputCodecDescription multiInputDescription() const override;
    void decode(openzl::DecoderState& state) const override;

private:
    size_t history_bits_;
};

}  // namespace tracezl
