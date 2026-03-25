#include "config_wrapper.h"

#include <cstring>
#include <stdexcept>

namespace tracezl {

std::string wrapConfig(const std::string& openzlBlob, uint16_t historyBits) {
    ConfigHeader header;
    std::memcpy(header.magic, kConfigMagic, 4);
    header.version = kConfigVersion;
    header.history_bits = historyBits;

    std::string result(kConfigHeaderSize + openzlBlob.size(), '\0');
    std::memcpy(&result[0], &header, kConfigHeaderSize);
    std::memcpy(&result[kConfigHeaderSize], openzlBlob.data(), openzlBlob.size());
    return result;
}

std::string unwrapConfig(const std::string& wrappedConfig, uint16_t& historyBits) {
    if (wrappedConfig.size() < kConfigHeaderSize) {
        throw std::runtime_error(
            "Config file too small (" + std::to_string(wrappedConfig.size()) +
            " bytes). Expected tracezl config with at least " +
            std::to_string(kConfigHeaderSize) + " byte header.");
    }

    ConfigHeader header;
    std::memcpy(&header, wrappedConfig.data(), kConfigHeaderSize);

    if (std::memcmp(header.magic, kConfigMagic, 4) != 0) {
        throw std::runtime_error(
            "Invalid config file: missing tracezl magic header. "
            "This config was not created by the current version of tracezl.");
    }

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

    historyBits = header.history_bits;
    return wrappedConfig.substr(kConfigHeaderSize);
}

}  // namespace tracezl
