#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace tracezl {

// tracezl config wrapper format:
// [magic: 4 bytes "TZL\0"] [wrapper_version: uint16] [flags: uint8]
// [history_bits: uint8] [initial_counter: uint8] [reset_policy: uint8]
// [reserved: 2 bytes] [openzl_blob...]
//
// This wrapper stores gshare configuration metadata alongside the OpenZL
// serialized compressor blob. Runtime predictor state (PHT/GHR) is never
// persisted — it is reconstructed deterministically from trace data within
// each compressed frame.

constexpr char kConfigMagic[4] = {'T', 'Z', 'L', '\0'};
constexpr uint16_t kConfigVersion = 2;
constexpr size_t kConfigHeaderSize = 12;

// Flags byte
constexpr uint8_t kGshareEnabledFlag = 0x01;

// Reset policy values
constexpr uint8_t kResetPerFrame = 0;  // reset predictor at each compressed frame

struct ConfigHeader {
    char magic[4];          // "TZL\0"
    uint16_t version;       // wrapper format version
    uint8_t flags;          // bit 0: gshare enabled
    uint8_t history_bits;   // gshare history length (1-20)
    uint8_t initial_counter; // initial PHT counter value (0-3)
    uint8_t reset_policy;   // 0 = reset per frame
    uint8_t reserved[2];    // future use, must be 0
};

static_assert(sizeof(ConfigHeader) == kConfigHeaderSize, "ConfigHeader must be 12 bytes");

// Gshare configuration metadata extracted from config file
struct GshareConfig {
    bool enabled;
    uint8_t history_bits;
    uint8_t initial_counter;
    uint8_t reset_policy;
    bool legacy = false;  // true if loaded from a pre-wrapper config (no TZL header)
};

// Wrap an OpenZL blob with tracezl gshare metadata.
std::string wrapConfig(const std::string& openzlBlob, const GshareConfig& config);

// Unwrap a tracezl config file. Returns the OpenZL blob and gshare config.
// Throws if the config is invalid or has unsupported version.
std::string unwrapConfig(const std::string& wrappedConfig, GshareConfig& config);

// Compressed file prefix: 4-byte fingerprint of the full wrapped config (gshare
// params + serialized OpenZL model). Verified during decompression to detect
// config mismatches early, including different training runs with the same gshare settings.
constexpr size_t kCompressedPrefixSize = 4;

// Compute a 4-byte FNV-1a hash of the full wrapped config file content.
// Covers both gshare parameters and the serialized OpenZL model blob.
inline uint32_t configFingerprint(const std::string& wrappedConfig) {
    uint32_t hash = 0x811c9dc5u;  // FNV-1a offset basis
    for (unsigned char c : wrappedConfig) {
        hash ^= c;
        hash *= 0x01000193u;  // FNV-1a prime
    }
    return hash;
}

// Create default gshare config
inline GshareConfig defaultGshareConfig(uint8_t history_bits = 12) {
    return GshareConfig{
        .enabled = true,
        .history_bits = history_bits,
        .initial_counter = 2,  // weakly taken
        .reset_policy = kResetPerFrame,
    };
}

}  // namespace tracezl
