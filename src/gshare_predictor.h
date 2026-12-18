#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tracezl {

// Gshare branch predictor for trace compression.
// Uses XOR of IP lower bits and Global History Register to index a
// Pattern History Table of 2-bit saturating counters.
class GsharePredictor {
public:
    static constexpr uint8_t kDefaultInitialCounter = 2;  // weakly taken
    static constexpr uint8_t kMaxCounter = 3;
    static constexpr size_t kMinHistoryBits = 1;
    static constexpr size_t kMaxHistoryBits = 20;

    explicit GsharePredictor(size_t history_bits, uint8_t initial_counter = kDefaultInitialCounter);

    // Predict branch outcome for the given instruction pointer.
    // Returns true if predicted taken, false if predicted not-taken.
    bool predict(uint64_t ip) const;

    // Update predictor state after observing actual branch outcome.
    // Must be called after predict() for the same ip.
    void update(uint64_t ip, bool taken);

    // Reset predictor state while keeping the allocated PHT storage.
    void reset();

    // Reinitialize predictor dimensions and state without reallocating when
    // the existing PHT capacity is sufficient.
    void reinit(size_t history_bits, uint8_t initial_counter);

    size_t historyBits() const { return history_bits_; }
    size_t phtSize() const { return pht_.size(); }

    // Apply gshare transform to a single branch record.
    // Returns the residual (branch_taken XOR predicted) and updates state.
    uint8_t transformBranch(uint64_t ip, uint8_t branch_taken);

    // Inverse gshare transform: recover original branch_taken from residual.
    // Updates internal state with the recovered outcome.
    uint8_t inverseTransformBranch(uint64_t ip, uint8_t residual);

private:
    size_t computeIndex(uint64_t ip) const noexcept {
        return static_cast<size_t>((ip ^ ghr_) & index_mask_);
    }

    size_t history_bits_;
    uint8_t initial_counter_;
    uint64_t index_mask_;
    uint64_t ghr_;              // Global History Register
    std::vector<uint8_t> pht_;  // Pattern History Table (2-bit counters)
};

}  // namespace tracezl
