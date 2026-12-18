#include "config_wrapper.h"

#include <cstring>
#include <stdexcept>

namespace tracezl {

namespace {

void writeU8(std::string& out, uint8_t value) { out.push_back(static_cast<char>(value)); }

void writeU16LE(std::string& out, uint16_t value) {
    out.push_back(static_cast<char>(value & 0xFFu));
    out.push_back(static_cast<char>((value >> 8) & 0xFFu));
}

uint8_t readU8(const std::string& in, size_t offset) { return static_cast<uint8_t>(in[offset]); }

uint16_t readU16LE(const std::string& in, size_t offset) {
    uint16_t lo = static_cast<uint8_t>(in[offset]);
    uint16_t hi = static_cast<uint8_t>(in[offset + 1]);
    return static_cast<uint16_t>(lo | (hi << 8));
}

}  // namespace

std::string wrapConfig(const std::string& openzlBlob, const GshareConfig& config) {
    std::string result;
    result.reserve(kConfigHeaderSize + openzlBlob.size());

    result.append(kConfigMagic, 4);
    writeU16LE(result, kConfigVersion);
    writeU8(result, config.enabled ? kGshareEnabledFlag : 0);
    writeU8(result, config.history_bits);
    writeU8(result, config.initial_counter);
    writeU8(result, config.reset_policy);
    writeU8(result, 0);
    writeU8(result, 0);

    result.append(openzlBlob);
    return result;
}

std::string unwrapConfig(const std::string& wrappedConfig, GshareConfig& config) {
    if (wrappedConfig.size() < kConfigHeaderSize) {
        throw std::runtime_error("Config file is too small to contain a valid tracezl header.");
    }

    if (std::memcmp(wrappedConfig.data(), kConfigMagic, 4) != 0) {
        throw std::runtime_error(
            "Invalid config magic. Expected tracezl wrapper header; pre-wrapper configs are not "
            "supported.");
    }

    uint16_t version = readU16LE(wrappedConfig, 4);
    if (version != kConfigVersion) {
        throw std::runtime_error("Unsupported config version " + std::to_string(version) +
                                 ". Expected version " + std::to_string(kConfigVersion) + ".");
    }

    uint8_t flags = readU8(wrappedConfig, 6);
    uint8_t history_bits = readU8(wrappedConfig, 7);
    uint8_t initial_counter = readU8(wrappedConfig, 8);
    uint8_t reset_policy = readU8(wrappedConfig, 9);

    if (history_bits < 1 || history_bits > 20) {
        throw std::runtime_error("Invalid history_bits " + std::to_string(history_bits) +
                                 " in config. Expected 1-20.");
    }

    if (initial_counter > 3) {
        throw std::runtime_error("Invalid initial_counter " + std::to_string(initial_counter) +
                                 " in config. Expected 0-3.");
    }

    if (reset_policy != kResetPerFrame) {
        throw std::runtime_error("Unsupported reset_policy " + std::to_string(reset_policy) +
                                 " in config. Only per-frame reset (0) is supported.");
    }

    config.enabled = (flags & kGshareEnabledFlag) != 0;
    config.history_bits = history_bits;
    config.initial_counter = initial_counter;
    config.reset_policy = reset_policy;

    return wrappedConfig.substr(kConfigHeaderSize);
}

}  // namespace tracezl
