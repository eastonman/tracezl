#include "fused_codec.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "champsim_trace.h"
#include "gshare_predictor.h"

namespace tracezl {

static_assert(sizeof(trace_instr_format_t) == kTraceRecordSize,
              "trace_instr_format_t size must equal kTraceRecordSize");
static_assert(std::is_trivially_copyable_v<trace_instr_format_t>,
              "trace_instr_format_t must be trivially copyable");

namespace detail {

constexpr size_t kNumFusedOutputs = FusedMicroarchEncoder::kNumOutputs;
constexpr size_t kHeaderSize = 8;
constexpr size_t kSecondarySize = 4096;
constexpr size_t kRasSize = 16;
constexpr size_t kRasMask = kRasSize - 1;
static_assert((kRasSize & kRasMask) == 0, "kRasSize must be a power of two");
constexpr uint8_t kVersion = 1;
constexpr uint8_t kMinPcSetsLog2 = 1;
constexpr uint8_t kMaxPcSetsLog2 = 14;
constexpr uint8_t kMinGshareBits = 1;
constexpr uint8_t kMaxGshareBits = 20;
constexpr uint8_t kMaxBranchMode = static_cast<uint8_t>(BranchPredMode::kTournament);
constexpr uint8_t kRegStackPointer = 6;
constexpr uint8_t kCtrlFlagPcMiss = 1u << 0;
constexpr uint8_t kCtrlFlagIpMiss = 1u << 1;
constexpr uint8_t kCtrlFlagNonBranchTaken = 1u << 2;
constexpr uint8_t kCtrlValidMask = kCtrlFlagPcMiss | kCtrlFlagIpMiss | kCtrlFlagNonBranchTaken;
constexpr uint8_t kMemMaskReservedBits = 0xC0u;
constexpr size_t kArenaRetainCapBytes = 16u * 1024u * 1024u;

enum StreamIndex : uint8_t {
    kStreamCtrl = 0,
    kStreamPcMiss = 1,
    kStreamIp = 2,
    kStreamBranch = 3,
    kStreamStoreMem = 4,
    kStreamLoadMem = 5,
};

enum : uint8_t {
    kEntryFlagSeenNotTaken = 1u << 0,
    kEntryFlagHasRspSrc = 1u << 1,
    kEntryFlagHasRspDest = 1u << 2,
};

inline int64_t asSigned(uint64_t u) {
    int64_t s;
    std::memcpy(&s, &u, sizeof(s));
    return s;
}

inline uint64_t zigzagEncode(int64_t v) {
    return (static_cast<uint64_t>(v) << 1) ^
           static_cast<uint64_t>(v < 0 ? ~uint64_t{0} : uint64_t{0});
}

inline int64_t zigzagDecode(uint64_t v) {
    const uint64_t half = v >> 1;
    const uint64_t sign = (v & 1ULL) ? ~uint64_t{0} : uint64_t{0};
    return asSigned(half ^ sign);
}

inline bool hasReg(const uint8_t* regs, size_t count, uint8_t reg) {
    for (size_t k = 0; k < count; ++k) {
        if (regs[k] == reg) {
            return true;
        }
    }
    return false;
}

inline uint64_t packStaticSig(uint8_t is_branch, const uint8_t* dest_regs, const uint8_t* src_regs,
                              uint8_t mem_mask) {
    return static_cast<uint64_t>(is_branch) | (static_cast<uint64_t>(dest_regs[0]) << 8) |
           (static_cast<uint64_t>(dest_regs[1]) << 16) |
           (static_cast<uint64_t>(src_regs[0]) << 24) | (static_cast<uint64_t>(src_regs[1]) << 32) |
           (static_cast<uint64_t>(src_regs[2]) << 40) | (static_cast<uint64_t>(src_regs[3]) << 48) |
           (static_cast<uint64_t>(mem_mask) << 56);
}

inline void unpackStaticSig(uint64_t sig, uint8_t& is_branch, uint8_t* dest_regs, uint8_t* src_regs,
                            uint8_t& mem_mask) {
    is_branch = static_cast<uint8_t>(sig & 0xFF);
    dest_regs[0] = static_cast<uint8_t>((sig >> 8) & 0xFF);
    dest_regs[1] = static_cast<uint8_t>((sig >> 16) & 0xFF);
    src_regs[0] = static_cast<uint8_t>((sig >> 24) & 0xFF);
    src_regs[1] = static_cast<uint8_t>((sig >> 32) & 0xFF);
    src_regs[2] = static_cast<uint8_t>((sig >> 40) & 0xFF);
    src_regs[3] = static_cast<uint8_t>((sig >> 48) & 0xFF);
    mem_mask = static_cast<uint8_t>((sig >> 56) & 0xFF);
}

inline uint8_t computeMemMask(const uint64_t* dest_mem, const uint64_t* src_mem) {
    uint8_t m = 0;
    if (dest_mem[0] != 0) {
        m |= static_cast<uint8_t>(1u << 0);
    }
    if (dest_mem[1] != 0) {
        m |= static_cast<uint8_t>(1u << 1);
    }
    for (unsigned s = 0; s < 4; ++s) {
        if (src_mem[s] != 0) {
            m |= static_cast<uint8_t>(1u << (2 + s));
        }
    }
    return m;
}

inline uint8_t encodeFlags(const FusedCodecConfig& cfg) {
    uint8_t f = 0;
    if (cfg.enable_mem_stride) {
        f |= static_cast<uint8_t>(1u << 0);
    }
    if (cfg.enable_rsp_tracker) {
        f |= static_cast<uint8_t>(1u << 1);
    }
    if (cfg.enable_btb_next_ip) {
        f |= static_cast<uint8_t>(1u << 2);
    }
    if (cfg.enable_ras) {
        f |= static_cast<uint8_t>(1u << 3);
    }
    if (cfg.enable_gshare_seen_not_taken_gate) {
        f |= static_cast<uint8_t>(1u << 4);
    }
    return f;
}

inline void validateConfigForEncode(const FusedCodecConfig& cfg) {
    if (cfg.pc_sets_log2 < kMinPcSetsLog2 || cfg.pc_sets_log2 > kMaxPcSetsLog2) {
        throw std::runtime_error("Invalid fused codec pc_sets_log2: " +
                                 std::to_string(static_cast<unsigned>(cfg.pc_sets_log2)));
    }
    if (cfg.gshare_bits < kMinGshareBits || cfg.gshare_bits > kMaxGshareBits) {
        throw std::runtime_error("Invalid fused codec gshare_bits: " +
                                 std::to_string(static_cast<unsigned>(cfg.gshare_bits)));
    }
    if (static_cast<uint8_t>(cfg.branch_mode) > kMaxBranchMode) {
        throw std::runtime_error("Invalid fused codec branch_mode: " +
                                 std::to_string(static_cast<unsigned>(cfg.branch_mode)));
    }
}

inline void validateHeader(const uint8_t* hdr, size_t size) {
    if (size < 1) {
        throw std::runtime_error("Invalid fused codec header size: 0");
    }
    if (hdr[0] != kVersion) {
        throw std::runtime_error("Unsupported fused codec version: " +
                                 std::to_string(static_cast<unsigned>(hdr[0])));
    }
    if (size != kHeaderSize) {
        throw std::runtime_error("Invalid fused codec header size: " + std::to_string(size));
    }
    if (hdr[1] < kMinPcSetsLog2 || hdr[1] > kMaxPcSetsLog2) {
        throw std::runtime_error("Invalid fused codec header pc_sets_log2: " +
                                 std::to_string(static_cast<unsigned>(hdr[1])));
    }
    if ((static_cast<unsigned>(hdr[2]) & 0xE0u) != 0) {
        throw std::runtime_error("Invalid fused codec header flags: " +
                                 std::to_string(static_cast<unsigned>(hdr[2])));
    }
    if (hdr[3] > kMaxBranchMode) {
        throw std::runtime_error("Invalid fused codec header branch_mode: " +
                                 std::to_string(static_cast<unsigned>(hdr[3])));
    }
    if (hdr[4] < kMinGshareBits || hdr[4] > kMaxGshareBits) {
        throw std::runtime_error("Invalid fused codec header gshare_bits: " +
                                 std::to_string(static_cast<unsigned>(hdr[4])));
    }
    for (size_t j = 5; j < kHeaderSize; ++j) {
        if (hdr[j] != 0) {
            throw std::runtime_error("Invalid fused codec header reserved byte at offset " +
                                     std::to_string(j));
        }
    }
}

inline FusedCodecConfig decodeHeader(const uint8_t* hdr) {
    FusedCodecConfig cfg;
    cfg.pc_sets_log2 = hdr[1];
    const uint8_t f = hdr[2];
    cfg.enable_mem_stride = (f & (1u << 0)) != 0;
    cfg.enable_rsp_tracker = (f & (1u << 1)) != 0;
    cfg.enable_btb_next_ip = (f & (1u << 2)) != 0;
    cfg.enable_ras = (f & (1u << 3)) != 0;
    cfg.enable_gshare_seen_not_taken_gate = (f & (1u << 4)) != 0;
    cfg.branch_mode = static_cast<BranchPredMode>(hdr[3]);
    cfg.gshare_bits = hdr[4];
    return cfg;
}

struct StrideState {
    uint64_t last = 0;
    int64_t stride = 0;
    uint8_t conf = 0;
    uint8_t flags = 0;  // bit0: initialized, bit1: has_stride

    bool isInit() const { return (flags & 1u) != 0; }
    bool hasStride() const { return (flags & 2u) != 0; }
    void setInit(bool v) {
        flags = v ? static_cast<uint8_t>(flags | 1u) : static_cast<uint8_t>(flags & ~1u);
    }
    void setHasStride(bool v) {
        flags = v ? static_cast<uint8_t>(flags | 2u) : static_cast<uint8_t>(flags & ~2u);
    }

    uint64_t predict() const {
        if (!isInit()) {
            return 0;
        }
        if (hasStride() && conf >= 2) {
            return last + static_cast<uint64_t>(stride);
        }
        return last;
    }

    void update(uint64_t addr) {
        if (!isInit()) {
            last = addr;
            stride = 0;
            conf = 0;
            setInit(true);
            return;
        }
        const int64_t s = asSigned(addr - last);
        if (!hasStride()) {
            stride = s;
            conf = 1;
            setHasStride(true);
            last = addr;
            return;
        }
        if (s == stride) {
            if (conf < 3) {
                ++conf;
            }
        } else {
            if (conf == 0) {
                stride = s;
            } else {
                --conf;
            }
        }
        last = addr;
    }
};

struct PcEntry {
    uint64_t tag = 0;
    uint64_t static_sig = 0;
    uint64_t taken_target = 0;
    uint32_t epoch = 0;
    uint8_t packed_small = 0;  // bits 0-3: call_len, 4-5: bimodal, 6-7: chooser
    uint8_t fallthrough_len = 0;
    uint8_t flags = 0;  // bit0: seen_not_taken, bit1: has_rsp_src, bit2: has_rsp_dest

    uint8_t callLen() const { return static_cast<uint8_t>(packed_small & 0x0Fu); }
    void setCallLen(uint8_t v) {
        packed_small = static_cast<uint8_t>((packed_small & 0xF0u) | (v & 0x0Fu));
    }
    uint8_t bimodal() const { return static_cast<uint8_t>((packed_small >> 4) & 0x03u); }
    void setBimodal(uint8_t v) {
        packed_small =
            static_cast<uint8_t>((packed_small & 0xCFu) | static_cast<uint8_t>((v & 0x03u) << 4));
    }
    uint8_t chooser() const { return static_cast<uint8_t>((packed_small >> 6) & 0x03u); }
    void setChooser(uint8_t v) {
        packed_small =
            static_cast<uint8_t>((packed_small & 0x3Fu) | static_cast<uint8_t>((v & 0x03u) << 6));
    }
};

static_assert(sizeof(PcEntry) <= 32, "PcEntry must remain compact");

struct PcSet {
    std::array<PcEntry, 2> ways{};
    uint8_t lru = 0;  // index of the least-recently-used way
};

struct PcColdEntry {
    StrideState load0;
    StrideState store0;
};

struct PcColdSet {
    std::array<PcColdEntry, 2> ways{};
};

struct SecondaryStrideEntry {
    uint64_t tag = 0;
    uint32_t epoch = 0;
    StrideState state;
};

struct RasEntry {
    uint64_t call_ip = 0;
    size_t call_set = 0;
    uint8_t call_way = 0;
    uint64_t ret_ip = 0;
};

template <typename T>
void shrinkIfOversized(std::vector<T>& vec) {
    vec.clear();
    if (vec.capacity() * sizeof(T) > kArenaRetainCapBytes) {
        std::vector<T>().swap(vec);
    }
}

struct ScratchArena {
    uint32_t epoch = 0;
    std::vector<PcSet> sets;
    std::vector<PcColdSet> cold_sets;
    std::vector<SecondaryStrideEntry> secondary;
    std::vector<uint64_t> pc_miss;
    std::vector<uint64_t> ip;
    std::vector<uint8_t> branch;
    std::vector<uint64_t> store;
    std::vector<uint64_t> load;
    std::unique_ptr<GsharePredictor> gshare;

    void beginFrame() {
        ++epoch;
        if (epoch == 0) {
            for (auto& s : sets) {
                s.ways[0].epoch = 0;
                s.ways[1].epoch = 0;
            }
            for (auto& e : secondary) {
                e.epoch = 0;
            }
            epoch = 1;
        }
    }

    void clearOutputs() {
        pc_miss.clear();
        ip.clear();
        branch.clear();
        store.clear();
        load.clear();
    }

    void releaseOversizedOutputs() {
        shrinkIfOversized(pc_miss);
        shrinkIfOversized(ip);
        shrinkIfOversized(branch);
        shrinkIfOversized(store);
        shrinkIfOversized(load);
    }

    void ensureSets(size_t count) {
        if (sets.size() < count) {
            sets.resize(count);
        }
        if (cold_sets.size() < count) {
            cold_sets.resize(count);
        }
    }

    void ensureSecondary(size_t count) {
        if (secondary.size() < count) {
            secondary.resize(count);
        }
    }

    void resetGshare(size_t bits) {
        if (gshare) {
            gshare->reinit(bits, GsharePredictor::kDefaultInitialCounter);
        } else {
            gshare =
                std::make_unique<GsharePredictor>(bits, GsharePredictor::kDefaultInitialCounter);
        }
    }
};

inline ScratchArena& threadArena() {
    thread_local ScratchArena arena;
    return arena;
}

template <typename T>
struct SpanReader {
    const uint8_t* base;
    size_t count;
    size_t pos{0};

    SpanReader(const uint8_t* data, size_t c) : base(data), count(c) {
        if (c > std::numeric_limits<size_t>::max() / sizeof(T)) {
            throw std::runtime_error("Corrupted frame: stream element count overflow");
        }
    }

    bool read(T& out) {
        if (pos >= count) {
            return false;
        }
        std::memcpy(&out, base + pos * sizeof(T), sizeof(T));
        ++pos;
        return true;
    }

    bool atEnd() const { return pos == count; }
};

inline void updateBimodalCounter(PcEntry& entry, bool taken) {
    uint8_t c = entry.bimodal();
    if (taken) {
        if (c < 3) {
            ++c;
        }
    } else {
        if (c > 0) {
            --c;
        }
    }
    entry.setBimodal(c);
}

class FusedCore {
public:
    FusedCore(ScratchArena& arena, const FusedCodecConfig& cfg)
        : arena_(arena),
          cfg_(cfg),
          epoch_(arena.epoch),
          pc_log2_(cfg.pc_sets_log2),
          pc_mask_((uint64_t{1} << pc_log2_) - 1) {
        arena_.ensureSets(size_t{1} << pc_log2_);
        arena_.ensureSecondary(kSecondarySize);
        if (cfg_.branch_mode == BranchPredMode::kGshare ||
            cfg_.branch_mode == BranchPredMode::kTournament) {
            arena_.resetGshare(cfg_.gshare_bits);
        }
    }

    size_t setIndex(uint64_t ip) const { return static_cast<size_t>((ip ^ (ip >> 12)) & pc_mask_); }

    int findWayAt(size_t setIdx, uint64_t ip) const {
        const PcSet& s = arena_.sets[setIdx];
        for (int w = 0; w < 2; ++w) {
            if (s.ways[w].epoch == epoch_ && s.ways[w].tag == ip) {
                return w;
            }
        }
        return -1;
    }

    PcEntry& entryAt(size_t setIdx, int way) { return arena_.sets[setIdx].ways[way]; }

    void touchAt(size_t setIdx, int way) { arena_.sets[setIdx].lru = (way == 0) ? 1 : 0; }

    void overwriteAt(size_t setIdx, int way, uint64_t ip, uint64_t sig) {
        PcSet& s = arena_.sets[setIdx];
        initEntry(s.ways[way], ip, sig, epoch_);
        arena_.cold_sets[setIdx].ways[way] = PcColdEntry{};
        s.lru = (way == 0) ? 1 : 0;
    }

    int insertAt(size_t setIdx, uint64_t ip, uint64_t sig) {
        PcSet& s = arena_.sets[setIdx];
        int way;
        if (s.ways[0].epoch != epoch_) {
            way = 0;
        } else if (s.ways[1].epoch != epoch_) {
            way = 1;
        } else {
            way = s.lru;
        }
        overwriteAt(setIdx, way, ip, sig);
        return way;
    }

    uint64_t prevIp() const { return prev_ip_; }

    uint64_t predictNextIp() {
        popped_valid_ = false;
        PcSet& ps = arena_.sets[prev_set_];
        PcEntry& pe = ps.ways[prev_way_];
        const bool pe_valid = pe.epoch == epoch_ && pe.tag == prev_ip_;
        if (prev_taken_) {
            if (cfg_.enable_ras && prev_is_ret_) {
                if (ras_count_ > 0) {
                    const RasEntry re = rasPop();
                    popped_valid_ = true;
                    popped_call_ip_ = re.call_ip;
                    popped_call_set_ = re.call_set;
                    popped_call_way_ = re.call_way;
                    return re.ret_ip;
                }
                if (pe_valid) {
                    return pe.taken_target;
                }
                return 0;
            }
            return pe_valid ? pe.taken_target : 0;
        }
        const uint8_t fl = pe_valid ? pe.fallthrough_len : 0;
        return prev_ip_ + static_cast<uint64_t>(fl);
    }

    void updatePrevEntryOnMiss(uint64_t actual_ip) {
        if (prev_is_ret_ && popped_valid_ && actual_ip > popped_call_ip_) {
            const uint64_t delta = actual_ip - popped_call_ip_;
            if (delta <= 15) {
                PcSet& cs = arena_.sets[popped_call_set_];
                PcEntry& ce = cs.ways[popped_call_way_];
                if (ce.epoch == epoch_ && ce.tag == popped_call_ip_) {
                    ce.setCallLen(static_cast<uint8_t>(delta));
                }
            }
        }
        PcSet& ps = arena_.sets[prev_set_];
        PcEntry& pe = ps.ways[prev_way_];
        if (pe.epoch != epoch_ || pe.tag != prev_ip_) {
            return;
        }
        if (prev_taken_) {
            pe.taken_target = actual_ip;
        } else {
            const uint64_t delta = actual_ip - prev_ip_;
            if (delta >= 1 && delta <= 255) {
                pe.fallthrough_len = static_cast<uint8_t>(delta);
            }
        }
    }

    void commitPrev(uint64_t ip, size_t setIdx, int way, bool taken, bool is_ret) {
        prev_ip_ = ip;
        prev_set_ = setIdx;
        prev_way_ = static_cast<uint8_t>(way);
        prev_taken_ = taken;
        prev_is_ret_ = is_ret;
    }

    uint8_t encodeBranch(uint64_t ip, uint8_t raw, PcEntry& entry) {
        const bool taken = (raw != 0);
        uint8_t pred_bit = 0;
        switch (cfg_.branch_mode) {
            case BranchPredMode::kNone:
                break;
            case BranchPredMode::kBimodal:
                pred_bit = entry.bimodal() >= 2 ? 1 : 0;
                updateBimodalCounter(entry, taken);
                break;
            case BranchPredMode::kGshare:
                if (!cfg_.enable_gshare_seen_not_taken_gate ||
                    (entry.flags & kEntryFlagSeenNotTaken) != 0) {
                    pred_bit = arena_.gshare->predict(ip) ? 1 : 0;
                }
                arena_.gshare->update(ip, taken);
                break;
            case BranchPredMode::kTournament: {
                const bool bimodal_pred = entry.bimodal() >= 2;
                const bool gshare_pred = arena_.gshare->predict(ip);
                pred_bit = (entry.chooser() >= 2 ? gshare_pred : bimodal_pred) ? 1 : 0;
                updateTournament(ip, taken, bimodal_pred, gshare_pred, entry);
                break;
            }
        }
        const uint8_t emitted = static_cast<uint8_t>(raw ^ pred_bit);
        if (raw == 0) {
            entry.flags |= kEntryFlagSeenNotTaken;
        }
        return emitted;
    }

    uint8_t decodeBranch(uint64_t ip, uint8_t emitted, PcEntry& entry) {
        uint8_t raw = emitted;
        switch (cfg_.branch_mode) {
            case BranchPredMode::kNone:
                break;
            case BranchPredMode::kBimodal: {
                const uint8_t pred_bit = entry.bimodal() >= 2 ? 1 : 0;
                raw = static_cast<uint8_t>(emitted ^ pred_bit);
                updateBimodalCounter(entry, raw != 0);
                break;
            }
            case BranchPredMode::kGshare: {
                uint8_t pred_bit = 0;
                if (!cfg_.enable_gshare_seen_not_taken_gate ||
                    (entry.flags & kEntryFlagSeenNotTaken) != 0) {
                    pred_bit = arena_.gshare->predict(ip) ? 1 : 0;
                }
                raw = static_cast<uint8_t>(emitted ^ pred_bit);
                arena_.gshare->update(ip, raw != 0);
                break;
            }
            case BranchPredMode::kTournament: {
                const bool bimodal_pred = entry.bimodal() >= 2;
                const bool gshare_pred = arena_.gshare->predict(ip);
                const uint8_t pred_bit =
                    (entry.chooser() >= 2 ? gshare_pred : bimodal_pred) ? 1 : 0;
                raw = static_cast<uint8_t>(emitted ^ pred_bit);
                updateTournament(ip, raw != 0, bimodal_pred, gshare_pred, entry);
                break;
            }
        }
        if (raw == 0) {
            entry.flags |= kEntryFlagSeenNotTaken;
        }
        return raw;
    }

    uint64_t encodeMem(bool is_store, unsigned slot, uint64_t actual, uint64_t ip, size_t setIdx,
                       int way, const PcEntry& entry) {
        const MemPredInfo info = prepareMemPrediction(is_store, slot, ip, setIdx, way, entry);
        uint64_t emitted;
        if (!info.has_pred) {
            emitted = actual;
        } else {
            emitted = zigzagEncode(asSigned(actual - info.pred));
        }
        finalizeMemPrediction(info, actual);
        return emitted;
    }

    uint64_t decodeMem(bool is_store, unsigned slot, uint64_t emitted, uint64_t ip, size_t setIdx,
                       int way, const PcEntry& entry) {
        const MemPredInfo info = prepareMemPrediction(is_store, slot, ip, setIdx, way, entry);
        uint64_t actual;
        if (!info.has_pred) {
            actual = emitted;
        } else {
            actual = info.pred + static_cast<uint64_t>(zigzagDecode(emitted));
        }
        finalizeMemPrediction(info, actual);
        return actual;
    }

    void updateApproxRsp(const PcEntry& entry, const uint64_t* dest_mem, const uint64_t* src_mem) {
        if (!cfg_.enable_rsp_tracker) {
            return;
        }
        if ((entry.flags & kEntryFlagHasRspDest) == 0) {
            return;
        }
        if (dest_mem[0] != 0) {
            approx_rsp_ = dest_mem[0];
        } else if (src_mem[0] != 0) {
            approx_rsp_ = src_mem[0] + 8;
        }
    }

    bool isReturnInstruction(const PcEntry& entry, uint8_t is_branch, uint8_t branch_taken,
                             uint8_t mem_mask) const {
        return cfg_.enable_ras && is_branch != 0 && branch_taken != 0 &&
               (mem_mask & static_cast<uint8_t>(1u << 2)) != 0 &&
               (mem_mask & static_cast<uint8_t>(1u << 0)) == 0 &&
               (entry.flags & kEntryFlagHasRspDest) != 0;
    }

    void updateRasAfterInstruction(uint64_t ip, size_t setIdx, int way, uint8_t is_branch,
                                   uint8_t branch_taken, uint8_t mem_mask, const PcEntry& entry) {
        if (!cfg_.enable_ras) {
            return;
        }
        if (is_branch == 0 || branch_taken == 0) {
            return;
        }
        const bool is_call = (mem_mask & static_cast<uint8_t>(1u << 0)) != 0 &&
                             (entry.flags & kEntryFlagHasRspDest) != 0;
        if (!is_call) {
            return;
        }
        const uint8_t cl = entry.callLen();
        const uint8_t call_len = cl ? cl : 5;
        RasEntry re;
        re.call_ip = ip;
        re.call_set = setIdx;
        re.call_way = static_cast<uint8_t>(way);
        re.ret_ip = ip + static_cast<uint64_t>(call_len);
        rasPush(re);
    }

private:
    struct MemPredInfo {
        bool has_pred = false;
        bool uses_stride = false;
        uint64_t pred = 0;
        StrideState* stride_state = nullptr;
    };

    void initEntry(PcEntry& e, uint64_t ip, uint64_t sig, uint32_t epoch) {
        uint8_t is_branch = 0;
        uint8_t mem_mask = 0;
        std::array<uint8_t, kNumInstrDestinations> dest_regs{};
        std::array<uint8_t, kNumInstrSources> src_regs{};
        unpackStaticSig(sig, is_branch, dest_regs.data(), src_regs.data(), mem_mask);
        e.tag = ip;
        e.static_sig = sig;
        e.taken_target = 0;
        e.epoch = epoch;
        e.fallthrough_len = 0;
        e.flags = 0;
        if (hasReg(src_regs.data(), src_regs.size(), kRegStackPointer)) {
            e.flags |= kEntryFlagHasRspSrc;
        }
        if (hasReg(dest_regs.data(), dest_regs.size(), kRegStackPointer)) {
            e.flags |= kEntryFlagHasRspDest;
        }
        e.setCallLen(0);
        e.setBimodal(2);
        e.setChooser(1);
    }

    void updateTournament(uint64_t ip, bool taken, bool bimodal_pred, bool gshare_pred,
                          PcEntry& entry) {
        if (bimodal_pred != gshare_pred) {
            uint8_t ch = entry.chooser();
            if (gshare_pred == taken) {
                if (ch < 3) {
                    ++ch;
                }
            } else {
                if (ch > 0) {
                    --ch;
                }
            }
            entry.setChooser(ch);
        }
        updateBimodalCounter(entry, taken);
        arena_.gshare->update(ip, taken);
    }

    size_t secondaryIndex(uint64_t ip, uint64_t encoded_slot) const {
        uint64_t h = (ip >> 3) ^ (ip >> 13);
        h ^= encoded_slot * 0x9e3779b97f4a7c15ULL;
        h ^= 0x85ebca6bULL;
        return static_cast<size_t>(h & (kSecondarySize - 1));
    }

    StrideState& getSecondaryStride(uint64_t ip, bool is_store, unsigned slot) {
        const uint64_t encoded_slot = static_cast<uint64_t>(is_store ? (4u + slot) : slot);
        const uint64_t tag = (ip << 3) | (encoded_slot & 7ULL);
        const size_t idx = secondaryIndex(ip, encoded_slot);
        SecondaryStrideEntry& e = arena_.secondary[idx];
        if (e.epoch != epoch_ || e.tag != tag) {
            e.tag = tag;
            e.epoch = epoch_;
            e.state = StrideState{};
        }
        return e.state;
    }

    MemPredInfo prepareMemPrediction(bool is_store, unsigned slot, uint64_t ip, size_t setIdx,
                                     int way, const PcEntry& entry) {
        MemPredInfo info;
        if (cfg_.enable_rsp_tracker && approx_rsp_ != 0 &&
            (entry.flags & kEntryFlagHasRspSrc) != 0) {
            info.has_pred = true;
            info.pred = approx_rsp_;
            return info;
        }
        if (cfg_.enable_mem_stride) {
            StrideState& st = (slot == 0) ? (is_store ? arena_.cold_sets[setIdx].ways[way].store0
                                                      : arena_.cold_sets[setIdx].ways[way].load0)
                                          : getSecondaryStride(ip, is_store, slot);
            info.has_pred = true;
            info.uses_stride = true;
            info.stride_state = &st;
            info.pred = st.predict();
        }
        return info;
    }

    void finalizeMemPrediction(const MemPredInfo& info, uint64_t actual) {
        if (info.uses_stride && info.stride_state != nullptr) {
            info.stride_state->update(actual);
        }
    }

    void rasPush(const RasEntry& e) {
        ras_[ras_top_] = e;
        ras_top_ = (ras_top_ + 1) & kRasMask;
        if (ras_count_ < kRasSize) {
            ++ras_count_;
        }
    }

    RasEntry rasPop() {
        ras_top_ = (ras_top_ + kRasSize - 1) & kRasMask;
        --ras_count_;
        return ras_[ras_top_];
    }

    ScratchArena& arena_;
    FusedCodecConfig cfg_;
    uint32_t epoch_;
    size_t pc_log2_;
    uint64_t pc_mask_{0};
    uint64_t approx_rsp_{0};
    std::array<RasEntry, kRasSize> ras_{};
    size_t ras_top_{0};
    size_t ras_count_{0};
    uint64_t prev_ip_{0};
    size_t prev_set_{0};
    uint8_t prev_way_{0};
    bool prev_taken_{false};
    bool prev_is_ret_{false};
    bool popped_valid_{false};
    uint64_t popped_call_ip_{0};
    size_t popped_call_set_{0};
    uint8_t popped_call_way_{0};
};

inline openzl::MultiInputCodecDescription makeFusedDescription() {
    std::vector<openzl::Type> outputTypes(FusedMicroarchEncoder::kNumOutputs,
                                          openzl::Type::Numeric);
    openzl::MultiInputCodecDescription desc;
    desc.id = FusedMicroarchEncoder::kCodecId;
    desc.name = std::string(FusedMicroarchEncoder::kCodecName);
    desc.inputTypes = {openzl::Type::Serial};
    desc.singletonOutputTypes = std::move(outputTypes);
    return desc;
}

}  // namespace detail

FusedCodecConfig defaultFusedCodecConfig() { return FusedCodecConfig{}; }

FusedMicroarchEncoder::FusedMicroarchEncoder(FusedCodecConfig cfg) : cfg_(cfg) {}

openzl::MultiInputCodecDescription FusedMicroarchEncoder::multiInputDescription() const {
    return detail::makeFusedDescription();
}

void FusedMicroarchEncoder::encode(openzl::EncoderState& state) const {
    const auto inputs = state.inputs();
    if (inputs.size() != 1 || inputs[0].eltWidth() != 1) {
        throw std::runtime_error("Corrupted frame: fused encoder expects a single byte stream");
    }
    const auto& input = inputs[0];
    const size_t inputSize = input.numElts();
    if (inputSize % kTraceRecordSize != 0) {
        throw std::runtime_error("Corrupted frame: input size " + std::to_string(inputSize) +
                                 " is not a multiple of trace record size " +
                                 std::to_string(kTraceRecordSize));
    }
    const size_t n = inputSize / kTraceRecordSize;
    if (static_cast<uint64_t>(n) > kMaxRecordsPerFrame) {
        throw std::runtime_error("Input frame has " + std::to_string(n) +
                                 " records, exceeding the maximum of " +
                                 std::to_string(kMaxRecordsPerFrame));
    }
    const uint8_t* const inputPtr = reinterpret_cast<const uint8_t*>(input.ptr());

    detail::validateConfigForEncode(cfg_);

    std::array<uint8_t, detail::kHeaderSize> hdr{};
    hdr[0] = detail::kVersion;
    hdr[1] = cfg_.pc_sets_log2;
    hdr[2] = detail::encodeFlags(cfg_);
    hdr[3] = static_cast<uint8_t>(cfg_.branch_mode);
    hdr[4] = cfg_.gshare_bits;
    state.sendCodecHeader(hdr.data(), hdr.size());

    openzl::OutputRef ctrlRef = state.createOutput(detail::kStreamCtrl, n, 1);
    uint8_t* const ctrlOut = reinterpret_cast<uint8_t*>(ctrlRef.ptr());

    detail::ScratchArena& arena = detail::threadArena();
    arena.beginFrame();
    arena.clearOutputs();
    const size_t sparseHint = std::min<size_t>(n / 4, 65536u);
    arena.pc_miss.reserve(sparseHint);
    arena.ip.reserve(cfg_.enable_btb_next_ip ? sparseHint : n);
    arena.branch.reserve(n / 4);
    arena.store.reserve(n / 4);
    arena.load.reserve(n / 2);

    detail::FusedCore core(arena, cfg_);

    for (size_t i = 0; i < n; ++i) {
        trace_instr_format_t rec;
        std::memcpy(&rec, inputPtr + i * kTraceRecordSize, kTraceRecordSize);

        const uint64_t ip = rec.ip;
        const uint8_t is_branch = rec.is_branch;
        const uint8_t branch_taken = rec.branch_taken;
        const uint8_t mem_mask = detail::computeMemMask(rec.destination_memory, rec.source_memory);

        uint8_t ctrl_byte = 0;

        if (cfg_.enable_btb_next_ip) {
            if (i == 0) {
                ctrl_byte |= detail::kCtrlFlagIpMiss;
                arena.ip.push_back(detail::zigzagEncode(detail::asSigned(ip)));
            } else {
                const uint64_t pred = core.predictNextIp();
                if (ip != pred) {
                    ctrl_byte |= detail::kCtrlFlagIpMiss;
                    arena.ip.push_back(detail::zigzagEncode(detail::asSigned(ip - core.prevIp())));
                    core.updatePrevEntryOnMiss(ip);
                }
            }
        } else {
            arena.ip.push_back(ip);
        }

        const size_t setIdx = core.setIndex(ip);
        int way = core.findWayAt(setIdx, ip);
        const uint64_t sig = detail::packStaticSig(is_branch, rec.destination_registers,
                                                   rec.source_registers, mem_mask);
        if (way >= 0 && core.entryAt(setIdx, way).static_sig == sig) {
            core.touchAt(setIdx, way);
        } else {
            ctrl_byte |= detail::kCtrlFlagPcMiss;
            arena.pc_miss.push_back(sig);
            if (way >= 0) {
                core.overwriteAt(setIdx, way, ip, sig);
            } else {
                way = core.insertAt(setIdx, ip, sig);
            }
        }
        detail::PcEntry& entry = core.entryAt(setIdx, way);

        if (is_branch != 0) {
            arena.branch.push_back(core.encodeBranch(ip, branch_taken, entry));
        } else if (branch_taken != 0) {
            ctrl_byte |= detail::kCtrlFlagNonBranchTaken;
            arena.branch.push_back(branch_taken);
        }

        for (unsigned s = 0; s < kNumInstrSources; ++s) {
            if ((mem_mask & static_cast<uint8_t>(1u << (2 + s))) == 0) {
                continue;
            }
            arena.load.push_back(
                core.encodeMem(false, s, rec.source_memory[s], ip, setIdx, way, entry));
        }

        for (unsigned s = 0; s < kNumInstrDestinations; ++s) {
            if ((mem_mask & static_cast<uint8_t>(1u << s)) == 0) {
                continue;
            }
            arena.store.push_back(
                core.encodeMem(true, s, rec.destination_memory[s], ip, setIdx, way, entry));
        }

        core.updateApproxRsp(entry, rec.destination_memory, rec.source_memory);
        const bool taken = (is_branch != 0 && branch_taken != 0);
        const bool is_ret = core.isReturnInstruction(entry, is_branch, branch_taken, mem_mask);
        core.updateRasAfterInstruction(ip, setIdx, way, is_branch, branch_taken, mem_mask, entry);
        core.commitPrev(ip, setIdx, way, taken, is_ret);
        ctrlOut[i] = ctrl_byte;
    }

    ctrlRef.commit(n);

    struct EmitSpec {
        size_t id;
        const void* data;
        size_t numElts;
        size_t eltWidth;
    };
    const std::array<EmitSpec, detail::kNumFusedOutputs - 1> specs = {{
        {detail::kStreamPcMiss, arena.pc_miss.data(), arena.pc_miss.size(), sizeof(uint64_t)},
        {detail::kStreamIp, arena.ip.data(), arena.ip.size(), sizeof(uint64_t)},
        {detail::kStreamBranch, arena.branch.data(), arena.branch.size(), 1},
        {detail::kStreamStoreMem, arena.store.data(), arena.store.size(), sizeof(uint64_t)},
        {detail::kStreamLoadMem, arena.load.data(), arena.load.size(), sizeof(uint64_t)},
    }};

    for (const auto& spec : specs) {
        openzl::OutputRef ref =
            state.createOutput(static_cast<int>(spec.id), spec.numElts, spec.eltWidth);
        if (spec.numElts > 0) {
            std::memcpy(ref.ptr(), spec.data, spec.numElts * spec.eltWidth);
        }
        ref.commit(spec.numElts);
    }

    arena.releaseOversizedOutputs();
}

openzl::MultiInputCodecDescription FusedMicroarchDecoder::multiInputDescription() const {
    return detail::makeFusedDescription();
}

void FusedMicroarchDecoder::decode(openzl::DecoderState& state) const {
    const auto header = state.getCodecHeader();
    detail::validateHeader(header.data(), header.size());
    const FusedCodecConfig cfg = detail::decodeHeader(header.data());

    auto inputs = state.singletonInputs();
    if (inputs.size() != kNumInputs) {
        throw std::runtime_error("Corrupted frame: expected " + std::to_string(kNumInputs) +
                                 " field streams, got " + std::to_string(inputs.size()));
    }

    const std::array<size_t, kNumInputs> expectedWidths = {1, sizeof(uint64_t), sizeof(uint64_t),
                                                           1, sizeof(uint64_t), sizeof(uint64_t)};
    for (size_t t = 0; t < kNumInputs; ++t) {
        if (inputs[t].eltWidth() != expectedWidths[t]) {
            throw std::runtime_error("Corrupted frame: field stream " + std::to_string(t) +
                                     " has element width " + std::to_string(inputs[t].eltWidth()) +
                                     ", expected " + std::to_string(expectedWidths[t]));
        }
    }

    const size_t n = inputs[detail::kStreamCtrl].numElts();
    if (static_cast<uint64_t>(n) > kMaxRecordsPerFrame) {
        throw std::runtime_error("Corrupted frame: record count " + std::to_string(n) +
                                 " exceeds the maximum of " + std::to_string(kMaxRecordsPerFrame));
    }
    if (n > std::numeric_limits<size_t>::max() / kTraceRecordSize) {
        throw std::runtime_error("Corrupted frame: record count overflow");
    }

    // Validate all secondary stream counts before allocating the output buffer.
    const size_t pcMissElts = inputs[detail::kStreamPcMiss].numElts();
    const size_t ipElts = inputs[detail::kStreamIp].numElts();
    const size_t branchElts = inputs[detail::kStreamBranch].numElts();
    const size_t storeElts = inputs[detail::kStreamStoreMem].numElts();
    const size_t loadElts = inputs[detail::kStreamLoadMem].numElts();

    if (pcMissElts > n || (n > 0 && pcMissElts == 0)) {
        throw std::runtime_error("Corrupted frame: invalid pc-miss stream element count");
    }
    if (cfg.enable_btb_next_ip) {
        if (ipElts > n || (n > 0 && ipElts == 0)) {
            throw std::runtime_error("Corrupted frame: invalid ip stream element count");
        }
    } else if (ipElts != n) {
        throw std::runtime_error("Corrupted frame: ip stream count does not match record count");
    }
    if (branchElts > n) {
        throw std::runtime_error("Corrupted frame: branch stream exceeds record count");
    }
    if (storeElts > n * kNumInstrDestinations) {
        throw std::runtime_error("Corrupted frame: store stream exceeds maximum slot count");
    }
    if (loadElts > n * kNumInstrSources) {
        throw std::runtime_error("Corrupted frame: load stream exceeds maximum slot count");
    }

    const size_t outBytes = n * kTraceRecordSize;
    const uint8_t* const ctrlPtr =
        reinterpret_cast<const uint8_t*>(inputs[detail::kStreamCtrl].ptr());
    detail::SpanReader<uint64_t> pcMissR(
        reinterpret_cast<const uint8_t*>(inputs[detail::kStreamPcMiss].ptr()), pcMissElts);
    detail::SpanReader<uint64_t> ipR(
        reinterpret_cast<const uint8_t*>(inputs[detail::kStreamIp].ptr()), ipElts);
    detail::SpanReader<uint8_t> branchR(
        reinterpret_cast<const uint8_t*>(inputs[detail::kStreamBranch].ptr()), branchElts);
    detail::SpanReader<uint64_t> storeR(
        reinterpret_cast<const uint8_t*>(inputs[detail::kStreamStoreMem].ptr()), storeElts);
    detail::SpanReader<uint64_t> loadR(
        reinterpret_cast<const uint8_t*>(inputs[detail::kStreamLoadMem].ptr()), loadElts);

    detail::ScratchArena& arena = detail::threadArena();
    arena.beginFrame();

    openzl::OutputRef output = state.createOutput(0, outBytes, 1);
    uint8_t* const out = reinterpret_cast<uint8_t*>(output.ptr());

    detail::FusedCore core(arena, cfg);

    for (size_t i = 0; i < n; ++i) {
        const uint8_t ctrl_byte = ctrlPtr[i];
        if ((ctrl_byte & static_cast<uint8_t>(~detail::kCtrlValidMask)) != 0) {
            throw std::runtime_error("Corrupted frame: unsupported control bits set");
        }

        uint64_t ip = 0;
        if (cfg.enable_btb_next_ip) {
            if (i == 0) {
                if ((ctrl_byte & detail::kCtrlFlagIpMiss) == 0) {
                    throw std::runtime_error("Corrupted frame: missing IP flag on initial record");
                }
                uint64_t z = 0;
                if (!ipR.read(z)) {
                    throw std::runtime_error("Corrupted frame: truncated ip stream");
                }
                ip = static_cast<uint64_t>(detail::zigzagDecode(z));
            } else {
                const uint64_t pred = core.predictNextIp();
                if ((ctrl_byte & detail::kCtrlFlagIpMiss) != 0) {
                    uint64_t z = 0;
                    if (!ipR.read(z)) {
                        throw std::runtime_error("Corrupted frame: truncated ip stream");
                    }
                    ip = core.prevIp() + static_cast<uint64_t>(detail::zigzagDecode(z));
                    if (ip == pred) {
                        throw std::runtime_error("Corrupted frame: non-canonical IP miss on hit");
                    }
                    core.updatePrevEntryOnMiss(ip);
                } else {
                    ip = pred;
                }
            }
        } else {
            if ((ctrl_byte & detail::kCtrlFlagIpMiss) != 0) {
                throw std::runtime_error("Corrupted frame: IP miss flag set with BTB disabled");
            }
            if (!ipR.read(ip)) {
                throw std::runtime_error("Corrupted frame: truncated ip stream");
            }
        }

        const size_t setIdx = core.setIndex(ip);
        int way = core.findWayAt(setIdx, ip);
        if ((ctrl_byte & detail::kCtrlFlagPcMiss) != 0) {
            uint64_t sig = 0;
            if (!pcMissR.read(sig)) {
                throw std::runtime_error("Corrupted frame: truncated pc-miss stream");
            }
            if (((sig >> 56) & detail::kMemMaskReservedBits) != 0) {
                throw std::runtime_error("Corrupted frame: reserved mem_mask bits set");
            }
            if (way >= 0) {
                if (core.entryAt(setIdx, way).static_sig == sig) {
                    throw std::runtime_error("Corrupted frame: non-canonical PC miss on hit");
                }
                core.overwriteAt(setIdx, way, ip, sig);
            } else {
                way = core.insertAt(setIdx, ip, sig);
            }
        } else {
            if (way < 0) {
                throw std::runtime_error("Corrupted frame: unknown pc cache entry");
            }
            core.touchAt(setIdx, way);
        }
        detail::PcEntry& entry = core.entryAt(setIdx, way);

        uint8_t is_branch = 0;
        uint8_t mem_mask = 0;
        std::array<uint8_t, kNumInstrDestinations> dest_regs{};
        std::array<uint8_t, kNumInstrSources> src_regs{};
        detail::unpackStaticSig(entry.static_sig, is_branch, dest_regs.data(), src_regs.data(),
                                mem_mask);

        uint8_t branch_taken = 0;
        if (is_branch != 0) {
            if ((ctrl_byte & detail::kCtrlFlagNonBranchTaken) != 0) {
                throw std::runtime_error(
                    "Corrupted frame: non-branch taken flag set on branch record");
            }
            uint8_t emitted = 0;
            if (!branchR.read(emitted)) {
                throw std::runtime_error("Corrupted frame: truncated branch stream");
            }
            branch_taken = core.decodeBranch(ip, emitted, entry);
        } else if ((ctrl_byte & detail::kCtrlFlagNonBranchTaken) != 0) {
            if (!branchR.read(branch_taken)) {
                throw std::runtime_error("Corrupted frame: truncated branch stream");
            }
            if (branch_taken == 0) {
                throw std::runtime_error("Corrupted frame: zero non-branch taken payload");
            }
        }

        std::array<uint64_t, kNumInstrSources> src_mem{};
        for (unsigned s = 0; s < kNumInstrSources; ++s) {
            if ((mem_mask & static_cast<uint8_t>(1u << (2 + s))) == 0) {
                continue;
            }
            uint64_t residual = 0;
            if (!loadR.read(residual)) {
                throw std::runtime_error("Corrupted frame: truncated load stream");
            }
            src_mem[s] = core.decodeMem(false, s, residual, ip, setIdx, way, entry);
            if (src_mem[s] == 0) {
                throw std::runtime_error("Corrupted frame: zero load address with mask bit set");
            }
        }

        std::array<uint64_t, kNumInstrDestinations> dest_mem{};
        for (unsigned s = 0; s < kNumInstrDestinations; ++s) {
            if ((mem_mask & static_cast<uint8_t>(1u << s)) == 0) {
                continue;
            }
            uint64_t residual = 0;
            if (!storeR.read(residual)) {
                throw std::runtime_error("Corrupted frame: truncated store stream");
            }
            dest_mem[s] = core.decodeMem(true, s, residual, ip, setIdx, way, entry);
            if (dest_mem[s] == 0) {
                throw std::runtime_error("Corrupted frame: zero store address with mask bit set");
            }
        }

        core.updateApproxRsp(entry, dest_mem.data(), src_mem.data());
        const bool taken = (is_branch != 0 && branch_taken != 0);
        const bool is_ret = core.isReturnInstruction(entry, is_branch, branch_taken, mem_mask);
        core.updateRasAfterInstruction(ip, setIdx, way, is_branch, branch_taken, mem_mask, entry);
        core.commitPrev(ip, setIdx, way, taken, is_ret);

        trace_instr_format_t rec{};
        rec.ip = ip;
        rec.is_branch = is_branch;
        rec.branch_taken = branch_taken;
        std::memcpy(rec.destination_registers, dest_regs.data(), sizeof(rec.destination_registers));
        std::memcpy(rec.source_registers, src_regs.data(), sizeof(rec.source_registers));
        std::memcpy(rec.destination_memory, dest_mem.data(), sizeof(rec.destination_memory));
        std::memcpy(rec.source_memory, src_mem.data(), sizeof(rec.source_memory));
        std::memcpy(out + i * kTraceRecordSize, &rec, kTraceRecordSize);
    }

    if (!pcMissR.atEnd() || !ipR.atEnd() || !branchR.atEnd() || !storeR.atEnd() || !loadR.atEnd()) {
        throw std::runtime_error("Corrupted frame: trailing bytes in fused streams");
    }

    output.commit(outBytes);
}

openzl::NodeID registerFusedEncoder(openzl::Compressor& compressor,
                                    std::shared_ptr<const FusedMicroarchEncoder> encoder) {
    return openzl::CustomEncoder::registerCustomEncoder(compressor, std::move(encoder));
}

void registerFusedDecoder(openzl::DCtx& dctx) {
    dctx.registerCustomDecoder(std::make_shared<FusedMicroarchDecoder>());
}

}  // namespace tracezl
