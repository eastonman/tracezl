#include "container.h"

#include <algorithm>
#include <array>
#include <istream>
#include <limits>
#include <new>
#include <ostream>
#include <stdexcept>
#include <utility>

namespace tracezl {
namespace {

constexpr std::uint32_t kPrime32_1 = 0x9E3779B1u;
constexpr std::uint32_t kPrime32_2 = 0x85EBCA77u;
constexpr std::uint32_t kPrime32_3 = 0xC2B2AE3Du;
constexpr std::uint32_t kPrime32_4 = 0x27D4EB2Fu;
constexpr std::uint32_t kPrime32_5 = 0x165667B1u;

constexpr std::uint64_t kPrime64_1 = 0x9E3779B185EBCA87ull;
constexpr std::uint64_t kPrime64_2 = 0xC2B2AE3D27D4EB4Full;
constexpr std::uint64_t kPrime64_3 = 0x165667B19E3779F9ull;
constexpr std::uint64_t kPrime64_4 = 0x85EBCA77C2B2AE63ull;
constexpr std::uint64_t kPrime64_5 = 0x27D4EB2F165667C5ull;

constexpr std::size_t kIoChunkSize = 1u << 20;
constexpr std::uint32_t kKnownStreamFlags = kFlagFrameChecksum | kFlagStreamChecksum;
constexpr std::uint32_t kPayloadOverheadDivisor = 16;
constexpr std::uint64_t kPayloadOverheadFixedBytes = 64ull * 1024ull;

inline std::uint64_t payloadCapFor(std::uint32_t max_frame_uncomp_bytes) noexcept {
    return static_cast<std::uint64_t>(max_frame_uncomp_bytes) +
           static_cast<std::uint64_t>(max_frame_uncomp_bytes / kPayloadOverheadDivisor) +
           kPayloadOverheadFixedBytes;
}

inline std::uint16_t readLE16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                      (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint32_t readLE32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t readLE64(const std::uint8_t* p) noexcept {
    return static_cast<std::uint64_t>(p[0]) | (static_cast<std::uint64_t>(p[1]) << 8) |
           (static_cast<std::uint64_t>(p[2]) << 16) | (static_cast<std::uint64_t>(p[3]) << 24) |
           (static_cast<std::uint64_t>(p[4]) << 32) | (static_cast<std::uint64_t>(p[5]) << 40) |
           (static_cast<std::uint64_t>(p[6]) << 48) | (static_cast<std::uint64_t>(p[7]) << 56);
}

inline void writeLE16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

inline void writeLE32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

inline void writeLE64(std::uint8_t* p, std::uint64_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFFull);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFull);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFFull);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFFull);
    p[4] = static_cast<std::uint8_t>((v >> 32) & 0xFFull);
    p[5] = static_cast<std::uint8_t>((v >> 40) & 0xFFull);
    p[6] = static_cast<std::uint8_t>((v >> 48) & 0xFFull);
    p[7] = static_cast<std::uint8_t>((v >> 56) & 0xFFull);
}

inline std::uint32_t rotl32(std::uint32_t v, unsigned r) noexcept {
    return (v << r) | (v >> (32u - r));
}

inline std::uint64_t rotl64(std::uint64_t v, unsigned r) noexcept {
    return (v << r) | (v >> (64u - r));
}

inline std::uint32_t xxh32Round(std::uint32_t acc, std::uint32_t input) noexcept {
    acc += input * kPrime32_2;
    acc = rotl32(acc, 13);
    acc *= kPrime32_1;
    return acc;
}

inline std::uint64_t xxh64Round(std::uint64_t acc, std::uint64_t input) noexcept {
    acc += input * kPrime64_2;
    acc = rotl64(acc, 31);
    acc *= kPrime64_1;
    return acc;
}

inline std::uint64_t xxh64MergeRound(std::uint64_t acc, std::uint64_t val) noexcept {
    val = xxh64Round(0, val);
    acc ^= val;
    acc = acc * kPrime64_1 + kPrime64_4;
    return acc;
}

class Xxh32State {
public:
    explicit Xxh32State(std::uint32_t seed) noexcept
        : v1_(seed + kPrime32_1 + kPrime32_2),
          v2_(seed + kPrime32_2),
          v3_(seed),
          v4_(seed - kPrime32_1),
          seed_(seed),
          total_len_(0),
          buffered_(0) {}

    void update(const std::uint8_t* data, std::size_t len) {
        if (len == 0) {
            return;
        }
        if (data == nullptr) {
            throw std::runtime_error("xxh32 input is null");
        }

        total_len_ += len;
        const std::uint8_t* p = data;
        const std::uint8_t* const end = p + len;

        if (len < static_cast<std::size_t>(16u - buffered_)) {
            std::copy_n(p, len, buffer_ + buffered_);
            buffered_ += len;
            return;
        }

        if (buffered_ != 0) {
            const std::size_t need = 16u - buffered_;
            std::copy_n(p, need, buffer_ + buffered_);
            processStripe(buffer_);
            p += need;
            buffered_ = 0;
        }

        while (static_cast<std::size_t>(end - p) >= 16u) {
            processStripe(p);
            p += 16u;
        }

        const std::size_t left = static_cast<std::size_t>(end - p);
        if (left != 0) {
            std::copy_n(p, left, buffer_);
            buffered_ = left;
        }
    }

    std::uint32_t digest() const noexcept {
        std::uint32_t h32;
        if (total_len_ >= 16u) {
            h32 = rotl32(v1_, 1) + rotl32(v2_, 7) + rotl32(v3_, 12) + rotl32(v4_, 18);
        } else {
            h32 = seed_ + kPrime32_5;
        }

        h32 += static_cast<std::uint32_t>(total_len_);

        const std::uint8_t* p = buffer_;
        const std::uint8_t* const end = p + buffered_;

        while (static_cast<std::size_t>(end - p) >= 4u) {
            h32 += readLE32(p) * kPrime32_3;
            h32 = rotl32(h32, 17) * kPrime32_4;
            p += 4u;
        }

        while (p < end) {
            h32 += static_cast<std::uint32_t>(*p) * kPrime32_5;
            h32 = rotl32(h32, 11) * kPrime32_1;
            ++p;
        }

        h32 ^= h32 >> 15;
        h32 *= kPrime32_2;
        h32 ^= h32 >> 13;
        h32 *= kPrime32_3;
        h32 ^= h32 >> 16;
        return h32;
    }

private:
    void processStripe(const std::uint8_t* p) noexcept {
        v1_ = xxh32Round(v1_, readLE32(p));
        v2_ = xxh32Round(v2_, readLE32(p + 4));
        v3_ = xxh32Round(v3_, readLE32(p + 8));
        v4_ = xxh32Round(v4_, readLE32(p + 12));
    }

    std::uint32_t v1_;
    std::uint32_t v2_;
    std::uint32_t v3_;
    std::uint32_t v4_;
    std::uint32_t seed_;
    std::uint64_t total_len_;
    std::uint8_t buffer_[16] = {};
    std::size_t buffered_;
};

void writeAll(std::ostream& out, const std::uint8_t* data, std::size_t len) {
    if (len == 0) {
        return;
    }
    if (data == nullptr) {
        throw std::runtime_error("container write buffer is null");
    }

    std::size_t offset = 0;
    while (offset < len) {
        const std::size_t chunk = std::min(len - offset, kIoChunkSize);
        out.write(reinterpret_cast<const char*>(data + offset),
                  static_cast<std::streamsize>(chunk));
        if (!out) {
            throw std::runtime_error("container stream write failed");
        }
        offset += chunk;
    }
}

void readExact(std::istream& in, std::uint8_t* dst, std::size_t len) {
    if (len == 0) {
        return;
    }
    if (dst == nullptr) {
        throw std::runtime_error("container read buffer is null");
    }

    std::size_t offset = 0;
    while (offset < len) {
        const std::size_t chunk = std::min(len - offset, kIoChunkSize);
        in.read(reinterpret_cast<char*>(dst + offset), static_cast<std::streamsize>(chunk));
        const std::streamsize got = in.gcount();
        if (got != static_cast<std::streamsize>(chunk)) {
            throw std::runtime_error("truncated container stream");
        }
        if (in.bad()) {
            throw std::runtime_error("container stream read failed");
        }
        offset += chunk;
    }
}

void skipExact(std::istream& in, std::uint64_t len) {
    std::array<std::uint8_t, 4096> buffer;
    while (len > 0) {
        const std::size_t chunk = static_cast<std::size_t>(
            std::min<std::uint64_t>(len, static_cast<std::uint64_t>(buffer.size())));
        readExact(in, buffer.data(), chunk);
        len -= chunk;
    }
}

void validateHeaderNumbers(std::uint16_t version, std::uint16_t header_len, std::uint16_t schema_id,
                           std::uint16_t record_size, std::uint32_t flags,
                           std::uint32_t max_frame_uncomp_bytes) {
    if (version != kFormatVersion) {
        throw std::runtime_error("unsupported TZL1 stream version");
    }
    if (header_len != kMinHeaderLength) {
        throw std::runtime_error("invalid TZL1 header length");
    }
    if (schema_id == 0) {
        throw std::runtime_error("invalid TZL1 schema identifier");
    }
    if (record_size == 0 || record_size > kMaxRecordSize) {
        throw std::runtime_error("invalid TZL1 record size");
    }
    if (schema_id == kSchemaChampsimStd64B && record_size != kRecordSizeChampsimStd64B) {
        throw std::runtime_error("TZL1 record size does not match schema");
    }
    if ((flags & ~kKnownStreamFlags) != 0) {
        throw std::runtime_error("incompatible TZL1 stream flags");
    }
    if (max_frame_uncomp_bytes == 0) {
        throw std::runtime_error("invalid TZL1 max frame uncompressed size");
    }
    if (max_frame_uncomp_bytes % record_size != 0) {
        throw std::runtime_error("TZL1 max frame size is not a multiple of record size");
    }
    if (max_frame_uncomp_bytes > kMaxFrameUncompBytesHardCap) {
        throw std::runtime_error("TZL1 max frame size exceeds the configured hard cap");
    }
}

}  // namespace

std::uint32_t xxh32(const void* data, std::size_t len, std::uint32_t seed) {
    Xxh32State state(seed);
    if (len != 0) {
        if (data == nullptr) {
            throw std::runtime_error("xxh32 input is null");
        }
        state.update(static_cast<const std::uint8_t*>(data), len);
    }
    return state.digest();
}

std::uint64_t xxh64(const void* data, std::size_t len, std::uint64_t seed) {
    Xxh64 state(seed);
    state.update(data, len);
    return state.digest();
}

Xxh64::Xxh64(std::uint64_t seed) noexcept
    : v1_(seed + kPrime64_1 + kPrime64_2),
      v2_(seed + kPrime64_2),
      v3_(seed),
      v4_(seed - kPrime64_1),
      seed_(seed),
      total_len_(0),
      buffered_(0) {}

void Xxh64::update(const void* data, std::size_t len) {
    if (len == 0) {
        return;
    }
    if (data == nullptr) {
        throw std::runtime_error("xxh64 input is null");
    }

    total_len_ += len;
    const std::uint8_t* p = static_cast<const std::uint8_t*>(data);
    const std::uint8_t* const end = p + len;

    if (len < static_cast<std::size_t>(32u - buffered_)) {
        std::copy_n(p, len, buffer_ + buffered_);
        buffered_ += len;
        return;
    }

    if (buffered_ != 0) {
        const std::size_t need = 32u - buffered_;
        std::copy_n(p, need, buffer_ + buffered_);
        v1_ = xxh64Round(v1_, readLE64(buffer_));
        v2_ = xxh64Round(v2_, readLE64(buffer_ + 8));
        v3_ = xxh64Round(v3_, readLE64(buffer_ + 16));
        v4_ = xxh64Round(v4_, readLE64(buffer_ + 24));
        p += need;
        buffered_ = 0;
    }

    while (static_cast<std::size_t>(end - p) >= 32u) {
        v1_ = xxh64Round(v1_, readLE64(p));
        v2_ = xxh64Round(v2_, readLE64(p + 8));
        v3_ = xxh64Round(v3_, readLE64(p + 16));
        v4_ = xxh64Round(v4_, readLE64(p + 24));
        p += 32u;
    }

    const std::size_t left = static_cast<std::size_t>(end - p);
    if (left != 0) {
        std::copy_n(p, left, buffer_);
        buffered_ = left;
    }
}

std::uint64_t Xxh64::digest() const noexcept {
    std::uint64_t h64;
    if (total_len_ >= 32u) {
        h64 = rotl64(v1_, 1) + rotl64(v2_, 7) + rotl64(v3_, 12) + rotl64(v4_, 18);
        h64 = xxh64MergeRound(h64, v1_);
        h64 = xxh64MergeRound(h64, v2_);
        h64 = xxh64MergeRound(h64, v3_);
        h64 = xxh64MergeRound(h64, v4_);
    } else {
        h64 = seed_ + kPrime64_5;
    }

    h64 += total_len_;

    const std::uint8_t* p = buffer_;
    const std::uint8_t* const end = p + buffered_;

    while (static_cast<std::size_t>(end - p) >= 8u) {
        const std::uint64_t k1 = xxh64Round(0, readLE64(p));
        h64 ^= k1;
        h64 = rotl64(h64, 27) * kPrime64_1 + kPrime64_4;
        p += 8u;
    }

    if (static_cast<std::size_t>(end - p) >= 4u) {
        h64 ^= static_cast<std::uint64_t>(readLE32(p)) * kPrime64_1;
        h64 = rotl64(h64, 23) * kPrime64_2 + kPrime64_3;
        p += 4u;
    }

    while (p < end) {
        h64 ^= static_cast<std::uint64_t>(*p) * kPrime64_5;
        h64 = rotl64(h64, 11) * kPrime64_1;
        ++p;
    }

    h64 ^= h64 >> 33;
    h64 *= kPrime64_2;
    h64 ^= h64 >> 29;
    h64 *= kPrime64_3;
    h64 ^= h64 >> 32;
    return h64;
}

ContainerWriter::ContainerWriter(std::ostream& out, const WriterConfig& config)
    : out_(out), config_(config) {}

void ContainerWriter::writeHeader() {
    if (header_written_) {
        throw std::runtime_error("TZL1 header has already been written");
    }
    if (eos_written_) {
        throw std::runtime_error("TZL1 stream has already been finalized");
    }

    validateHeaderNumbers(kFormatVersion, kMinHeaderLength, config_.schema_id, config_.record_size,
                          config_.flags, config_.max_frame_uncomp_bytes);

    std::array<std::uint8_t, kMinHeaderLength> header{};
    header[0] = static_cast<std::uint8_t>('T');
    header[1] = static_cast<std::uint8_t>('Z');
    header[2] = static_cast<std::uint8_t>('L');
    header[3] = static_cast<std::uint8_t>('1');

    writeLE16(header.data() + 4, kFormatVersion);
    writeLE16(header.data() + 6, kMinHeaderLength);
    writeLE16(header.data() + 8, config_.schema_id);
    writeLE16(header.data() + 10, config_.record_size);
    writeLE32(header.data() + 12, config_.flags);
    writeLE32(header.data() + 16, config_.max_frame_uncomp_bytes);

    const std::uint32_t header_checksum = xxh32(header.data(), 20, 0);
    writeLE32(header.data() + 20, header_checksum);

    writeAll(out_, header.data(), header.size());
    header_written_ = true;
}

void ContainerWriter::updateStreamChecksum(const void* data, std::size_t size) {
    if (!header_written_) {
        throw std::runtime_error("TZL1 header must be written before stream checksum updates");
    }
    if (eos_written_) {
        throw std::runtime_error("TZL1 stream has already been finalized");
    }
    if (size != 0 && data == nullptr) {
        throw std::runtime_error("stream checksum input is null");
    }
    if (size != 0) {
        stream_hasher_.update(data, size);
    }
}

void ContainerWriter::writeDataFrame(std::uint32_t uncomp_instrs,
                                     const std::uint8_t* compressed_bytes,
                                     std::size_t compressed_size) {
    if (!header_written_) {
        throw std::runtime_error("TZL1 header must be written before data frames");
    }
    if (eos_written_) {
        throw std::runtime_error("TZL1 stream has already been finalized");
    }
    if (compressed_size != 0 && compressed_bytes == nullptr) {
        throw std::runtime_error("compressed frame buffer is null");
    }
    if (frames_written_ == std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("TZL1 frame count overflow");
    }
    if (total_uncomp_instrs_written_ >
        std::numeric_limits<std::uint64_t>::max() - static_cast<std::uint64_t>(uncomp_instrs)) {
        throw std::runtime_error("TZL1 uncompressed instruction count overflow");
    }

    const std::uint64_t compressed_size_u64 = static_cast<std::uint64_t>(compressed_size);
    if (compressed_size_u64 > std::numeric_limits<std::uint64_t>::max() - 8ull) {
        throw std::runtime_error("data frame payload length overflow");
    }

    const std::uint64_t payload_len = 8ull + compressed_size_u64;
    const std::uint64_t max_payload_len = payloadCapFor(config_.max_frame_uncomp_bytes);

    if (payload_len > max_payload_len) {
        throw std::runtime_error("data frame payload exceeds configured cap");
    }
    if (payload_len > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("data frame payload length exceeds uint32 range");
    }

    const std::uint64_t uncomp_bytes =
        static_cast<std::uint64_t>(uncomp_instrs) * static_cast<std::uint64_t>(config_.record_size);
    if (uncomp_bytes > config_.max_frame_uncomp_bytes) {
        throw std::runtime_error("data frame uncompressed size exceeds max_frame_uncomp_bytes");
    }

    std::uint32_t frame_checksum = 0;
    if ((config_.flags & kFlagFrameChecksum) != 0) {
        std::array<std::uint8_t, 4> uncomp_le{};
        writeLE32(uncomp_le.data(), uncomp_instrs);

        Xxh32State hasher(frames_written_);
        hasher.update(uncomp_le.data(), uncomp_le.size());
        if (compressed_size != 0) {
            hasher.update(compressed_bytes, compressed_size);
        }
        frame_checksum = hasher.digest();
    }

    std::array<std::uint8_t, 16> frame_header{};
    frame_header[0] = kRecordDataFrame;
    frame_header[1] = 0;
    writeLE16(frame_header.data() + 2, 0);
    writeLE32(frame_header.data() + 4, static_cast<std::uint32_t>(payload_len));
    writeLE32(frame_header.data() + 8, uncomp_instrs);
    writeLE32(frame_header.data() + 12, frame_checksum);

    writeAll(out_, frame_header.data(), frame_header.size());
    if (compressed_size != 0) {
        writeAll(out_, compressed_bytes, compressed_size);
    }

    ++frames_written_;
    total_uncomp_instrs_written_ += static_cast<std::uint64_t>(uncomp_instrs);
}

void ContainerWriter::writeDataFrame(std::uint32_t uncomp_instrs,
                                     const std::vector<std::uint8_t>& compressed_bytes) {
    writeDataFrame(uncomp_instrs, compressed_bytes.data(), compressed_bytes.size());
}

void ContainerWriter::writeEosTrailer() {
    if (!header_written_) {
        throw std::runtime_error("TZL1 header must be written before EOS trailer");
    }
    if (eos_written_) {
        throw std::runtime_error("TZL1 stream has already been finalized");
    }

    const std::uint64_t stream_checksum =
        ((config_.flags & kFlagStreamChecksum) != 0) ? stream_hasher_.digest() : 0ull;

    std::array<std::uint8_t, 36> trailer{};
    trailer[0] = kRecordEosTrailer;
    trailer[1] = 0;
    writeLE16(trailer.data() + 2, 0);
    writeLE32(trailer.data() + 4, frames_written_);
    writeLE64(trailer.data() + 8, total_uncomp_instrs_written_);
    writeLE64(trailer.data() + 16, stream_checksum);
    writeLE32(trailer.data() + 24, 0);

    const std::uint32_t trailer_checksum = xxh32(trailer.data(), 28, 0);
    writeLE32(trailer.data() + 28, trailer_checksum);

    trailer[32] = static_cast<std::uint8_t>('T');
    trailer[33] = static_cast<std::uint8_t>('Z');
    trailer[34] = static_cast<std::uint8_t>('L');
    trailer[35] = static_cast<std::uint8_t>('E');

    writeAll(out_, trailer.data(), trailer.size());
    out_.flush();
    if (!out_) {
        throw std::runtime_error("TZL1 stream flush failed");
    }
    eos_written_ = true;
}

ContainerReader::ContainerReader(std::istream& in) : in_(in) {}

const StreamHeader& ContainerReader::readHeader() {
    if (header_read_) {
        throw std::runtime_error("TZL1 header has already been read");
    }

    std::array<std::uint8_t, kMinHeaderLength> raw{};
    readExact(in_, raw.data(), raw.size());

    if (raw[0] != static_cast<std::uint8_t>('T') || raw[1] != static_cast<std::uint8_t>('Z') ||
        raw[2] != static_cast<std::uint8_t>('L') || raw[3] != static_cast<std::uint8_t>('1')) {
        throw std::runtime_error("invalid TZL1 header magic");
    }

    StreamHeader header;
    header.version = readLE16(raw.data() + 4);
    header.header_len = readLE16(raw.data() + 6);
    header.schema_id = readLE16(raw.data() + 8);
    header.record_size = readLE16(raw.data() + 10);
    header.flags = readLE32(raw.data() + 12);
    header.max_frame_uncomp_bytes = readLE32(raw.data() + 16);
    header.header_checksum = readLE32(raw.data() + 20);

    const std::uint32_t computed_checksum = xxh32(raw.data(), 20, 0);
    if (computed_checksum != header.header_checksum) {
        throw std::runtime_error("TZL1 header checksum mismatch");
    }

    validateHeaderNumbers(header.version, header.header_len, header.schema_id, header.record_size,
                          header.flags, header.max_frame_uncomp_bytes);

    header_ = header;
    max_payload_len_ = payloadCapFor(header_.max_frame_uncomp_bytes);
    frames_read_ = 0;
    uncomp_instrs_sum_ = 0;
    stream_hasher_ = Xxh64(0);
    trailer_total_frames_ = 0;
    trailer_total_uncomp_instrs_ = 0;
    trailer_stream_checksum_ = 0;
    trailer_seek_index_total_bytes_ = 0;
    eos_reached_ = false;
    header_read_ = true;

    return header_;
}

void ContainerReader::updateStreamChecksum(const void* data, std::size_t size) {
    if (!header_read_) {
        throw std::runtime_error("TZL1 header must be read before stream checksum updates");
    }
    if (size != 0 && data == nullptr) {
        throw std::runtime_error("stream checksum input is null");
    }
    if (size != 0) {
        stream_hasher_.update(data, size);
    }
}

void ContainerReader::verifyStreamChecksum() const {
    if (!eos_reached_) {
        throw std::runtime_error("TZL1 EOS trailer has not been consumed");
    }
    verifyStreamChecksum(trailer_stream_checksum_);
}

void ContainerReader::verifyStreamChecksum(std::uint64_t trailer_checksum) const {
    if ((header_.flags & kFlagStreamChecksum) == 0) {
        if (trailer_checksum != 0) {
            throw std::runtime_error("TZL1 EOS stream checksum must be zero when disabled");
        }
        return;
    }
    if (stream_hasher_.digest() != trailer_checksum) {
        throw std::runtime_error("TZL1 stream checksum mismatch");
    }
}

void ContainerReader::requireEof() {
    if (!eos_reached_) {
        throw std::runtime_error("TZL1 EOS trailer has not been consumed");
    }
    if (in_.bad()) {
        throw std::runtime_error("container stream is in a bad state");
    }
    const int next = in_.peek();
    if (next != std::istream::traits_type::eof()) {
        throw std::runtime_error("trailing bytes after TZL1 EOS trailer");
    }
    if (in_.bad()) {
        throw std::runtime_error("container stream read failed while checking for trailing bytes");
    }
}

ReadStatus ContainerReader::readNextFrame(FrameData& out) {
    if (!header_read_) {
        throw std::runtime_error("TZL1 header must be read before frames");
    }
    if (eos_reached_) {
        out = FrameData{};
        return kEos;
    }

    std::uint32_t skippable_records = 0;
    std::uint64_t skippable_bytes = 0;

    while (true) {
        std::array<std::uint8_t, 8> prefix{};
        readExact(in_, prefix.data(), prefix.size());

        const std::uint8_t record_type = prefix[0];
        const std::uint8_t record_flags = prefix[1];
        const std::uint16_t reserved = readLE16(prefix.data() + 2);
        const std::uint32_t word = readLE32(prefix.data() + 4);

        if (record_type == kRecordEosTrailer) {
            if (record_flags != 0 || reserved != 0) {
                throw std::runtime_error("invalid TZL1 EOS trailer prefix");
            }

            std::array<std::uint8_t, 36> trailer{};
            std::copy_n(prefix.data(), prefix.size(), trailer.data());
            readExact(in_, trailer.data() + 8, 28);

            const std::uint32_t total_frames = readLE32(trailer.data() + 4);
            const std::uint64_t total_uncomp_instrs = readLE64(trailer.data() + 8);
            const std::uint64_t stream_checksum = readLE64(trailer.data() + 16);
            const std::uint32_t seek_index_total_bytes = readLE32(trailer.data() + 24);
            const std::uint32_t trailer_checksum = readLE32(trailer.data() + 28);

            if (trailer[32] != static_cast<std::uint8_t>('T') ||
                trailer[33] != static_cast<std::uint8_t>('Z') ||
                trailer[34] != static_cast<std::uint8_t>('L') ||
                trailer[35] != static_cast<std::uint8_t>('E')) {
                throw std::runtime_error("invalid TZL1 EOS trailer magic");
            }

            const std::uint32_t computed_checksum = xxh32(trailer.data(), 28, 0);
            if (computed_checksum != trailer_checksum) {
                throw std::runtime_error("TZL1 EOS trailer checksum mismatch");
            }

            if (total_frames != frames_read_) {
                throw std::runtime_error("TZL1 EOS total_frames does not match frame count");
            }
            if (total_uncomp_instrs != uncomp_instrs_sum_) {
                throw std::runtime_error("TZL1 EOS total_uncomp_instrs does not match frame sum");
            }

            if ((header_.flags & kFlagStreamChecksum) == 0 && stream_checksum != 0) {
                throw std::runtime_error("TZL1 EOS stream checksum must be zero when disabled");
            }

            trailer_total_frames_ = total_frames;
            trailer_total_uncomp_instrs_ = total_uncomp_instrs;
            trailer_stream_checksum_ = stream_checksum;
            trailer_seek_index_total_bytes_ = seek_index_total_bytes;
            eos_reached_ = true;
            out = FrameData{};
            return kEos;
        }

        if (record_type == kRecordDataFrame) {
            if (record_flags != 0 || reserved != 0) {
                throw std::runtime_error("TZL1 DATA_FRAME flags and reserved fields must be zero");
            }

            const std::uint32_t payload_len = word;
            if (payload_len < 8) {
                throw std::runtime_error("TZL1 DATA_FRAME payload is too short");
            }
            if (static_cast<std::uint64_t>(payload_len) > max_payload_len_) {
                throw std::runtime_error("TZL1 DATA_FRAME payload exceeds configured cap");
            }

            std::array<std::uint8_t, 8> fields{};
            readExact(in_, fields.data(), fields.size());

            const std::uint32_t uncomp_instrs = readLE32(fields.data());
            const std::uint32_t frame_checksum = readLE32(fields.data() + 4);

            if ((header_.flags & kFlagFrameChecksum) == 0 && frame_checksum != 0) {
                throw std::runtime_error("TZL1 DATA_FRAME checksum must be zero when disabled");
            }

            if (frames_read_ == std::numeric_limits<std::uint32_t>::max()) {
                throw std::runtime_error("TZL1 frame count overflow");
            }
            if (uncomp_instrs_sum_ > std::numeric_limits<std::uint64_t>::max() -
                                         static_cast<std::uint64_t>(uncomp_instrs)) {
                throw std::runtime_error("TZL1 uncompressed instruction count overflow");
            }

            const std::uint64_t uncomp_bytes = static_cast<std::uint64_t>(uncomp_instrs) *
                                               static_cast<std::uint64_t>(header_.record_size);
            if (uncomp_bytes > header_.max_frame_uncomp_bytes) {
                throw std::runtime_error(
                    "TZL1 DATA_FRAME uncompressed size exceeds max_frame_uncomp_bytes");
            }

            const std::uint32_t compressed_len = payload_len - 8u;
            std::vector<std::uint8_t> compressed;
            try {
                compressed.resize(static_cast<std::size_t>(compressed_len));
            } catch (const std::bad_alloc&) {
                throw std::runtime_error("failed to allocate TZL1 DATA_FRAME payload");
            } catch (const std::length_error&) {
                throw std::runtime_error("invalid TZL1 DATA_FRAME payload length");
            }

            if (compressed_len != 0) {
                readExact(in_, compressed.data(), compressed.size());
            }

            if ((header_.flags & kFlagFrameChecksum) != 0) {
                Xxh32State hasher(frames_read_);
                hasher.update(fields.data(), 4);
                if (compressed_len != 0) {
                    hasher.update(compressed.data(), compressed.size());
                }
                if (hasher.digest() != frame_checksum) {
                    throw std::runtime_error("TZL1 DATA_FRAME checksum mismatch");
                }
            }

            ++frames_read_;
            uncomp_instrs_sum_ += static_cast<std::uint64_t>(uncomp_instrs);

            out.uncomp_instrs = uncomp_instrs;
            out.frame_checksum = frame_checksum;
            out.openzl_frame = std::move(compressed);
            return kFrame;
        }

        if (record_type >= 0x80u && record_type <= 0xFEu) {
            if (record_flags != 0 || reserved != 0) {
                throw std::runtime_error(
                    "TZL1 skippable record flags and reserved fields must be zero");
            }
            if (static_cast<std::uint64_t>(word) > max_payload_len_) {
                throw std::runtime_error("TZL1 skippable record payload exceeds configured cap");
            }
            if (skippable_records == kMaxSkippableRecordsPerFrame) {
                throw std::runtime_error("TZL1 skippable record count exceeds per-frame budget");
            }
            const std::uint64_t skip_len = static_cast<std::uint64_t>(word);
            if (skip_len > kMaxSkippableBytesPerFrame ||
                skippable_bytes > kMaxSkippableBytesPerFrame - skip_len) {
                throw std::runtime_error("TZL1 skippable bytes exceed per-frame budget");
            }
            ++skippable_records;
            skippable_bytes += skip_len;
            skipExact(in_, skip_len);
            continue;
        }

        throw std::runtime_error("invalid TZL1 record type");
    }
}

}  // namespace tracezl
