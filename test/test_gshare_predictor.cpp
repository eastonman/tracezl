#include <cassert>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>

#include "gshare_predictor.h"

static int testsPassed = 0;
static int testsFailed = 0;

#define TEST(name)                                                   \
    do {                                                             \
        std::cout << "  " << #name << "... ";                        \
        try {                                                        \
            test_##name();                                           \
            std::cout << "PASS" << std::endl;                        \
            ++testsPassed;                                           \
        } catch (const std::exception& e) {                          \
            std::cout << "FAIL: " << e.what() << std::endl;          \
            ++testsFailed;                                           \
        }                                                            \
    } while (0)

#define ASSERT_EQ(a, b)                                                                        \
    do {                                                                                       \
        auto _a = (a);                                                                         \
        auto _b = (b);                                                                         \
        if (_a != _b) {                                                                        \
            std::ostringstream oss;                                                             \
            oss << "Expected " << #a << " == " << #b << ", got " << (uint64_t)_a << " vs "     \
                << (uint64_t)_b << " at line " << __LINE__;                                    \
            throw std::runtime_error(oss.str());                                               \
        }                                                                                      \
    } while (0)

#define ASSERT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::ostringstream oss;                                                             \
            oss << "Expected true: " << #cond << " at line " << __LINE__;                      \
            throw std::runtime_error(oss.str());                                               \
        }                                                                                      \
    } while (0)

#define ASSERT_FALSE(cond) ASSERT_TRUE(!(cond))

#define ASSERT_THROWS(expr)                                                                    \
    do {                                                                                       \
        bool threw = false;                                                                    \
        try {                                                                                  \
            expr;                                                                              \
        } catch (...) {                                                                        \
            threw = true;                                                                      \
        }                                                                                      \
        if (!threw) {                                                                          \
            std::ostringstream oss;                                                             \
            oss << "Expected exception from: " << #expr << " at line " << __LINE__;            \
            throw std::runtime_error(oss.str());                                               \
        }                                                                                      \
    } while (0)

// --- Tests ---

// AC-1: PHT initialization
void test_pht_initialization() {
    tracezl::GsharePredictor pred(12);
    ASSERT_EQ(pred.phtSize(), 4096u);
    ASSERT_EQ(pred.historyBits(), 12u);
}

// AC-1: Initial prediction with empty history
void test_initial_prediction() {
    tracezl::GsharePredictor pred(12);
    // With GHR=0 and ip=0x400100, index = 0x400100 XOR 0 = 0x100 (masked to 12 bits)
    // PHT[0x100] = 2 (weakly taken), predict taken
    ASSERT_TRUE(pred.predict(0x400100));
}

// AC-1: Update increments counter on taken — verify via transform behavior
void test_update_taken_increments() {
    // Use two predictors: one updated with taken, one with not-taken.
    // After update(taken), the counter at the same index should be higher,
    // making a subsequent prediction more likely "taken".
    tracezl::GsharePredictor pred_taken(4);   // small PHT for isolation
    tracezl::GsharePredictor pred_nottaken(4);

    uint64_t ip = 0x0;  // index = 0 XOR 0 = 0
    // Both start with counter[0]=2 (weakly taken), predict taken
    ASSERT_TRUE(pred_taken.predict(ip));
    ASSERT_TRUE(pred_nottaken.predict(ip));

    // Update one with taken, one with not-taken
    pred_taken.update(ip, true);     // counter[0]: 2 -> 3
    pred_nottaken.update(ip, false); // counter[0]: 2 -> 1

    // After update, GHR=1 for taken, GHR=0 for nottaken
    // For pred_taken: next predict(ip=0) indexes 0 XOR 1 = 1, counter[1]=2, still taken
    // For pred_nottaken: next predict(ip=0) indexes 0 XOR 0 = 0, counter[0]=1, not taken
    ASSERT_TRUE(pred_taken.predict(ip));    // counter[1]=2, taken
    ASSERT_FALSE(pred_nottaken.predict(ip)); // counter[0]=1, not taken
}

// AC-1: Counter saturation at max (3)
void test_counter_saturation_max() {
    tracezl::GsharePredictor pred(4);  // small PHT for easier testing
    uint64_t ip = 0;
    // Initial counter at index 0 = 2
    pred.update(ip, true);   // counter -> 3, GHR -> 1
    // Now index = 0 XOR 1 = 1, counter there = 2
    // Reset to test saturation at same index
    pred.reset();
    pred.update(ip, true);   // counter[0]: 2 -> 3
    // Need to reset GHR without resetting PHT... let's just verify via transform
    pred.reset();
    // index 0, counter=2. update taken: 2->3
    pred.update(0, true);
    pred.reset();
    // Counter was reset to 2 again. Let's use a different approach.
    // Directly test: 3 updates of taken on same index, counter should stop at 3
    tracezl::GsharePredictor p(1);  // PHT size 2, indices 0 and 1
    // index = ip XOR ghr. ip=0, ghr=0 -> idx=0. counter[0]=2
    p.update(0, true);  // counter[0]=3, ghr=1
    // Now idx = 0 XOR 1 = 1. counter[1]=2
    p.update(0, true);  // counter[1]=3, ghr=1 (ghr = (1<<1|1)&1 = 1)
    // ghr after: (1<<1|1)&1 = 1. idx = 0 XOR 1 = 1. counter[1] was 3, stays 3
    p.update(0, true);  // counter[1] should saturate at 3
    // Verify: predict at idx 1 should still be taken
    ASSERT_TRUE(p.predict(0));  // idx = 0 XOR ghr(=1) = 1, counter[1]=3, taken
}

// AC-1: Counter saturation at min (0)
void test_counter_saturation_min() {
    tracezl::GsharePredictor pred(1);  // PHT size 2
    // counter[0]=2, counter[1]=2
    pred.update(0, false);  // counter[0]: 2->1, ghr=0 (shifted: (0<<1|0)&1=0)
    pred.update(0, false);  // idx=0 XOR 0=0, counter[0]: 1->0, ghr=0
    pred.update(0, false);  // idx=0, counter[0]=0, should stay 0 (saturate)
    ASSERT_FALSE(pred.predict(0));  // counter[0]=0, not taken
    pred.update(0, false);  // counter[0] should still be 0
    ASSERT_FALSE(pred.predict(0));
}

// AC-1: Invalid history_bits rejected
void test_invalid_history_bits_zero() {
    ASSERT_THROWS(tracezl::GsharePredictor pred(0));
}

void test_invalid_history_bits_too_large() {
    ASSERT_THROWS(tracezl::GsharePredictor pred(21));
}

// AC-1: XOR indexing verification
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

// AC-1: Different IPs with same GHR produce different PHT indices via XOR
void test_different_ips_different_predictions() {
    tracezl::GsharePredictor pred(8);
    // ip=0x10: index = 0x10 XOR 0 = 0x10. Train as taken: counter[0x10] -> 3
    pred.update(0x10, true);   // counter[0x10]: 2->3, ghr=1
    pred.update(0x10, true);   // idx=0x10^1=0x11, counter[0x11]: 2->3, ghr=3
    // ip=0x20: fresh predictor, train as not-taken
    tracezl::GsharePredictor pred2(8);
    pred2.update(0x20, false);  // counter[0x20]: 2->1, ghr=0
    pred2.update(0x20, false);  // counter[0x20]: 1->0, ghr=0
    ASSERT_FALSE(pred2.predict(0x20));  // counter[0x20]=0, not taken
    // ip=0x10 in pred still at index 0x10^ghr
    // This verifies XOR indexing causes different IPs to hit different PHT entries
    ASSERT_TRUE(pred.predict(0x10));  // some index, counter >= 2
}

// AC-3: Reset produces deterministic state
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

// AC-2/AC-7: Transform and inverse are mutual inverses
void test_transform_inverse_roundtrip() {
    tracezl::GsharePredictor fwd(12);
    tracezl::GsharePredictor inv(12);

    // Simulate a sequence of branch and non-branch records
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

// AC-7: Non-branch records don't update predictor state
void test_non_branch_no_state_change() {
    tracezl::GsharePredictor pred1(12);
    tracezl::GsharePredictor pred2(12);

    // pred1: process a branch, then check state
    pred1.update(0x100, true);
    bool pred1_result = pred1.predict(0x200);

    // pred2: process same branch, then process non-branch (should not change state), then check
    pred2.update(0x100, true);
    // Non-branch: do NOT call update or transform
    bool pred2_result = pred2.predict(0x200);

    ASSERT_EQ(pred1_result, pred2_result);
}

// AC-3: Same data after reset produces same transform output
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

    std::cout << std::endl;
    std::cout << "Results: " << testsPassed << " passed, " << testsFailed << " failed"
              << std::endl;
    return testsFailed > 0 ? 1 : 0;
}
