#include "config_wrapper.h"

#include <cstring>
#include <stdexcept>

#include "gshare_predictor.h"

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
    if (config.history_bits < GsharePredictor::kMinHistoryBits ||
        config.history_bits > GsharePredictor::kMaxHistoryBits) {
        throw std::runtime_error("Invalid history_bits " +
                                 std::to_string(static_cast<unsigned>(config.history_bits)) +
                                 " in config. Expected 1-20.");
    }
    if (config.initial_counter > GsharePredictor::kMaxCounter) {
        throw std::runtime_error("Invalid initial_counter " +
                                 std::to_string(static_cast<unsigned>(config.initial_counter)) +
                                 " in config. Expected 0-3.");
    }
    if (config.reset_policy != kResetPerFrame) {
        throw std::runtime_error("Unsupported reset_policy " +
                                 std::to_string(static_cast<unsigned>(config.reset_policy)) +
                                 " in config. Only per-frame reset (0) is supported.");
    }
    if (openzlBlob.empty()) {
        throw std::runtime_error("Cannot wrap empty OpenZL config blob.");
    }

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
    uint8_t reserved0 = readU8(wrappedConfig, 10);
    uint8_t reserved1 = readU8(wrappedConfig, 11);

    if ((flags & static_cast<uint8_t>(~kGshareEnabledFlag)) != 0) {
        throw std::runtime_error("Unsupported flags " +
                                 std::to_string(static_cast<unsigned>(flags)) + " in config.");
    }

    if (reserved0 != 0 || reserved1 != 0) {
        throw std::runtime_error("Non-zero reserved bytes in config header.");
    }

    if (history_bits < GsharePredictor::kMinHistoryBits ||
        history_bits > GsharePredictor::kMaxHistoryBits) {
        throw std::runtime_error("Invalid history_bits " +
                                 std::to_string(static_cast<unsigned>(history_bits)) +
                                 " in config. Expected 1-20.");
    }

    if (initial_counter > GsharePredictor::kMaxCounter) {
        throw std::runtime_error("Invalid initial_counter " +
                                 std::to_string(static_cast<unsigned>(initial_counter)) +
                                 " in config. Expected 0-3.");
    }

    if (reset_policy != kResetPerFrame) {
        throw std::runtime_error("Unsupported reset_policy " +
                                 std::to_string(static_cast<unsigned>(reset_policy)) +
                                 " in config. Only per-frame reset (0) is supported.");
    }

    if (wrappedConfig.size() == kConfigHeaderSize) {
        throw std::runtime_error("Config file contains an empty OpenZL payload.");
    }

    config.enabled = (flags & kGshareEnabledFlag) != 0;
    config.history_bits = history_bits;
    config.initial_counter = initial_counter;
    config.reset_policy = reset_policy;

    return wrappedConfig.substr(kConfigHeaderSize);
}

bool isFusedModel(const std::string& data) {
    return data.size() >= sizeof(kFusedModelMagic) &&
           std::memcmp(data.data(), kFusedModelMagic, sizeof(kFusedModelMagic)) == 0;
}

std::string wrapFusedModel(const std::string& openzlBlob) {
    if (openzlBlob.empty()) {
        throw std::runtime_error("Cannot wrap empty fused model payload.");
    }
    std::string out;
    out.reserve(kFusedModelHeaderSize + openzlBlob.size());
    out.append(kFusedModelMagic, sizeof(kFusedModelMagic));
    writeU8(out, kFusedModelVersion);
    writeU8(out, 0);
    writeU8(out, 0);
    writeU8(out, 0);
    out.append(openzlBlob);
    return out;
}

std::string unwrapFusedModel(const std::string& wrappedModel) {
    if (!isFusedModel(wrappedModel)) {
        throw std::runtime_error("Invalid fused model magic. Expected TZFM header.");
    }
    if (wrappedModel.size() < kFusedModelHeaderSize) {
        throw std::runtime_error("Fused model file is truncated (header incomplete).");
    }
    const uint8_t version = readU8(wrappedModel, 4);
    if (version != kFusedModelVersion) {
        throw std::runtime_error("Unsupported fused model version " +
                                 std::to_string(static_cast<unsigned>(version)) +
                                 ". Expected version " +
                                 std::to_string(static_cast<unsigned>(kFusedModelVersion)) + ".");
    }
    if (readU8(wrappedModel, 5) != 0 || readU8(wrappedModel, 6) != 0 ||
        readU8(wrappedModel, 7) != 0) {
        throw std::runtime_error("Non-zero reserved bytes in TZFM fused model header.");
    }
    if (wrappedModel.size() == kFusedModelHeaderSize) {
        throw std::runtime_error("TZFM fused model file contains an empty OpenZL payload.");
    }
    return wrappedModel.substr(kFusedModelHeaderSize);
}

}  // namespace tracezl
