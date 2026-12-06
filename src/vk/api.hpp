#pragma once

// The Vulkan headers as the backend uses them: no prototypes, every call goes through the
// dispatch table of VKHandle.

#include <regfx/backend_vulkan.hpp>

#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#define VULKAN_HPP_NO_EXCEPTIONS
#define VULKAN_HPP_ASSERT_ON_RESULT(value) assert(value)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.hpp>

#include <cstdint>
#include <type_traits>

namespace regfx {

/// A Vulkan handle as a number and back: handles are pointers or 64-bit integers
/// depending on the platform.
template <typename HANDLE>
inline auto vkHandleBits(HANDLE handle) -> uint64_t {
  if constexpr (std::is_pointer_v<HANDLE>) {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  } else {
    return static_cast<uint64_t>(handle);
  }
}
template <typename HANDLE>
inline auto vkHandleFromBits(uint64_t bits) -> HANDLE {
  if constexpr (std::is_pointer_v<HANDLE>) {
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(bits));
  } else {
    return static_cast<HANDLE>(bits);
  }
}

} // namespace regfx
