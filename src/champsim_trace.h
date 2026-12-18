#pragma once

#include <cstddef>
#include <cstdint>

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
              "ChampSim trace format requires a little-endian host");
#elif defined(_WIN32)
// Windows targets are little-endian.
#else
#error "Cannot determine host byte order for ChampSim trace format"
#endif

constexpr size_t kNumInstrDestinations = 2;
constexpr size_t kNumInstrSources = 4;

// ChampSim trace instruction format (64 bytes per instruction)
struct trace_instr_format_t {
    uint64_t ip;                                           // instruction pointer
    uint8_t is_branch;                                     // branch flag
    uint8_t branch_taken;                                  // branch taken flag
    uint8_t destination_registers[kNumInstrDestinations];  // output registers
    uint8_t source_registers[kNumInstrSources];            // input registers
    uint64_t destination_memory[kNumInstrDestinations];    // output memory
    uint64_t source_memory[kNumInstrSources];              // input memory
};

constexpr size_t kTraceRecordSize = sizeof(trace_instr_format_t);

static_assert(offsetof(trace_instr_format_t, ip) == 0, "Unexpected ip field offset");
static_assert(offsetof(trace_instr_format_t, is_branch) == 8, "Unexpected is_branch field offset");
static_assert(offsetof(trace_instr_format_t, branch_taken) == 9,
              "Unexpected branch_taken field offset");
static_assert(offsetof(trace_instr_format_t, destination_registers) == 10,
              "Unexpected destination_registers field offset");
static_assert(offsetof(trace_instr_format_t, source_registers) == 12,
              "Unexpected source_registers field offset");
static_assert(offsetof(trace_instr_format_t, destination_memory) == 16,
              "Unexpected destination_memory field offset");
static_assert(offsetof(trace_instr_format_t, source_memory) == 32,
              "Unexpected source_memory field offset");
static_assert(kTraceRecordSize == 64, "ChampSim trace record must be exactly 64 bytes");

// Hard upper bound on records per encoded frame (512 MiB of trace records).
constexpr uint64_t kMaxRecordsPerFrame =
    (static_cast<uint64_t>(512) * 1024u * 1024u) / static_cast<uint64_t>(kTraceRecordSize);

static_assert(kTraceRecordSize > 0, "Trace record size must be non-zero");
static_assert(kMaxRecordsPerFrame > 0, "Maximum records per frame must be non-zero");

// Field schema: maps each field tag to its byte width and LE interpretation width (in bytes).
// The interpretation width determines how the field is split into numeric elements for compression.
// For array fields (e.g., dest_regs[2]), byte_width is the total array size.
struct FieldSchema {
    size_t byte_width;     // total bytes for this field in one instruction
    size_t element_width;  // LE interpretation element size in bytes
};

constexpr size_t kNumFieldTags = 7;

constexpr FieldSchema kFieldSchemas[kNumFieldTags] = {
    {8, 8},   // ip:           8 bytes, 64-bit LE elements
    {1, 1},   // is_branch:    1 byte,  8-bit LE elements
    {1, 1},   // branch_taken: 1 byte,  8-bit LE elements
    {2, 1},   // dest_regs:    2 bytes, 8-bit LE elements
    {4, 1},   // source_regs:  4 bytes, 8-bit LE elements
    {16, 8},  // dest_mem:     16 bytes, 64-bit LE elements
    {32, 8},  // source_mem:   32 bytes, 64-bit LE elements
};

constexpr size_t kFieldOffsets[kNumFieldTags] = {0, 8, 9, 10, 12, 16, 32};

static_assert(kFieldOffsets[0] == offsetof(trace_instr_format_t, ip),
              "Field offset mismatch for ip");
static_assert(kFieldOffsets[1] == offsetof(trace_instr_format_t, is_branch),
              "Field offset mismatch for is_branch");
static_assert(kFieldOffsets[2] == offsetof(trace_instr_format_t, branch_taken),
              "Field offset mismatch for branch_taken");
static_assert(kFieldOffsets[3] == offsetof(trace_instr_format_t, destination_registers),
              "Field offset mismatch for destination_registers");
static_assert(kFieldOffsets[4] == offsetof(trace_instr_format_t, source_registers),
              "Field offset mismatch for source_registers");
static_assert(kFieldOffsets[5] == offsetof(trace_instr_format_t, destination_memory),
              "Field offset mismatch for destination_memory");
static_assert(kFieldOffsets[6] == offsetof(trace_instr_format_t, source_memory),
              "Field offset mismatch for source_memory");
static_assert(kNumFieldTags == 7, "Expected exactly 7 field tags in schema");

// Compile-time validation: field widths and offsets must match the record layout.
namespace tracezl {
namespace champsim_detail {
constexpr size_t fieldWidthSum() {
    size_t sum = 0;
    for (size_t i = 0; i < kNumFieldTags; ++i) {
        sum += kFieldSchemas[i].byte_width;
    }
    return sum;
}

constexpr bool offsetsMatchSchema() {
    size_t offset = 0;
    for (size_t i = 0; i < kNumFieldTags; ++i) {
        if (kFieldOffsets[i] != offset) {
            return false;
        }
        offset += kFieldSchemas[i].byte_width;
    }
    return offset == kTraceRecordSize;
}

constexpr bool widthsDivisible() {
    for (size_t i = 0; i < kNumFieldTags; ++i) {
        if (kFieldSchemas[i].element_width == 0 ||
            kFieldSchemas[i].byte_width % kFieldSchemas[i].element_width != 0) {
            return false;
        }
    }
    return true;
}
}  // namespace champsim_detail
}  // namespace tracezl

static_assert(tracezl::champsim_detail::fieldWidthSum() == kTraceRecordSize,
              "Field schema byte widths must sum to trace record size");
static_assert(tracezl::champsim_detail::offsetsMatchSchema(),
              "Field offsets must match cumulative schema widths");
static_assert(tracezl::champsim_detail::widthsDivisible(),
              "Field byte widths must be divisible by element widths");
