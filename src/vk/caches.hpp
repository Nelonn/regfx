#pragma once

// What the render passes and framebuffers of a device without dynamic rendering are found
// by. The caches themselves belong to VKHandle.

#include "api.hpp"

#include <cstddef>

namespace regfx {

struct RenderPassKey {
  VkFormat color_format;
  VkAttachmentLoadOp color_load_op;
  VkAttachmentStoreOp color_store_op;
  VkImageLayout color_initial_layout;
  VkImageLayout color_final_layout;
  // A second color attachment (RenderPassDesc::color_attachment1), or VK_FORMAT_UNDEFINED.
  VkFormat color1_format = VK_FORMAT_UNDEFINED;
  VkAttachmentLoadOp color1_load_op = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  VkImageLayout color1_layout = VK_IMAGE_LAYOUT_UNDEFINED; // initial and final
  VkFormat stencil_format = VK_FORMAT_UNDEFINED;
  VkAttachmentLoadOp stencil_load_op = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  VkAttachmentStoreOp stencil_store_op = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  VkImageLayout stencil_initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageLayout stencil_final_layout = VK_IMAGE_LAYOUT_UNDEFINED;

  auto operator==(const RenderPassKey& other) const -> bool = default;
};

/// Mixes `value` into `seed`: every field of a key moves every bit of its hash.
inline void vkHashMix(size_t& seed, uint64_t value) {
  seed ^= static_cast<size_t>(value) + static_cast<size_t>(0x9E3779B97F4A7C15ull) + (seed << 6) + (seed >> 2);
}

struct RenderPassKeyHash {
  auto operator()(const RenderPassKey& key) const -> size_t {
    size_t seed = 0;
    vkHashMix(seed, static_cast<uint32_t>(key.color_format));
    vkHashMix(seed, static_cast<uint32_t>(key.color_load_op));
    vkHashMix(seed, static_cast<uint32_t>(key.color_store_op));
    vkHashMix(seed, static_cast<uint32_t>(key.color_initial_layout));
    vkHashMix(seed, static_cast<uint32_t>(key.color_final_layout));
    vkHashMix(seed, static_cast<uint32_t>(key.color1_format));
    vkHashMix(seed, static_cast<uint32_t>(key.color1_load_op));
    vkHashMix(seed, static_cast<uint32_t>(key.color1_layout));
    vkHashMix(seed, static_cast<uint32_t>(key.stencil_format));
    vkHashMix(seed, static_cast<uint32_t>(key.stencil_load_op));
    vkHashMix(seed, static_cast<uint32_t>(key.stencil_store_op));
    vkHashMix(seed, static_cast<uint32_t>(key.stencil_initial_layout));
    vkHashMix(seed, static_cast<uint32_t>(key.stencil_final_layout));
    return seed;
  }
};

struct FramebufferKey {
  VkRenderPass render_pass;
  VkImageView color_view;
  VkImageView color1_view = VK_NULL_HANDLE;
  VkImageView stencil_view = VK_NULL_HANDLE;
  uint32_t width;
  uint32_t height;

  auto operator==(const FramebufferKey& other) const -> bool = default;
};

struct FramebufferKeyHash {
  auto operator()(const FramebufferKey& key) const -> size_t {
    // (vkHandleBits: a handle is not a pointer on every platform.)
    size_t seed = 0;
    vkHashMix(seed, vkHandleBits(key.render_pass));
    vkHashMix(seed, vkHandleBits(key.color_view));
    vkHashMix(seed, vkHandleBits(key.color1_view));
    vkHashMix(seed, vkHandleBits(key.stencil_view));
    vkHashMix(seed, key.width);
    vkHashMix(seed, key.height);
    return seed;
  }
};

} // namespace regfx
