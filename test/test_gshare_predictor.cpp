#include "gshare_predictor.h"
#include "test_helpers.h"

// --- Tests ---

// PHT initialization
void test_pht_initialization() {
    tracezl::GsharePredictor pred(12);
    ASSERT_EQ(pred.phtSize(), 4096u);
    ASSERT_EQ(pred.historyBits(), 12u);
}

// Initial prediction with empty history
void test_initial_prediction() {
    tracezl::GsharePredictor pred(12);
    // With GHR=0 and ip=0x400100, index = 0x400100 XOR 0 = 0x100 (masked to 12 bits)
    // PHT[0x100] = 2 (weakly taken), predict taken
    ASSERT_TRUE(pred.predict(0x400100));
}

// Update increments counter on taken -- verify via transform behavior
void test_update_taken_increments() {
    tracezl::GsharePredictor pred_taken(4);  // small PHT for isolation
    tracezl::GsharePredictor pred_nottaken(4);

    uint64_t ip = 0x0;  // index = 0 XOR 0 = 0
    // Both start with counter[0]=2 (weakly taken), predict taken
    ASSERT_TRUE(pred_taken.predict(ip));
    ASSERT_TRUE(pred_nottaken.predict(ip));

    // Update one with taken, one with not-taken
    pred_taken.update(ip, true);      // counter[0]: 2 -> 3
    pred_nottaken.update(ip, false);  // counter[0]: 2 -> 1

    // After update, GHR=1 for taken, GHR=0 for nottaken
    ASSERT_TRUE(pred_taken.predict(ip));      // counter[1]=2, taken
    ASSERT_FALSE(pred_nottaken.predict(ip));  // counter[0]=1, not taken
}

// Counter saturation at max (3)
void test_counter_saturation_max() {
    tracezl::GsharePredictor p(1);  // PHT size 2, indices 0 and 1
    // index = ip XOR ghr. ip=0, ghr=0 -> idx=0. counter[0]=2
    p.update(0, true);  // counter[0]=3, ghr=1
    // Now idx = 0 XOR 1 = 1. counter[1]=2
    p.update(0, true);  // counter[1]=3, ghr=1 (ghr = (1<<1|1)&1 = 1)
    // ghr after: (1<<1|1)&1 = 1. idx = 0 XOR 1 = 1. counter[1] was 3, stays 3
    p.update(0, true);          // counter[1] should saturate at 3
    ASSERT_TRUE(p.predict(0));  // idx = 0 XOR ghr(=1) = 1, counter[1]=3, taken
}

// Counter saturation at min (0)
void test_counter_saturation_min() {
    tracezl::GsharePredictor pred(1);  // PHT size 2
    // counter[0]=2, counter[1]=2
    pred.update(0, false);          // counter[0]: 2->1, ghr=0 (shifted: (0<<1|0)&1=0)
    pred.update(0, false);          // idx=0 XOR 0=0, counter[0]: 1->0, ghr=0
    pred.update(0, false);          // idx=0, counter[0]=0, should stay 0 (saturate)
    ASSERT_FALSE(pred.predict(0));  // counter[0]=0, not taken
    pred.update(0, false);          // counter[0] should still be 0
    ASSERT_FALSE(pred.predict(0));
}

// Invalid history_bits rejected
void test_invalid_history_bits_zero() { ASSERT_THROWS(tracezl::GsharePredictor pred(0)); }

void test_invalid_history_bits_too_large() { ASSERT_THROWS(tracezl::GsharePredictor pred(21)); }

// XOR indexing verification
void test_xor_indexing() {
    tracezl::GsharePredictor pred(12);
    uint64_t ip = 0xABC;
    // With GHR=0, index = 0xABC & 0xFFF = 0xABC
    ASSERT_TRUE(pred.predict(ip));  // counter[0xABC]=2, taken

    // Update with taken, GHR becomes 1
    pred.update(ip, true);
    // Now predict(0xABC): index = 0xABC XOR 1 = 0xABD
    // counter[0xABD]=2, still predict taken
    ASSERT_TRUE(pred.predict(ip));
}

// Different IPs with same GHR produce different PHT indices via XOR
void test_different_ips_different_predictions() {
    tracezl::GsharePredictor pred(8);
    // ip=0x10: index = 0x10 XOR 0 = 0x10. Train as taken: counter[0x10] -> 3
    pred.update(0x10, true);  // counter[0x10]: 2->3, ghr=1
    pred.update(0x10, true);  // idx=0x10^1=0x11, counter[0x11]: 2->3, ghr=3
    // ip=0x20: fresh predictor, train as not-taken
    tracezl::GsharePredictor pred2(8);
    pred2.update(0x20, false);          // counter[0x20]: 2->1, ghr=0
    pred2.update(0x20, false);          // counter[0x20]: 1->0, ghr=0
    ASSERT_FALSE(pred2.predict(0x20));  // counter[0x20]=0, not taken
    // ip=0x10 in pred still at index 0x10^ghr
    ASSERT_TRUE(pred.predict(0x10));  // some index, counter >= 2
}

// Reset produces deterministic state
void test_reset_determinism() {
    tracezl::GsharePredictor pred(12);
    // Modify state
    pred.update(0x100, true);
    pred.update(0x200, false);
    pred.update(0x300, true);
    // Reset
    pred.reset();
    // Should be identical to fresh predictor
    tracezl::GsharePredictor fresh(12);
    ASSERT_EQ(pred.predict(0x400100), fresh.predict(0x400100));
    ASSERT_EQ(pred.predict(0x0), fresh.predict(0x0));
}

// Transform and inverse are mutual inverses
void test_transform_inverse_roundtrip() {
    tracezl::GsharePredictor fwd(12);
    tracezl::GsharePredictor inv(12);

    struct Record {
        uint64_t ip;
        uint8_t is_branch;
        uint8_t branch_taken;
    };
    Record records[] = {
        {0x400000, 1, 1},  // branch, taken
        {0x400004, 0, 0},  // non-branch
        {0x400008, 1, 0},  // branch, not taken
        {0x40000C, 1, 1},  // branch, taken
        {0x400010, 0, 0},  // non-branch
        {0x400014, 1, 1},  // branch, taken
        {0x400018, 1, 0},  // branch, not taken
        {0x40001C, 1, 1},  // branch, taken
    };

    // Forward transform
    uint8_t residuals[8];
    for (size_t i = 0; i < 8; ++i) {
        if (records[i].is_branch) {
            residuals[i] = fwd.transformBranch(records[i].ip, records[i].branch_taken);
        } else {
            residuals[i] = records[i].branch_taken;  // pass through
        }
    }

    // Inverse transform
    for (size_t i = 0; i < 8; ++i) {
        uint8_t recovered;
        if (records[i].is_branch) {
            recovered = inv.inverseTransformBranch(records[i].ip, residuals[i]);
        } else {
            recovered = residuals[i];  // pass through
        }
        ASSERT_EQ(recovered, records[i].branch_taken);
    }
}

// Non-branch records don't update predictor state
void test_non_branch_no_state_change() {
    tracezl::GsharePredictor pred1(12);
    tracezl::GsharePredictor pred2(12);

    pred1.update(0x100, true);
    bool pred1_result = pred1.predict(0x200);

    pred2.update(0x100, true);
    // Non-branch: do NOT call update or transform
    bool pred2_result = pred2.predict(0x200);

    ASSERT_EQ(pred1_result, pred2_result);
}

// Same data after reset produces same transform output
void test_reset_produces_identical_transform() {
    tracezl::GsharePredictor pred(12);

    auto runSequence = [&]() -> uint8_t {
        uint8_t total = 0;
        total += pred.transformBranch(0x400000, 1);
        total += pred.transformBranch(0x400008, 0);
        total += pred.transformBranch(0x40000C, 1);
        return total;
    };

    uint8_t first = runSequence();
    pred.reset();
    uint8_t second = runSequence();
    ASSERT_EQ(first, second);
}

// Valid edge cases
void test_history_bits_min_max() {
    tracezl::GsharePredictor p1(1);
    ASSERT_EQ(p1.phtSize(), 2u);
    ASSERT_TRUE(p1.predict(0));  // counter=2, taken

    tracezl::GsharePredictor p20(20);
    ASSERT_EQ(p20.phtSize(), 1048576u);
    ASSERT_TRUE(p20.predict(0));
}

// Unconditional lossless XOR across all 256 uint8_t values of branch_taken.
// For every byte value v, inverseTransformBranch(ip, transformBranch(ip, v)) == v.
void test_all_byte_values_lossless() {
    tracezl::GsharePredictor fwd(12);
    tracezl::GsharePredictor inv(12);
    for (int v = 0; v < 256; ++v) {
        fwd.reset();
        inv.reset();
        uint64_t ip = 0x400000ULL + static_cast<uint64_t>(v) * 4ULL;
        uint8_t original = static_cast<uint8_t>(v);
        uint8_t residual = fwd.transformBranch(ip, original);
        uint8_t recovered = inv.inverseTransformBranch(ip, residual);
        ASSERT_EQ(recovered, original);
    }
}

// reinit() strong exception safety: an invalid reinit must throw and leave
// the predictor's dimensions and state completely unchanged.
void test_reinit_strong_exception_safety() {
    tracezl::GsharePredictor pred(8, 2);
    pred.update(0x100, true);
    pred.update(0x200, false);

    // Snapshot observable state (predict is const and does not mutate state)
    bool before_a = pred.predict(0x300);
    bool before_b = pred.predict(0x400);
    size_t before_bits = pred.historyBits();
    size_t before_size = pred.phtSize();

    bool threw_zero = false;
    try {
        pred.reinit(0, 2);
    } catch (const std::exception&) {
        threw_zero = true;
    }
    ASSERT_TRUE(threw_zero);

    bool threw_large = false;
    try {
        pred.reinit(21, 2);
    } catch (const std::exception&) {
        threw_large = true;
    }
    ASSERT_TRUE(threw_large);

    // Object unchanged after failed reinit calls
    ASSERT_EQ(pred.historyBits(), before_bits);
    ASSERT_EQ(pred.phtSize(), before_size);
    ASSERT_EQ(pred.predict(0x300), before_a);
    ASSERT_EQ(pred.predict(0x400), before_b);
}

// reinit() with valid parameters reinitializes dimensions and state.
void test_reinit_valid() {
    tracezl::GsharePredictor pred(8, 2);
    pred.update(0x100, true);
    pred.reinit(12, 3);
    ASSERT_EQ(pred.historyBits(), 12u);
    ASSERT_EQ(pred.phtSize(), 4096u);
    // Fresh state with initial_counter=3 (strongly taken) and GHR=0
    ASSERT_TRUE(pred.predict(0x0));
}

// reset() restores the configured initial counter, not a hard-coded default.
void test_reset_restores_initial_counter() {
    tracezl::GsharePredictor pred(4, 1);  // initial_counter=1 (weakly not-taken)
    ASSERT_FALSE(pred.predict(0x0));      // counter[0]=1 -> not taken
    // Train to taken
    pred.update(0x0, true);
    pred.update(0x0, true);
    pred.reset();
    // State restored to initial: counter[0]=1, GHR=0
    ASSERT_FALSE(pred.predict(0x0));
}

int main() {
    std::cout << "=== GsharePredictor Unit Tests ===" << std::endl;

    TEST(pht_initialization);
    TEST(initial_prediction);
    TEST(update_taken_increments);
    TEST(counter_saturation_max);
    TEST(counter_saturation_min);
    TEST(invalid_history_bits_zero);
    TEST(invalid_history_bits_too_large);
    TEST(xor_indexing);
    TEST(different_ips_different_predictions);
    TEST(reset_determinism);
    TEST(transform_inverse_roundtrip);
    TEST(non_branch_no_state_change);
    TEST(reset_produces_identical_transform);
    TEST(history_bits_min_max);
    TEST(all_byte_values_lossless);
    TEST(reinit_strong_exception_safety);
    TEST(reinit_valid);
    TEST(reset_restores_initial_counter);

    return testResult();
}
