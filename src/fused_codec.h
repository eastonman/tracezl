#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/CustomDecoder.hpp"
#include "openzl/cpp/CustomEncoder.hpp"
#include "openzl/cpp/DCtx.hpp"

namespace tracezl {

enum class BranchPredMode : uint8_t {
    kNone = 0,
    kGshare = 1,
    kBimodal = 2,
    kTournament = 3,
};

struct FusedCodecConfig {
    uint8_t pc_sets_log2 = 13;
    bool enable_mem_stride = true;
    bool enable_rsp_tracker = true;
    bool enable_btb_next_ip = true;
    bool enable_ras = true;
    bool enable_gshare_seen_not_taken_gate = true;
    BranchPredMode branch_mode = BranchPredMode::kTournament;
    uint8_t gshare_bits = 12;
};

FusedCodecConfig defaultFusedCodecConfig();

class FusedMicroarchEncoder : public openzl::CustomEncoder {
public:
    static constexpr uint16_t kCodecId = 204;
    static constexpr const char* kCodecName = "!tracezl.fused";
    static constexpr size_t kNumOutputs = 6;
    static constexpr size_t kNumInputs = 1;

    explicit FusedMicroarchEncoder(FusedCodecConfig cfg = defaultFusedCodecConfig());

    const FusedCodecConfig& config() const { return cfg_; }

    openzl::MultiInputCodecDescription multiInputDescription() const override;
    void encode(openzl::EncoderState& state) const override;

private:
    FusedCodecConfig cfg_;
};

class FusedMicroarchDecoder : public openzl::CustomDecoder {
public:
    static constexpr uint16_t kCodecId = 204;
    static constexpr const char* kCodecName = "!tracezl.fused";
    static constexpr size_t kNumOutputs = 1;
    static constexpr size_t kNumInputs = 6;

    FusedMicroarchDecoder() = default;

    openzl::MultiInputCodecDescription multiInputDescription() const override;
    void decode(openzl::DecoderState& state) const override;
};

openzl::NodeID registerFusedEncoder(openzl::Compressor& compressor,
                                    std::shared_ptr<const FusedMicroarchEncoder> encoder);
void registerFusedDecoder(openzl::DCtx& dctx);

}  // namespace tracezl
