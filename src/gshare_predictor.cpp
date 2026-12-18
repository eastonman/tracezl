#include "gshare_predictor.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace tracezl {

GsharePredictor::GsharePredictor(size_t history_bits, uint8_t initial_counter)
    : history_bits_(0), initial_counter_(0), index_mask_(0), ghr_(0) {
    reinit(history_bits, initial_counter);
}

void GsharePredictor::reinit(size_t history_bits, uint8_t initial_counter) {
    if (history_bits < kMinHistoryBits || history_bits > kMaxHistoryBits) {
        throw std::invalid_argument(
            "history_bits must be between " + std::to_string(kMinHistoryBits) + " and " +
            std::to_string(kMaxHistoryBits) + ", got " + std::to_string(history_bits));
    }
    if (initial_counter > kMaxCounter) {
        throw std::invalid_argument("initial_counter must be 0-" +
                                    std::to_string(static_cast<unsigned>(kMaxCounter)) + ", got " +
                                    std::to_string(static_cast<unsigned>(initial_counter)));
    }

    const size_t phtSize = static_cast<size_t>(1) << history_bits;

    // Prepare the PHT before committing scalar state so that an allocation
    // failure leaves the previous predictor state intact.
    if (pht_.capacity() >= phtSize) {
        pht_.assign(phtSize, initial_counter);
    } else {
        std::vector<uint8_t> freshTable(phtSize, initial_counter);
        pht_.swap(freshTable);
    }

    history_bits_ = history_bits;
    initial_counter_ = initial_counter;
    index_mask_ = (static_cast<uint64_t>(1) << history_bits) - 1;
    ghr_ = 0;
}

void GsharePredictor::reset() noexcept {
    std::fill(pht_.begin(), pht_.end(), initial_counter_);
    ghr_ = 0;
}

}  // namespace tracezl
