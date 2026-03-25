#include "config_wrapper.h"

#include <cstring>
#include <stdexcept>

namespace tracezl {

std::string wrapConfig(const std::string& openzlBlob, const GshareConfig& config) {
    ConfigHeader header;
    std::memset(&header, 0, sizeof(header));
    std::memcpy(header.magic, kConfigMagic, 4);
    header.version = kConfigVersion;
    header.flags = config.enabled ? kGshareEnabledFlag : 0;
    header.history_bits = config.history_bits;
    header.initial_counter = config.initial_counter;
    header.reset_policy = config.reset_policy;

    std::string result(kConfigHeaderSize + openzlBlob.size(), '\0');
    std::memcpy(&result[0], &header, kConfigHeaderSize);
    std::memcpy(&result[kConfigHeaderSize], openzlBlob.data(), openzlBlob.size());
    return result;
}

std::string unwrapConfig(const std::string& wrappedConfig, GshareConfig& config) {
    // Legacy fallback: if the file doesn't start with the TZL magic, treat
    // it as a plain OpenZL blob from a pre-wrapper build (gshare disabled).
    bool hasHeader = (wrappedConfig.size() >= kConfigHeaderSize &&
                      std::memcmp(wrappedConfig.data(), kConfigMagic, 4) == 0);
    if (!hasHeader) {
        config = GshareConfig{false, 12, 2, kResetPerFrame, true};
        return wrappedConfig;
    }

    ConfigHeader header;
    std::memcpy(&header, wrappedConfig.data(), kConfigHeaderSize);

    if (header.version != kConfigVersion) {
        throw std::runtime_error(
            "Unsupported config version " + std::to_string(header.version) +
            ". Expected version " + std::to_string(kConfigVersion) + ".");
    }

    if (header.history_bits < 1 || header.history_bits > 20) {
        throw std::runtime_error(
            "Invalid history_bits " + std::to_string(header.history_bits) +
            " in config. Expected 1-20.");
    }

    if (header.initial_counter > 3) {
        throw std::runtime_error(
            "Invalid initial_counter " + std::to_string(header.initial_counter) +
            " in config. Expected 0-3.");
    }

    if (header.reset_policy != kResetPerFrame) {
        throw std::runtime_error(
            "Unsupported reset_policy " + std::to_string(header.reset_policy) +
            " in config. Only per-frame reset (0) is supported.");
    }

    config.enabled = (header.flags & kGshareEnabledFlag) != 0;
    config.history_bits = header.history_bits;
    config.initial_counter = header.initial_counter;
    config.reset_policy = header.reset_policy;
    config.legacy = false;

    return wrappedConfig.substr(kConfigHeaderSize);
}

}  // namespace tracezl
