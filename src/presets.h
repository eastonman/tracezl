#pragma once

#include <memory>
#include <string>

#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_version.h"

namespace tracezl {

inline constexpr int kTracezlOpenzlFormatVersion = 27;
static_assert(kTracezlOpenzlFormatVersion <= ZL_MAX_FORMAT_VERSION,
              "Pinned OpenZL wire format version exceeds library maximum");

enum class CompressionPreset { kFast, kDefault, kMax };

// Case-insensitive matching of "fast", "default" and "max".
CompressionPreset parsePreset(const std::string& name);

// Canonical lower-case name for a preset.
std::string presetName(CompressionPreset preset);

// Attempts to deserialize the embedded universal ACE model onto the provided
// compressor. Returns true if the embedded model loaded successfully.
bool tryLoadBuiltinDefaultModel(openzl::Compressor& compressor);

// Builds a compressor wired to the fused microarchitecture encoder for the
// requested preset. The returned compressor already has its starting graph
// selected and is ready to be referenced by a CCtx.
std::unique_ptr<openzl::Compressor> createCompressorForPreset(CompressionPreset preset);

// Registers every custom decoder needed by the fused preset pipelines.
void registerAllDecoders(openzl::DCtx& dctx);

}  // namespace tracezl
