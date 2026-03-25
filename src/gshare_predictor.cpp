#include "gshare_predictor.h"

#include <sstream>
#include <stdexcept>

namespace tracezl {

GsharePredictor::GsharePredictor(size_t history_bits, uint8_t initial_counter)
    : history_bits_(history_bits), initial_counter_(initial_counter), ghr_(0) {
    if (history_bits < kMinHistoryBits || history_bits > kMaxHistoryBits) {
        std::ostringstream oss;
        oss << "history_bits must be between " << kMinHistoryBits << " and " << kMaxHistoryBits
            << ", got " << history_bits;
        throw std::invalid_argument(oss.str());
    }
    if (initial_counter > kMaxCounter) {
        throw std::invalid_argument(
            "initial_counter must be 0-3, got " + std::to_string(initial_counter));
    }
    index_mask_ = (static_cast<uint64_t>(1) << history_bits) - 1;
    pht_.assign(static_cast<size_t>(1) << history_bits, initial_counter_);
}

size_t GsharePredictor::computeIndex(uint64_t ip) const {
    return static_cast<size_t>((ip ^ ghr_) & index_mask_);
}

bool GsharePredictor::predict(uint64_t ip) const {
    size_t idx = computeIndex(ip);
    return pht_[idx] >= 2;  // MSB of 2-bit counter
}

void GsharePredictor::update(uint64_t ip, bool taken) {
    size_t idx = computeIndex(ip);
    if (taken) {
        if (pht_[idx] < kMaxCounter) {
            ++pht_[idx];
        }
    } else {
        if (pht_[idx] > 0) {
            --pht_[idx];
        }
    }
    ghr_ = ((ghr_ << 1) | (taken ? 1 : 0)) & index_mask_;
}

void GsharePredictor::reset() {
    ghr_ = 0;
    std::fill(pht_.begin(), pht_.end(), initial_counter_);
}

uint8_t GsharePredictor::transformBranch(uint64_t ip, uint8_t branch_taken) {
    bool predicted = predict(ip);
    bool actual = (branch_taken != 0);
    uint8_t residual = (actual ^ predicted) ? 1 : 0;
    update(ip, actual);
    return residual;
}

uint8_t GsharePredictor::inverseTransformBranch(uint64_t ip, uint8_t residual) {
    bool predicted = predict(ip);
    bool actual = (residual != 0) ^ predicted;
    update(ip, actual);
    return actual ? 1 : 0;
}

}  // namespace tracezl
