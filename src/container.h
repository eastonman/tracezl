#ifndef TRACEZL_CONTAINER_H
#define TRACEZL_CONTAINER_H

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <vector>

namespace tracezl {

constexpr std::uint16_t kFormatVersion = 1;
constexpr std::uint16_t kMinHeaderLength = 24;
constexpr std::uint16_t kMaxHeaderLength = 4096;
constexpr std::uint16_t kSchemaChampsimStd64B = 1;
constexpr std::uint16_t kRecordSizeChampsimStd64B = 64;
constexpr std::uint16_t kMaxRecordSize = 4096;
constexpr std::uint32_t kFlagFrameChecksum = 1u << 0;
constexpr std::uint32_t kFlagStreamChecksum = 1u << 1;
constexpr std::uint32_t kMaxFrameUncompBytesHardCap = 512u * 1024u * 1024u;
constexpr std::uint32_t kDefaultMaxFrameUncompBytes = 64u * 1024u * 1024u;
constexpr std::uint32_t kMaxSkippableRecordsPerFrame = 1024;
constexpr std::uint64_t kMaxSkippableBytesPerFrame = 64ull * 1024ull * 1024ull;
constexpr std::uint8_t kRecordDataFrame = 0x01;
constexpr std::uint8_t kRecordMetadataKv = 0x81;
constexpr std::uint8_t kRecordSeekIndex = 0x82;
constexpr std::uint8_t kRecordEosTrailer = 0xFF;

enum ReadStatus { kFrame = 0, kEos = 1 };

// Self-contained xxHash-compatible checksums.
std::uint32_t xxh32(const void* data, std::size_t len, std::uint32_t seed = 0);
std::uint64_t xxh64(const void* data, std::size_t len, std::uint64_t seed = 0);

// Incremental XXH64 for computing the stream checksum over uncompressed bytes.
class Xxh64 {
public:
    explicit Xxh64(std::uint64_t seed = 0) noexcept;
    void update(const void* data, std::size_t len);
    std::uint64_t digest() const noexcept;

private:
    std::uint64_t v1_ = 0;
    std::uint64_t v2_ = 0;
    std::uint64_t v3_ = 0;
    std::uint64_t v4_ = 0;
    std::uint64_t seed_ = 0;
    std::uint64_t total_len_ = 0;
    std::uint8_t buffer_[32] = {};
    std::size_t buffered_ = 0;
};

struct StreamHeader {
    std::uint16_t version = kFormatVersion;
    std::uint16_t header_len = kMinHeaderLength;
    std::uint16_t schema_id = kSchemaChampsimStd64B;
    std::uint16_t record_size = kRecordSizeChampsimStd64B;
    std::uint32_t flags = kFlagFrameChecksum | kFlagStreamChecksum;
    std::uint32_t max_frame_uncomp_bytes = kDefaultMaxFrameUncompBytes;
    std::uint32_t header_checksum = 0;
};

struct SeekEntry {
    std::uint64_t file_offset = 0;
    std::uint32_t record_bytes = 0;
    std::uint32_t uncomp_instrs = 0;
};

struct StreamInfo {
    StreamHeader header{};
    std::uint32_t total_frames = 0;
    std::uint64_t total_uncomp_instrs = 0;
    std::uint64_t stream_checksum = 0;
    std::uint64_t file_size = 0;
    std::uint32_t seek_index_total_bytes = 0;
    bool has_seek_index = false;
    std::vector<SeekEntry> seek_entries;
};

struct WriterConfig {
    std::uint16_t schema_id = kSchemaChampsimStd64B;
    std::uint16_t record_size = kRecordSizeChampsimStd64B;
    std::uint32_t flags = kFlagFrameChecksum | kFlagStreamChecksum;
    std::uint32_t max_frame_uncomp_bytes = kDefaultMaxFrameUncompBytes;
};

class ContainerWriter {
public:
    explicit ContainerWriter(std::ostream& out, const WriterConfig& config = WriterConfig());

    void writeHeader();

    // Feed uncompressed frame bytes into the stream checksum state.
    void updateStreamChecksum(const void* data, std::size_t size);

    void writeDataFrame(std::uint32_t uncomp_instrs, const std::uint8_t* compressed_bytes,
                        std::size_t compressed_size);

    void writeDataFrame(std::uint32_t uncomp_instrs,
                        const std::vector<std::uint8_t>& compressed_bytes);

    // Emit an optional SEEK_INDEX (0x82) skippable record before EOS_TRAILER.
    void writeSeekIndex();

    void writeEosTrailer();

    std::uint32_t framesWritten() const noexcept { return frames_written_; }
    std::uint64_t totalUncompInstrsWritten() const noexcept { return total_uncomp_instrs_written_; }

private:
    std::ostream& out_;
    WriterConfig config_;
    bool header_written_ = false;
    bool seek_index_eligible_ = true;
    bool seek_index_written_ = false;
    bool eos_written_ = false;
    std::uint32_t frames_written_ = 0;
    std::uint64_t total_uncomp_instrs_written_ = 0;
    std::uint64_t bytes_written_ = 0;
    std::uint32_t seek_index_total_bytes_ = 0;
    std::vector<SeekEntry> seek_entries_;
    Xxh64 stream_hasher_;
};

struct FrameData {
    std::uint32_t uncomp_instrs = 0;
    std::uint32_t frame_checksum = 0;
    std::vector<std::uint8_t> openzl_frame;
};

class ContainerReader {
public:
    using ReadStatus = tracezl::ReadStatus;
    static constexpr ReadStatus kFrame = tracezl::kFrame;
    static constexpr ReadStatus kEos = tracezl::kEos;

    explicit ContainerReader(std::istream& in);

    const StreamHeader& readHeader();
    ReadStatus readNextFrame(FrameData& out);

    // Read and validate a single DATA_FRAME directly from a seekable stream using a SeekEntry.
    static void readFrameAt(std::istream& in, const StreamHeader& header, const SeekEntry& entry,
                            std::uint32_t frame_index, FrameData& out);

    // Feed uncompressed frame bytes into the stream checksum state (in frame order).
    void updateStreamChecksum(const void* data, std::size_t size);

    // Verify accumulated stream checksum against the EOS trailer checksum after
    // all frames have been decoded and fed via updateStreamChecksum().
    void verifyStreamChecksum() const;

    // Reject trailing bytes after the EOS trailer for strict single-stream inputs.
    void requireEof();

    const StreamHeader& header() const noexcept { return header_; }
    std::uint32_t framesRead() const noexcept { return frames_read_; }
    bool eosReached() const noexcept { return eos_reached_; }

    std::uint32_t totalFrames() const noexcept { return trailer_total_frames_; }
    std::uint64_t totalUncompInstrs() const noexcept { return trailer_total_uncomp_instrs_; }
    std::uint64_t streamChecksum() const noexcept { return trailer_stream_checksum_; }
    std::uint32_t seekIndexTotalBytes() const noexcept { return trailer_seek_index_total_bytes_; }

private:
    void verifyStreamChecksum(std::uint64_t trailer_checksum) const;

    std::istream& in_;
    StreamHeader header_{};
    bool header_read_ = false;
    bool eos_reached_ = false;
    std::uint64_t max_payload_len_ = 0;

    std::uint32_t frames_read_ = 0;
    std::uint64_t uncomp_instrs_sum_ = 0;
    Xxh64 stream_hasher_;

    std::uint32_t trailer_total_frames_ = 0;
    std::uint64_t trailer_total_uncomp_instrs_ = 0;
    std::uint64_t trailer_stream_checksum_ = 0;
    std::uint32_t trailer_seek_index_total_bytes_ = 0;
    std::uint32_t seen_seek_index_total_bytes_ = 0;
};

// Inspect a seekable TZL1 stream in O(1) using its EOS trailer and optional SEEK_INDEX.
StreamInfo inspectContainer(std::istream& in);

}  // namespace tracezl

#endif  // TRACEZL_CONTAINER_H
