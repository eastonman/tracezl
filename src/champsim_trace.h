#ifndef CHAMPSIM_TRACE_H
#define CHAMPSIM_TRACE_H

#include <cstddef>
#include <cstdint>

constexpr size_t kNumInstrDestinations = 2;
constexpr size_t kNumInstrSources = 4;

// ChampSim trace instruction format (64 bytes per instruction)
struct trace_instr_format_t {
    uint64_t ip;                                            // instruction pointer
    uint8_t is_branch;                                      // branch flag
    uint8_t branch_taken;                                   // branch taken flag
    uint8_t destination_registers[kNumInstrDestinations];   // output registers
    uint8_t source_registers[kNumInstrSources];             // input registers
    uint64_t destination_memory[kNumInstrDestinations];     // output memory
    uint64_t source_memory[kNumInstrSources];               // input memory
};

constexpr size_t kTraceRecordSize = sizeof(trace_instr_format_t);

// Field schema: maps each field tag to its byte width and LE interpretation width (in bytes).
// The interpretation width determines how the field is split into numeric elements for compression.
// For array fields (e.g., dest_regs[2]), byte_width is the total array size.
struct FieldSchema {
    size_t byte_width;    // total bytes for this field in one instruction
    size_t element_width; // LE interpretation element size in bytes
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

// Compile-time validation: field widths must sum to the record size
namespace detail {
constexpr size_t fieldWidthSum() {
    size_t sum = 0;
    for (size_t i = 0; i < kNumFieldTags; ++i) {
        sum += kFieldSchemas[i].byte_width;
    }
    return sum;
}
}  // namespace detail

static_assert(detail::fieldWidthSum() == kTraceRecordSize,
              "Field schema byte widths must sum to trace record size");
static_assert(kNumFieldTags == 7, "Expected exactly 7 field tags in schema");

#endif  // CHAMPSIM_TRACE_H
