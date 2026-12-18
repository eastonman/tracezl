#include "gshare_predictor.h"

#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace tracezl {

namespace {

inline uint8_t updateCounterBranchless(uint8_t counter, uint8_t takenBit) noexcept {
    const uint8_t canIncrement = static_cast<uint8_t>(counter < GsharePredictor::kMaxCounter);
    const uint8_t canDecrement = static_cast<uint8_t>(counter > 0u);
    const uint8_t increment = static_cast<uint8_t>(takenBit & canIncrement);
    const uint8_t decrement = static_cast<uint8_t>((takenBit ^ 1u) & canDecrement);
    return static_cast<uint8_t>(counter + increment - decrement);
}

}  // namespace

GsharePredictor::GsharePredictor(size_t history_bits, uint8_t initial_counter)
    : history_bits_(0), initial_counter_(0), index_mask_(0), ghr_(0) {
    reinit(history_bits, initial_counter);
}

void GsharePredictor::reinit(size_t history_bits, uint8_t initial_counter) {
    if (history_bits < kMinHistoryBits || history_bits > kMaxHistoryBits) {
        std::ostringstream oss;
        oss << "history_bits must be between " << kMinHistoryBits << " and " << kMaxHistoryBits
            << ", got " << history_bits;
        throw std::invalid_argument(oss.str());
    }
    if (initial_counter > kMaxCounter) {
        std::ostringstream oss;
        oss << "initial_counter must be 0-" << static_cast<unsigned>(kMaxCounter) << ", got "
            << static_cast<unsigned>(initial_counter);
        throw std::invalid_argument(oss.str());
    }

    const size_t phtSize = static_cast<size_t>(1) << history_bits;

    // Prepare the PHT before committing scalar state so that an allocation
    // failure leaves the previous predictor state intact.
    if (pht_.size() != phtSize) {
        std::vector<uint8_t> freshTable(phtSize, initial_counter);
        pht_.swap(freshTable);
    } else {
        std::fill(pht_.begin(), pht_.end(), initial_counter);
    }

    history_bits_ = history_bits;
    initial_counter_ = initial_counter;
    index_mask_ = (static_cast<uint64_t>(1) << history_bits) - 1;
    ghr_ = 0;
}

void GsharePredictor::reset() {
    std::fill(pht_.begin(), pht_.end(), initial_counter_);
    ghr_ = 0;
}

bool GsharePredictor::predict(uint64_t ip) const { return pht_[computeIndex(ip)] >= 2u; }

void GsharePredictor::update(uint64_t ip, bool taken) {
    const size_t idx = computeIndex(ip);
    const uint8_t takenBit = static_cast<uint8_t>(taken);
    pht_[idx] = updateCounterBranchless(pht_[idx], takenBit);
    ghr_ = ((ghr_ << 1) | takenBit) & index_mask_;
}

uint8_t GsharePredictor::transformBranch(uint64_t ip, uint8_t branch_taken) {
    const size_t idx = computeIndex(ip);
    const uint8_t counter = pht_[idx];
    const uint8_t predicted = static_cast<uint8_t>(counter >= 2u);
    const uint8_t actual = static_cast<uint8_t>(branch_taken != 0u);

    pht_[idx] = updateCounterBranchless(counter, actual);
    ghr_ = ((ghr_ << 1) | actual) & index_mask_;

    return static_cast<uint8_t>(branch_taken ^ predicted);
}

uint8_t GsharePredictor::inverseTransformBranch(uint64_t ip, uint8_t residual) {
    const size_t idx = computeIndex(ip);
    const uint8_t counter = pht_[idx];
    const uint8_t predicted = static_cast<uint8_t>(counter >= 2u);
    const uint8_t original = static_cast<uint8_t>(residual ^ predicted);
    const uint8_t actual = static_cast<uint8_t>(original != 0u);

    pht_[idx] = updateCounterBranchless(counter, actual);
    ghr_ = ((ghr_ << 1) | actual) & index_mask_;

    return original;
}

}  // namespace tracezl
