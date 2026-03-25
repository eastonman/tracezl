#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace tracezl {

// tracezl config wrapper format:
// [magic: 4 bytes "TZL\0"] [version: uint16] [history_bits: uint16] [openzl_blob...]
//
// This wrapper stores gshare configuration metadata alongside the OpenZL
// serialized compressor blob. Runtime predictor state (PHT/GHR) is never
// persisted — it is reconstructed deterministically from trace data within
// each compressed frame.

constexpr char kConfigMagic[4] = {'T', 'Z', 'L', '\0'};
constexpr uint16_t kConfigVersion = 1;
constexpr size_t kConfigHeaderSize = 8;  // 4 (magic) + 2 (version) + 2 (history_bits)

struct ConfigHeader {
    char magic[4];
    uint16_t version;
    uint16_t history_bits;
};

static_assert(sizeof(ConfigHeader) == kConfigHeaderSize, "ConfigHeader must be 8 bytes");

// Wrap an OpenZL blob with tracezl gshare metadata.
std::string wrapConfig(const std::string& openzlBlob, uint16_t historyBits);

// Unwrap a tracezl config file. Returns the OpenZL blob and extracts history_bits.
// Throws if the config is invalid or has unsupported version.
std::string unwrapConfig(const std::string& wrappedConfig, uint16_t& historyBits);

}  // namespace tracezl
