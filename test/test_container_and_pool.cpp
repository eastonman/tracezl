#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "container.h"
#include "test_helpers.h"
#include "worker_pool.h"

using tracezl::ContainerReader;
using tracezl::ContainerWriter;
using tracezl::FrameData;
using tracezl::kDefaultMaxFrameUncompBytes;
using tracezl::kFlagFrameChecksum;
using tracezl::kFlagStreamChecksum;
using tracezl::kFormatVersion;
using tracezl::kMaxFrameUncompBytesHardCap;
using tracezl::kMaxSkippableRecordsPerFrame;
using tracezl::kMinHeaderLength;
using tracezl::kRecordDataFrame;
using tracezl::kRecordEosTrailer;
using tracezl::kRecordMetadataKv;
using tracezl::kRecordSizeChampsimStd64B;
using tracezl::kSchemaChampsimStd64B;
using tracezl::WorkerPool;
using tracezl::xxh32;
using tracezl::Xxh64;

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kNpos = static_cast<std::size_t>(-1);

void append_u16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

void append_u32(Bytes& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
}

void append_u64(Bytes& out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
}

std::uint16_t read_u16(const Bytes& data, std::size_t offset) {
    return static_cast<std::uint16_t>(data[offset]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1]) << 8);
}

std::uint32_t read_u32(const Bytes& data, std::size_t offset) {
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(data[offset + i]) << (8 * i);
    }
    return value;
}

void append_bytes(Bytes& dst, const Bytes& src) { dst.insert(dst.end(), src.begin(), src.end()); }

std::string to_string_bytes(const Bytes& data) {
    if (data.empty()) {
        return std::string();
    }
    return std::string(reinterpret_cast<const char*>(data.data()), data.size());
}

std::size_t find_pattern(const Bytes& haystack, const Bytes& needle, std::size_t start = 0) {
    if (needle.empty() || needle.size() > haystack.size()) {
        return kNpos;
    }
    if (start > haystack.size() - needle.size()) {
        return kNpos;
    }
    for (std::size_t i = start; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (haystack[i + j] != needle[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            return i;
        }
    }
    return kNpos;
}

Bytes build_header(std::uint32_t flags, std::uint32_t max_frame_uncomp,
                   std::uint16_t header_len = kMinHeaderLength) {
    Bytes header;
    header.push_back('T');
    header.push_back('Z');
    header.push_back('L');
    header.push_back('1');
    append_u16(header, kFormatVersion);
    append_u16(header, header_len);
    append_u16(header, kSchemaChampsimStd64B);
    append_u16(header, kRecordSizeChampsimStd64B);
    append_u32(header, flags);
    append_u32(header, max_frame_uncomp);
    const std::uint32_t checksum = xxh32(header.data(), header.size(), 0);
    append_u32(header, checksum);
    return header;
}

Bytes make_record_envelope(std::uint8_t type, std::uint8_t record_flags, std::uint16_t reserved,
                           std::uint32_t payload_len) {
    Bytes record;
    record.push_back(type);
    record.push_back(record_flags);
    append_u16(record, reserved);
    append_u32(record, payload_len);
    return record;
}

Bytes make_data_record(std::uint8_t type, std::uint8_t record_flags, std::uint16_t reserved,
                       std::uint32_t uncomp_instrs, const Bytes& compressed) {
    std::uint8_t dummy = 0;
    const std::uint32_t checksum =
        compressed.empty() ? xxh32(&dummy, 0, 0) : xxh32(compressed.data(), compressed.size(), 0);
    const std::uint32_t payload_len = 8u + static_cast<std::uint32_t>(compressed.size());
    Bytes record = make_record_envelope(type, record_flags, reserved, payload_len);
    append_u32(record, uncomp_instrs);
    append_u32(record, checksum);
    append_bytes(record, compressed);
    return record;
}

std::uint8_t make_uncomp_byte(std::size_t index, std::uint8_t seed) {
    return static_cast<std::uint8_t>((index * 131u + seed) & 0xFFu);
}

Bytes make_uncompressed_frame(std::uint32_t instrs, std::uint8_t seed) {
    const std::size_t size = static_cast<std::size_t>(instrs) * kRecordSizeChampsimStd64B;
    Bytes data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = make_uncomp_byte(i, seed);
    }
    return data;
}

Bytes make_compressed_payload(std::size_t size, std::uint8_t salt) {
    Bytes data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<std::uint8_t>((i * 37u + salt) & 0xFFu);
    }
    return data;
}

Bytes write_container(const std::vector<Bytes>& uncompressed,
                      const std::vector<std::uint32_t>& instrs,
                      const std::vector<Bytes>& compressed) {
    std::ostringstream out(std::ios::out | std::ios::binary);
    ContainerWriter writer(out);
    writer.writeHeader();
    for (std::size_t i = 0; i < compressed.size(); ++i) {
        if (!uncompressed[i].empty()) {
            writer.updateStreamChecksum(uncompressed[i].data(), uncompressed[i].size());
        }
        writer.writeDataFrame(instrs[i], compressed[i]);
    }
    writer.writeEosTrailer();
    const std::string raw = out.str();
    return Bytes(raw.begin(), raw.end());
}

struct DecodedStream {
    std::vector<FrameData> frames;
    std::uint32_t total_frames = 0;
    std::uint64_t total_uncomp = 0;
    std::uint64_t checksum = 0;
    std::uint32_t seek_bytes = 0;
};

DecodedStream decode_container(const Bytes& stream, const std::vector<Bytes>& uncompressed) {
    DecodedStream decoded;
    std::istringstream in(to_string_bytes(stream), std::ios::in | std::ios::binary);
    ContainerReader reader(in);
    reader.readHeader();
    FrameData frame;
    std::size_t index = 0;
    for (;;) {
        const auto status = reader.readNextFrame(frame);
        if (status == ContainerReader::kEos) {
            break;
        }
        decoded.frames.push_back(frame);
        if (index < uncompressed.size() && !uncompressed[index].empty()) {
            reader.updateStreamChecksum(uncompressed[index].data(), uncompressed[index].size());
        }
        ++index;
    }
    decoded.total_frames = reader.totalFrames();
    decoded.total_uncomp = reader.totalUncompInstrs();
    decoded.checksum = reader.streamChecksum();
    decoded.seek_bytes = reader.seekIndexTotalBytes();
    reader.verifyStreamChecksum();
    reader.requireEof();
    return decoded;
}

std::uint32_t expected_frame_checksum(std::uint32_t uncomp_instrs, const Bytes& compressed,
                                      std::uint32_t frame_index) {
    Bytes buf;
    buf.reserve(4 + compressed.size());
    append_u32(buf, uncomp_instrs);
    append_bytes(buf, compressed);
    return xxh32(buf.data(), buf.size(), frame_index);
}

std::size_t find_eos_record_start(const Bytes& stream) {
    if (stream.size() < 36) {
        return kNpos;
    }
    const std::size_t start = stream.size() - 36;
    if (stream[start] == kRecordEosTrailer && stream[start + 32] == 'T' &&
        stream[start + 33] == 'Z' && stream[start + 34] == 'L' && stream[start + 35] == 'E') {
        return start;
    }
    return kNpos;
}

bool prefix_fails(const Bytes& full, std::size_t prefix_len) {
    const std::string raw = std::string(reinterpret_cast<const char*>(full.data()), prefix_len);
    std::istringstream in(raw, std::ios::in | std::ios::binary);
    ContainerReader reader(in);
    try {
        reader.readHeader();
        FrameData frame;
        for (;;) {
            const auto status = reader.readNextFrame(frame);
            if (status == ContainerReader::kEos) {
                break;
            }
        }
        reader.requireEof();
        return false;
    } catch (...) {
        return true;
    }
}

void ensure_pattern_state() {
    const Bytes check = make_compressed_payload(16, 3);
    const std::size_t pos = find_pattern(check, Bytes{check[0], check[1], check[2]});
    ASSERT_TRUE(pos == 0);
}

}  // namespace

static void test_container_roundtrip_empty() {
    const Bytes stream = write_container({}, {}, {});
    DecodedStream decoded = decode_container(stream, {});
    ASSERT_EQ(decoded.frames.size(), 0);
    ASSERT_EQ(decoded.total_frames, 0);
    ASSERT_EQ(decoded.total_uncomp, 0);
    ASSERT_EQ(decoded.seek_bytes, 0);
    Xxh64 hasher;
    ASSERT_EQ(decoded.checksum, hasher.digest());
}

static void test_container_roundtrip_single_frame() {
    const Bytes uncompressed = make_uncompressed_frame(2, 1);
    const Bytes compressed = make_compressed_payload(24, 5);
    const Bytes stream = write_container({uncompressed}, {2}, {compressed});
    DecodedStream decoded = decode_container(stream, {uncompressed});
    ASSERT_EQ(decoded.frames.size(), 1);
    ASSERT_EQ(decoded.total_frames, 1);
    ASSERT_EQ(decoded.total_uncomp, 2);
    ASSERT_EQ(decoded.frames[0].uncomp_instrs, 2);
    ASSERT_TRUE(decoded.frames[0].openzl_frame == compressed);
    ASSERT_EQ(decoded.frames[0].frame_checksum, expected_frame_checksum(2, compressed, 0));
    Xxh64 hasher;
    if (!uncompressed.empty()) {
        hasher.update(uncompressed.data(), uncompressed.size());
    }
    ASSERT_EQ(decoded.checksum, hasher.digest());
}

static void test_container_roundtrip_multi_frame() {
    const std::uint32_t instruction_counts[5] = {1, 2, 3, 1, 4};
    std::vector<Bytes> uncompressed;
    std::vector<std::uint32_t> instrs;
    std::vector<Bytes> compressed;
    for (int i = 0; i < 5; ++i) {
        uncompressed.push_back(
            make_uncompressed_frame(instruction_counts[i], static_cast<std::uint8_t>(i + 1)));
        instrs.push_back(instruction_counts[i]);
        compressed.push_back(make_compressed_payload(static_cast<std::size_t>(10 + i * 3),
                                                     static_cast<std::uint8_t>(i * 7)));
    }
    const Bytes stream = write_container(uncompressed, instrs, compressed);
    DecodedStream decoded = decode_container(stream, uncompressed);
    ASSERT_EQ(decoded.frames.size(), 5);
    ASSERT_EQ(decoded.total_frames, 5);
    std::uint64_t total_instrs = 0;
    for (int i = 0; i < 5; ++i) {
        total_instrs += instruction_counts[i];
        ASSERT_EQ(decoded.frames[static_cast<std::size_t>(i)].uncomp_instrs, instruction_counts[i]);
        ASSERT_TRUE(decoded.frames[static_cast<std::size_t>(i)].openzl_frame ==
                    compressed[static_cast<std::size_t>(i)]);
        ASSERT_EQ(
            decoded.frames[static_cast<std::size_t>(i)].frame_checksum,
            expected_frame_checksum(instruction_counts[i], compressed[static_cast<std::size_t>(i)],
                                    static_cast<std::uint32_t>(i)));
    }
    ASSERT_EQ(decoded.total_uncomp, total_instrs);
    Xxh64 hasher;
    for (const Bytes& frame : uncompressed) {
        if (!frame.empty()) {
            hasher.update(frame.data(), frame.size());
        }
    }
    ASSERT_EQ(decoded.checksum, hasher.digest());
    ASSERT_EQ(decoded.seek_bytes, 0);

    bool mismatch_rejected = false;
    try {
        std::istringstream in(to_string_bytes(stream), std::ios::in | std::ios::binary);
        ContainerReader reader(in);
        reader.readHeader();
        FrameData frame;
        std::size_t index = 0;
        for (;;) {
            const auto status = reader.readNextFrame(frame);
            if (status == ContainerReader::kEos) {
                break;
            }
            Bytes tampered = uncompressed[index];
            if (!tampered.empty()) {
                tampered[0] ^= 0x01u;
                reader.updateStreamChecksum(tampered.data(), tampered.size());
            }
            ++index;
        }
        reader.verifyStreamChecksum();
    } catch (...) {
        mismatch_rejected = true;
    }
    ASSERT_TRUE(mismatch_rejected);
}

static void test_container_exhaustive_truncation() {
    const Bytes uncompressed_a = make_uncompressed_frame(1, 2);
    const Bytes uncompressed_b = make_uncompressed_frame(2, 3);
    const Bytes uncompressed_c = make_uncompressed_frame(1, 4);
    const Bytes compressed_a = make_compressed_payload(17, 1);
    const Bytes compressed_b = make_compressed_payload(20, 2);
    const Bytes compressed_c = make_compressed_payload(13, 3);
    const Bytes stream = write_container({uncompressed_a, uncompressed_b, uncompressed_c},
                                         {1, 2, 1}, {compressed_a, compressed_b, compressed_c});
    ASSERT_TRUE(stream.size() > kMinHeaderLength);

    for (std::size_t prefix = 0; prefix < stream.size(); ++prefix) {
        if (!prefix_fails(stream, prefix)) {
            std::ostringstream message;
            message << "prefix length " << prefix << " of " << stream.size() << " was accepted";
            throw std::runtime_error(message.str());
        }
    }
}

static void test_container_single_bit_flip() {
    const Bytes uncompressed = make_uncompressed_frame(2, 9);
    const Bytes compressed = make_compressed_payload(32, 0x11);
    const Bytes stream = write_container({uncompressed}, {2}, {compressed});

    struct HeaderFlip {
        std::size_t offset;
        std::uint8_t bit;
    };
    const std::vector<HeaderFlip> header_flips = {
        {0, 0}, {4, 1}, {12, 5}, {16, 0}, {20, 0},
    };
    for (const HeaderFlip& flip : header_flips) {
        Bytes mutated = stream;
        mutated[flip.offset] ^= static_cast<std::uint8_t>(1u << flip.bit);
        std::istringstream in(to_string_bytes(mutated), std::ios::in | std::ios::binary);
        ContainerReader reader(in);
        ASSERT_THROWS(reader.readHeader());
    }

    const std::size_t payload_position = find_pattern(stream, compressed);
    ASSERT_TRUE(payload_position != kNpos);
    {
        Bytes mutated = stream;
        mutated[payload_position + 5] ^= 0x01u;
        std::istringstream in(to_string_bytes(mutated), std::ios::in | std::ios::binary);
        ContainerReader reader(in);
        reader.readHeader();
        FrameData frame;
        ASSERT_THROWS(reader.readNextFrame(frame));
    }

    Xxh64 hasher;
    if (!uncompressed.empty()) {
        hasher.update(uncompressed.data(), uncompressed.size());
    }
    Bytes checksum_bytes;
    append_u64(checksum_bytes, hasher.digest());
    const std::size_t search_start = stream.size() > 64 ? stream.size() - 64 : 0;
    std::size_t checksum_position = find_pattern(stream, checksum_bytes, search_start);
    if (checksum_position == kNpos) {
        checksum_position = find_pattern(stream, checksum_bytes, 0);
    }
    ASSERT_TRUE(checksum_position != kNpos);
    {
        Bytes mutated = stream;
        mutated[checksum_position] ^= 0x01u;
        std::istringstream in(to_string_bytes(mutated), std::ios::in | std::ios::binary);
        ContainerReader reader(in);
        reader.readHeader();
        FrameData frame;
        ASSERT_TRUE(reader.readNextFrame(frame) == ContainerReader::kFrame);
        reader.updateStreamChecksum(uncompressed.data(), uncompressed.size());
        ASSERT_THROWS(reader.readNextFrame(frame));
    }
}

static void test_container_invalid_headers() {
    struct HeaderCase {
        std::uint32_t flags;
        std::uint32_t max_frame;
        std::uint16_t header_len;
    };
    const std::uint32_t valid_flags = kFlagFrameChecksum | kFlagStreamChecksum;
    const std::vector<HeaderCase> cases = {
        {valid_flags, 0u, kMinHeaderLength},
        {valid_flags, kMaxFrameUncompBytesHardCap + kRecordSizeChampsimStd64B, kMinHeaderLength},
        {valid_flags, 100u, kMinHeaderLength},
        {valid_flags | (1u << 5), kDefaultMaxFrameUncompBytes, kMinHeaderLength},
        {valid_flags, kDefaultMaxFrameUncompBytes,
         static_cast<std::uint16_t>(kMinHeaderLength - 4)},
    };
    for (const HeaderCase& item : cases) {
        const Bytes header = build_header(item.flags, item.max_frame, item.header_len);
        std::istringstream in(to_string_bytes(header), std::ios::in | std::ios::binary);
        ContainerReader reader(in);
        ASSERT_THROWS(reader.readHeader());
    }
}

static void test_container_invalid_records() {
    const Bytes uncompressed = make_uncompressed_frame(1, 3);
    const Bytes compressed = {0x5A, 0x5B, 0x5C, 0x5D};
    const Bytes base = write_container({uncompressed}, {1}, {compressed});
    const std::size_t base_eos_start = find_eos_record_start(base);
    ASSERT_TRUE(base_eos_start != kNpos);

    const Bytes empty_stream = write_container({}, {}, {});
    const std::size_t empty_eos_start = find_eos_record_start(empty_stream);
    ASSERT_TRUE(empty_eos_start != kNpos);
    const Bytes valid_header(empty_stream.begin(), empty_stream.begin() + empty_eos_start);
    const Bytes base_eos(base.begin() + base_eos_start, base.end());

    const auto expect_rejected = [&](const Bytes& malformed_tail) {
        Bytes stream = valid_header;
        append_bytes(stream, malformed_tail);
        append_bytes(stream, base_eos);
        std::istringstream in(to_string_bytes(stream), std::ios::in | std::ios::binary);
        ContainerReader reader(in);
        reader.readHeader();
        FrameData frame;
        bool rejected = false;
        try {
            const auto status = reader.readNextFrame(frame);
            if (status == ContainerReader::kFrame) {
                if (!uncompressed.empty()) {
                    reader.updateStreamChecksum(uncompressed.data(), uncompressed.size());
                }
                const auto next_status = reader.readNextFrame(frame);
                (void)next_status;
            }
        } catch (...) {
            rejected = true;
        }
        ASSERT_TRUE(rejected);
    };

    expect_rejected(make_data_record(kRecordDataFrame, 1, 0, 1, compressed));
    expect_rejected(make_data_record(kRecordDataFrame, 0, 1, 1, compressed));

    const Bytes oversized_record = make_record_envelope(
        kRecordDataFrame, 0, 0, kMaxFrameUncompBytesHardCap + kRecordSizeChampsimStd64B);
    Bytes oversized_stream = valid_header;
    append_bytes(oversized_stream, oversized_record);
    std::istringstream oversized_in(to_string_bytes(oversized_stream),
                                    std::ios::in | std::ios::binary);
    ContainerReader oversized_reader(oversized_in);
    oversized_reader.readHeader();
    FrameData oversized_frame;
    ASSERT_THROWS(oversized_reader.readNextFrame(oversized_frame));
}

static void test_container_skippable_records() {
    const Bytes uncompressed = make_uncompressed_frame(1, 12);
    const Bytes compressed = make_compressed_payload(16, 9);
    const Bytes stream = write_container({uncompressed}, {1}, {compressed});
    const std::size_t eos_start = find_eos_record_start(stream);
    ASSERT_TRUE(eos_start != kNpos);

    Bytes skippable = make_record_envelope(kRecordMetadataKv, 0, 0, 6);
    const std::uint8_t payload[6] = {1, 2, 3, 4, 5, 6};
    skippable.insert(skippable.end(), payload, payload + 6);

    Bytes modified;
    modified.reserve(stream.size() + skippable.size());
    modified.insert(modified.end(), stream.begin(), stream.begin() + eos_start);
    append_bytes(modified, skippable);
    modified.insert(modified.end(), stream.begin() + eos_start, stream.end());

    DecodedStream decoded = decode_container(modified, {uncompressed});
    ASSERT_EQ(decoded.frames.size(), 1);
    ASSERT_EQ(decoded.total_frames, 1);
    ASSERT_EQ(decoded.total_uncomp, 1);
    ASSERT_TRUE(decoded.frames[0].openzl_frame == compressed);

    const Bytes empty_stream = write_container({}, {}, {});
    const std::size_t empty_eos_start = find_eos_record_start(empty_stream);
    ASSERT_TRUE(empty_eos_start != kNpos);
    const Bytes header(empty_stream.begin(), empty_stream.begin() + empty_eos_start);
    const Bytes eos(empty_stream.begin() + empty_eos_start, empty_stream.end());

    const auto build_skippables = [](int count) {
        Bytes records;
        for (int i = 0; i < count; ++i) {
            Bytes record = make_record_envelope(kRecordMetadataKv, 0, 0, 4);
            append_u32(record, static_cast<std::uint32_t>(i));
            append_bytes(records, record);
        }
        return records;
    };

    const int allowed_count = static_cast<int>(kMaxSkippableRecordsPerFrame);
    {
        Bytes boundary_stream = header;
        append_bytes(boundary_stream, build_skippables(allowed_count));
        append_bytes(boundary_stream, eos);
        std::istringstream in(to_string_bytes(boundary_stream), std::ios::in | std::ios::binary);
        ContainerReader reader(in);
        reader.readHeader();
        FrameData frame;
        ASSERT_TRUE(reader.readNextFrame(frame) == ContainerReader::kEos);
        ASSERT_EQ(reader.totalFrames(), 0);
        reader.requireEof();
    }

    {
        Bytes over_limit_stream = header;
        append_bytes(over_limit_stream, build_skippables(allowed_count + 1));
        append_bytes(over_limit_stream, eos);
        bool rejected = false;
        try {
            std::istringstream in(to_string_bytes(over_limit_stream),
                                  std::ios::in | std::ios::binary);
            ContainerReader reader(in);
            reader.readHeader();
            FrameData frame;
            const auto status = reader.readNextFrame(frame);
            (void)status;
        } catch (...) {
            rejected = true;
        }
        ASSERT_TRUE(rejected);
    }
}

static void test_container_trailing_garbage() {
    const Bytes uncompressed = make_uncompressed_frame(2, 3);
    const Bytes compressed = make_compressed_payload(18, 4);
    Bytes stream = write_container({uncompressed}, {2}, {compressed});
    stream.push_back(0x00u);
    stream.push_back(0xABu);

    std::istringstream in(to_string_bytes(stream), std::ios::in | std::ios::binary);
    ContainerReader reader(in);
    reader.readHeader();
    FrameData frame;
    ASSERT_TRUE(reader.readNextFrame(frame) == ContainerReader::kFrame);
    reader.updateStreamChecksum(uncompressed.data(), uncompressed.size());
    ASSERT_TRUE(reader.readNextFrame(frame) == ContainerReader::kEos);
    ASSERT_THROWS(reader.requireEof());
}

struct ReuseState {
    int index = 0;
    std::uint64_t count = 0;
};

static void test_worker_pool_state_reuse() {
    constexpr int kWorkers = 4;
    constexpr int kTasks = 400;
    std::atomic<int> next_index{0};
    std::atomic<int> executed{0};
    const auto factory = [&next_index]() -> ReuseState {
        return ReuseState{next_index.fetch_add(1), 0};
    };

    WorkerPool<ReuseState> pool(kWorkers, factory, 0);
    std::vector<std::future<std::pair<int, std::uint64_t>>> futures;
    futures.reserve(kTasks);
    for (int i = 0; i < kTasks; ++i) {
        futures.push_back(
            pool.submit([&executed](ReuseState& state) -> std::pair<int, std::uint64_t> {
                state.count += 1;
                executed.fetch_add(1, std::memory_order_relaxed);
                return std::make_pair(state.index, state.count);
            }));
    }

    std::map<int, std::vector<std::uint64_t>> per_state;
    for (auto& future : futures) {
        const auto result = future.get();
        per_state[result.first].push_back(result.second);
    }

    ASSERT_EQ(executed.load(), kTasks);
    std::size_t total_executed = 0;
    bool saw_reuse = false;
    for (auto& entry : per_state) {
        std::vector<std::uint64_t>& counts = entry.second;
        total_executed += counts.size();
        std::sort(counts.begin(), counts.end());
        for (std::size_t i = 0; i < counts.size(); ++i) {
            ASSERT_EQ(counts[i], i + 1);
        }
        if (counts.size() >= 2) {
            saw_reuse = true;
        }
    }
    ASSERT_EQ(total_executed, static_cast<std::size_t>(kTasks));
    ASSERT_TRUE(saw_reuse);
    ASSERT_EQ(next_index.load(), kWorkers);
}

static void test_worker_pool_factory_exception() {
    std::atomic<int> calls{0};
    const auto bad_factory = [&calls]() -> ReuseState {
        const int current = calls.fetch_add(1);
        if (current == 2) {
            throw std::runtime_error("state factory failure");
        }
        return ReuseState{current, 0};
    };

    bool threw = false;
    try {
        WorkerPool<ReuseState> pool(4, bad_factory, 0);
        (void)pool;
    } catch (const std::runtime_error&) {
        threw = true;
    }
    ASSERT_TRUE(threw);
}

static void test_worker_pool_task_exception() {
    WorkerPool<std::monostate> pool(2);

    auto runtime_future = pool.submit([]() -> int { throw std::runtime_error("task failure"); });
    bool caught_runtime = false;
    try {
        (void)runtime_future.get();
    } catch (const std::runtime_error&) {
        caught_runtime = true;
    } catch (...) {
    }
    ASSERT_TRUE(caught_runtime);

    auto int_future = pool.submit([]() -> int { throw 42; });
    bool caught_int = false;
    int caught_value = 0;
    try {
        (void)int_future.get();
    } catch (int value) {
        caught_int = true;
        caught_value = value;
    } catch (...) {
    }
    ASSERT_TRUE(caught_int);
    ASSERT_EQ(caught_value, 42);
}

static void test_worker_pool_bounded_queue() {
    WorkerPool<std::monostate> pool(2, 2);
    constexpr int kTasks = 20;
    std::vector<std::future<int>> futures;
    futures.reserve(kTasks);
    for (int i = 0; i < kTasks; ++i) {
        futures.push_back(pool.submit([i]() -> int {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            return i * i;
        }));
    }
    for (int i = 0; i < kTasks; ++i) {
        ASSERT_EQ(futures[static_cast<std::size_t>(i)].get(), i * i);
    }
}

static void test_worker_pool_destructor_cancels_pending() {
    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    std::future<int> running;
    std::vector<std::future<int>> cancelled;
    std::thread releaser;

    {
        WorkerPool<std::monostate> pool(1);
        running = pool.submit([&started, &release]() -> int {
            started.store(true);
            while (!release.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return 7;
        });

        for (int i = 0; i < 5000 && !started.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        if (!started.load()) {
            release.store(true);
        }
        ASSERT_TRUE(started.load());

        for (int i = 0; i < 20; ++i) {
            cancelled.push_back(pool.submit([i]() -> int {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                return i;
            }));
        }

        releaser = std::thread([&release]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            release.store(true);
        });
    }

    releaser.join();
    ASSERT_EQ(running.get(), 7);
    for (auto& future : cancelled) {
        bool threw = false;
        try {
            (void)future.get();
        } catch (...) {
            threw = true;
        }
        ASSERT_TRUE(threw);
    }
}

int main() {
    ensure_pattern_state();

    TEST(container_roundtrip_empty);
    TEST(container_roundtrip_single_frame);
    TEST(container_roundtrip_multi_frame);
    TEST(container_exhaustive_truncation);
    TEST(container_single_bit_flip);
    TEST(container_invalid_headers);
    TEST(container_invalid_records);
    TEST(container_skippable_records);
    TEST(container_trailing_garbage);

    TEST(worker_pool_state_reuse);
    TEST(worker_pool_factory_exception);
    TEST(worker_pool_task_exception);
    TEST(worker_pool_bounded_queue);
    TEST(worker_pool_destructor_cancels_pending);

    return testResult();
}
