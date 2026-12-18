#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace tracezl {

// tracezl config wrapper format:
// [magic: 4 bytes "TZL\0"] [wrapper_version: uint16 LE] [flags: uint8]
// [history_bits: uint8] [initial_counter: uint8] [reset_policy: uint8]
// [reserved: 2 bytes] [openzl_blob...]
//
// This wrapper stores gshare configuration metadata alongside the OpenZL
// serialized compressor blob. Runtime predictor state (PHT/GHR) is never
// persisted -- it is reconstructed deterministically from trace data within
// each compressed frame.

constexpr char kConfigMagic[4] = {'T', 'Z', 'L', '\0'};
constexpr uint16_t kConfigVersion = 2;
constexpr size_t kConfigHeaderSize = 12;

// Fused model wrapper format:
// [magic: 4 bytes "TZFM"] [version: uint8 == 1] [reserved: 3 zero bytes] [openzl_blob...]
constexpr char kFusedModelMagic[4] = {'T', 'Z', 'F', 'M'};
constexpr uint8_t kFusedModelVersion = 1;
constexpr size_t kFusedModelHeaderSize = 8;

// Flags byte
constexpr uint8_t kGshareEnabledFlag = 0x01;

// Reset policy values
constexpr uint8_t kResetPerFrame = 0;  // reset predictor at each compressed frame

struct ConfigHeader {
    char magic[4];            // "TZL\0"
    uint16_t version;         // wrapper format version
    uint8_t flags;            // bit 0: gshare enabled
    uint8_t history_bits;     // gshare history length (1-20)
    uint8_t initial_counter;  // initial PHT counter value (0-3)
    uint8_t reset_policy;     // 0 = reset per frame
    uint8_t reserved[2];      // future use, must be 0
};

static_assert(sizeof(ConfigHeader) == kConfigHeaderSize, "ConfigHeader must be 12 bytes");

// Gshare configuration metadata extracted from config file
struct GshareConfig {
    bool enabled;
    uint8_t history_bits;
    uint8_t initial_counter;
    uint8_t reset_policy;
};

// Wrap an OpenZL blob with tracezl gshare metadata. The header fields are
// serialized explicitly in little-endian order.
std::string wrapConfig(const std::string& openzlBlob, const GshareConfig& config);

// Unwrap a tracezl config file. Returns the OpenZL blob and gshare config.
// Throws if the config is invalid or has unsupported version.
std::string unwrapConfig(const std::string& wrappedConfig, GshareConfig& config);

// Returns true if the buffer starts with the fused model magic ("TZFM").
bool isFusedModel(const std::string& data);

// Wrap a serialized fused OpenZL compressor blob with the TZFM header.
std::string wrapFusedModel(const std::string& openzlBlob);

// Validate and unwrap a TZFM fused model file, returning the serialized OpenZL blob.
std::string unwrapFusedModel(const std::string& wrappedModel);

// Create default gshare config
inline GshareConfig defaultGshareConfig(uint8_t history_bits = 12) {
    GshareConfig cfg;
    cfg.enabled = true;
    cfg.history_bits = history_bits;
    cfg.initial_counter = 2;  // weakly taken
    cfg.reset_policy = kResetPerFrame;
    return cfg;
}

}  // namespace tracezl
