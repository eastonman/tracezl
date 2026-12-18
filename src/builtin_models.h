#ifndef TRACEZL_BUILTIN_MODELS_H
#define TRACEZL_BUILTIN_MODELS_H

#include <cstddef>
#include <cstdint>

namespace tracezl::builtin {

const std::uint8_t* defaultModelData() noexcept;
std::size_t defaultModelSize() noexcept;

}  // namespace tracezl::builtin

#endif  // TRACEZL_BUILTIN_MODELS_H
