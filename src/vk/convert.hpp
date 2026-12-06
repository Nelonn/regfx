#pragma once

// regfx descriptions as Vulkan ones. Pure functions: nothing here touches a device.

#include "api.hpp"

namespace regfx {

inline auto toVkFormat(PixelFormat pf) -> VkFormat {
  switch (pf) {
    case PixelFormat::Stencil8:
      return VK_FORMAT_S8_UINT;
      // 8 bpp
    case PixelFormat::R8Unorm:
      return VK_FORMAT_R8_UNORM;

      // 16 bpp
    case PixelFormat::R16Unorm:
      return VK_FORMAT_R16_UNORM;
    case PixelFormat::R8G8Unorm:
      return VK_FORMAT_R8G8_UNORM;

      // 32 bpp
    case PixelFormat::R16G16Unorm:
      return VK_FORMAT_R16G16_UNORM;
    case PixelFormat::R16G16Uint:
      return VK_FORMAT_R16G16_UINT;
    case PixelFormat::R8G8B8A8Unorm:
      return VK_FORMAT_R8G8B8A8_UNORM;
    case PixelFormat::R8G8B8A8UnormSrgb:
      return VK_FORMAT_R8G8B8A8_SRGB;
    case PixelFormat::B8G8R8A8Unorm:
      return VK_FORMAT_B8G8R8A8_UNORM;
    case PixelFormat::B8G8R8A8UnormSrgb:
      return VK_FORMAT_B8G8R8A8_SRGB;
      // (Vulkan names a packed format from its highest bits down: red in the lowest ten bits
      // is A2B10G10R10.)
    case PixelFormat::R10G10B10A2Unorm:
      return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case PixelFormat::B10G10R10A2Unorm:
      return VK_FORMAT_A2R10G10B10_UNORM_PACK32;

      // 64 bpp
    case PixelFormat::R16G16B16A16Unorm:
      return VK_FORMAT_R16G16B16A16_UNORM;
    case PixelFormat::R16G16B16A16Uint:
      return VK_FORMAT_R16G16B16A16_UINT;
    case PixelFormat::R16G16B16A16Float:
      return VK_FORMAT_R16G16B16A16_SFLOAT;

      // 128 bpp
    case PixelFormat::R32G32B32A32Float:
      return VK_FORMAT_R32G32B32A32_SFLOAT;

    default:
      return VK_FORMAT_UNDEFINED;
  }
}

inline auto fromVkFormat(VkFormat format) -> PixelFormat {
  switch (format) {
    case VK_FORMAT_S8_UINT: return PixelFormat::Stencil8;
    case VK_FORMAT_R8_UNORM: return PixelFormat::R8Unorm;
    case VK_FORMAT_R16_UNORM: return PixelFormat::R16Unorm;
    case VK_FORMAT_R8G8_UNORM: return PixelFormat::R8G8Unorm;
    case VK_FORMAT_R16G16_UNORM: return PixelFormat::R16G16Unorm;
    case VK_FORMAT_R8G8B8A8_UNORM: return PixelFormat::R8G8B8A8Unorm;
    case VK_FORMAT_R8G8B8A8_SRGB: return PixelFormat::R8G8B8A8UnormSrgb;
    case VK_FORMAT_B8G8R8A8_UNORM: return PixelFormat::B8G8R8A8Unorm;
    case VK_FORMAT_B8G8R8A8_SRGB: return PixelFormat::B8G8R8A8UnormSrgb;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return PixelFormat::R10G10B10A2Unorm;
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return PixelFormat::B10G10R10A2Unorm;
    case VK_FORMAT_R16G16B16A16_UNORM: return PixelFormat::R16G16B16A16Unorm;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return PixelFormat::R16G16B16A16Float;
    case VK_FORMAT_R16G16B16A16_UINT: return PixelFormat::R16G16B16A16Uint;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return PixelFormat::R32G32B32A32Float;
    case VK_FORMAT_R16G16_UINT: return PixelFormat::R16G16Uint;
    default: return PixelFormat::Unknown;
  }
}

inline auto isVKStencilFormat(PixelFormat pf) -> bool {
  return pf == PixelFormat::Stencil8;
}

inline auto getVKImageAspectMask(PixelFormat pf) -> VkImageAspectFlags {
  return isVKStencilFormat(pf) ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

inline auto getVKAttachmentLayout(PixelFormat pf) -> VkImageLayout {
  return isVKStencilFormat(pf) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}

struct VKSyncScope {
  VkPipelineStageFlags stage;
  VkAccessFlags access;
};

/// What uses an image in `layout`: the stages that have to be done with it before it leaves
/// the layout, or that wait until it is there. `sampling_stages`: the shader stages of the
/// queue that sample textures (VKHandle::sampling_stages) - a barrier may only name stages
/// its queue has, and not every queue that draws can compute.
inline auto getVKSyncScopeForLayout(VkImageLayout layout, VkImageAspectFlags aspect_mask, VkPipelineStageFlags sampling_stages)
    -> VKSyncScope {
  bool depth_stencil = (aspect_mask & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
  switch (layout) {
    case VK_IMAGE_LAYOUT_UNDEFINED:
      return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0};
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
      return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
      return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
      return {sampling_stages, VK_ACCESS_SHADER_READ_BIT};
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
      return {VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0};
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
      return {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
      return {
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    default:
      return depth_stencil
          ? VKSyncScope {
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT}
          : VKSyncScope {
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
  }
}

/// The barrier that moves `mip_count` levels of `image` from one layout to another.
inline auto toVkImageBarrier(
    VkImage image,
    VkImageAspectFlags aspect_mask,
    VkImageLayout old_layout,
    VkImageLayout new_layout,
    VkAccessFlags src_access,
    VkAccessFlags dst_access,
    uint32_t base_mip,
    uint32_t mip_count) -> VkImageMemoryBarrier {
  VkImageMemoryBarrier barrier = {};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcAccessMask = src_access;
  barrier.dstAccessMask = dst_access;
  barrier.oldLayout = old_layout;
  barrier.newLayout = new_layout;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange.aspectMask = aspect_mask;
  barrier.subresourceRange.baseMipLevel = base_mip;
  barrier.subresourceRange.levelCount = mip_count;
  barrier.subresourceRange.baseArrayLayer = 0;
  barrier.subresourceRange.layerCount = 1;
  return barrier;
}

inline auto isValidShaderCode(ByteView code) -> bool {
  return !code.empty() && code.size() % sizeof(uint32_t) == 0;
}

inline auto toVkCompareOp(CompareFunc func) -> VkCompareOp {
  switch (func) {
    case CompareFunc::Never: return VK_COMPARE_OP_NEVER;
    case CompareFunc::Less: return VK_COMPARE_OP_LESS;
    case CompareFunc::Equal: return VK_COMPARE_OP_EQUAL;
    case CompareFunc::LessEqual: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case CompareFunc::Greater: return VK_COMPARE_OP_GREATER;
    case CompareFunc::NotEqual: return VK_COMPARE_OP_NOT_EQUAL;
    case CompareFunc::GreaterEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case CompareFunc::Always: return VK_COMPARE_OP_ALWAYS;
  }
  return VK_COMPARE_OP_ALWAYS;
}

inline auto toVkStencilOp(StencilOp op) -> VkStencilOp {
  switch (op) {
    case StencilOp::Keep: return VK_STENCIL_OP_KEEP;
    case StencilOp::Zero: return VK_STENCIL_OP_ZERO;
    case StencilOp::Replace: return VK_STENCIL_OP_REPLACE;
    case StencilOp::IncrementClamp: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case StencilOp::DecrementClamp: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case StencilOp::Invert: return VK_STENCIL_OP_INVERT;
    case StencilOp::IncrementWrap: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case StencilOp::DecrementWrap: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
  }
  return VK_STENCIL_OP_KEEP;
}

inline auto toVkStencilOpState(const StencilFaceDesc& desc) -> VkStencilOpState {
  VkStencilOpState state = {};
  state.failOp = toVkStencilOp(desc.stencil_fail_op);
  state.passOp = toVkStencilOp(desc.pass_op);
  state.depthFailOp = toVkStencilOp(desc.depth_fail_op);
  state.compareOp = toVkCompareOp(desc.compare_func);
  state.compareMask = desc.read_mask;
  state.writeMask = desc.write_mask;
  state.reference = 0;
  return state;
}

inline auto toVkFilter(FilterMode mode) -> VkFilter {
  return (mode == FilterMode::Nearest) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
}

inline auto toVkSamplerMipmapMode(MipmapMode mode) -> VkSamplerMipmapMode {
  // None keeps to level 0 (see toVkSamplerCreateInfo), where both modes read the same texel;
  // it is the nearest one because integer formats, which cannot be filtered, are sampled so.
  return (mode == MipmapMode::Linear) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
}

inline auto toVkSamplerAddressMode(WrapMode mode) -> VkSamplerAddressMode {
  switch (mode) {
    case WrapMode::Repeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case WrapMode::MirrorRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case WrapMode::ClampToEdge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  }
}

/// A sampler without mipmapping (MipmapMode::None) keeps to level 0, whatever max_lod says.
inline auto toVkSamplerCreateInfo(const SamplerDesc& desc) -> VkSamplerCreateInfo {
  VkSamplerCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  info.magFilter = toVkFilter(desc.mag_filter);
  info.minFilter = toVkFilter(desc.min_filter);
  info.mipmapMode = toVkSamplerMipmapMode(desc.mipmap_mode);
  info.addressModeU = toVkSamplerAddressMode(desc.wrap_s);
  info.addressModeV = toVkSamplerAddressMode(desc.wrap_t);
  info.addressModeW = toVkSamplerAddressMode(desc.wrap_r);
  info.maxAnisotropy = 1.0f;
  info.maxLod = desc.mipmap_mode == MipmapMode::None ? 0.0f : desc.max_lod;
  info.minLod = std::min(desc.min_lod, info.maxLod); // (minLod <= maxLod is required)
  return info;
}

inline auto toVkBlendFactor(BlendFactor factor) -> VkBlendFactor {
  switch (factor) {
    case BlendFactor::Zero: return VK_BLEND_FACTOR_ZERO;
    case BlendFactor::One: return VK_BLEND_FACTOR_ONE;
    case BlendFactor::SrcColor: return VK_BLEND_FACTOR_SRC_COLOR;
    case BlendFactor::OneMinusSrcColor: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case BlendFactor::DstColor: return VK_BLEND_FACTOR_DST_COLOR;
    case BlendFactor::OneMinusDstColor: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case BlendFactor::SrcAlpha: return VK_BLEND_FACTOR_SRC_ALPHA;
    case BlendFactor::OneMinusSrcAlpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case BlendFactor::DstAlpha: return VK_BLEND_FACTOR_DST_ALPHA;
    case BlendFactor::OneMinusDstAlpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case BlendFactor::ConstantColor: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case BlendFactor::OneMinusConstantColor: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case BlendFactor::ConstantAlpha: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case BlendFactor::OneMinusConstantAlpha: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    case BlendFactor::SrcAlphaSaturate: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    // Only usable once the logical device enables VkPhysicalDeviceFeatures::dualSrcBlend
    // (VkInitInfo::enable_dual_source_blending);
    // the backend does not create the device, so it does not report the feature.
    case BlendFactor::Src1Color: return VK_BLEND_FACTOR_SRC1_COLOR;
    case BlendFactor::OneMinusSrc1Color: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case BlendFactor::Src1Alpha: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case BlendFactor::OneMinusSrc1Alpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    default: return VK_BLEND_FACTOR_ONE;
  }
}

inline auto toVkBlendOp(BlendOp op) -> VkBlendOp {
  switch (op) {
    case BlendOp::Add: return VK_BLEND_OP_ADD;
    case BlendOp::Subtract: return VK_BLEND_OP_SUBTRACT;
    case BlendOp::ReverseSubtract: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case BlendOp::Min: return VK_BLEND_OP_MIN;
    case BlendOp::Max: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
  }
}

inline auto toVkTopology(PrimitiveMode primitive_mode) -> VkPrimitiveTopology {
  if (primitive_mode == PrimitiveMode::TriangleStrip) {
    return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  }
  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

inline auto toVkLoadOp(LoadOp load_op) -> VkAttachmentLoadOp {
  switch (load_op) {
    case LoadOp::Load: return VK_ATTACHMENT_LOAD_OP_LOAD;
    case LoadOp::Clear: return VK_ATTACHMENT_LOAD_OP_CLEAR;
    case LoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    default: return VK_ATTACHMENT_LOAD_OP_LOAD;
  }
}

inline auto toVkClearColor(const Color& color) -> VkClearColorValue {
  return {{color.r, color.g, color.b, color.a}};
}

inline auto toVkVertexFormat(VertexFormat format) -> VkFormat {
  switch (format) {
    case VertexFormat::Float: return VK_FORMAT_R32_SFLOAT;
    case VertexFormat::Float2: return VK_FORMAT_R32G32_SFLOAT;
    case VertexFormat::Float3: return VK_FORMAT_R32G32B32_SFLOAT;
    case VertexFormat::Float4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case VertexFormat::Int: return VK_FORMAT_R32_SINT;
    case VertexFormat::Int2: return VK_FORMAT_R32G32_SINT;
    case VertexFormat::Int3: return VK_FORMAT_R32G32B32_SINT;
    case VertexFormat::Int4: return VK_FORMAT_R32G32B32A32_SINT;
    case VertexFormat::UInt: return VK_FORMAT_R32_UINT;
    case VertexFormat::UInt2: return VK_FORMAT_R32G32_UINT;
    case VertexFormat::UInt3: return VK_FORMAT_R32G32B32_UINT;
    case VertexFormat::UInt4: return VK_FORMAT_R32G32B32A32_UINT;
  }
  return VK_FORMAT_UNDEFINED;
}

inline auto toVkBufferUsage(uint32_t usage) -> VkBufferUsageFlags {
  VkBufferUsageFlags flags = 0;
  if (usage & RG_BUFFER_USAGE_TRANSFER_SRC) {
    flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  }
  if (usage & RG_BUFFER_USAGE_TRANSFER_DST) {
    flags |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  }
  if (usage & RG_BUFFER_USAGE_VERTEX) {
    flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
  }
  if (usage & RG_BUFFER_USAGE_INDEX) {
    flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
  }
  if (usage & RG_BUFFER_USAGE_UNIFORM) {
    flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
  }
  if (usage & RG_BUFFER_USAGE_STORAGE) {
    flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  }
  return flags;
}

/// `uniform_type`: what a uniform buffer is in the program's set, dynamic or not.
inline auto toVkDescriptorType(BindingType type, VkDescriptorType uniform_type) -> VkDescriptorType {
  switch (type) {
    case BindingType::CombinedImageSampler: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    case BindingType::UniformBuffer: return uniform_type;
    case BindingType::StorageBuffer: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  }
  return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

inline auto toVkShaderStages(ShaderVisibility visibility) -> VkShaderStageFlags {
  switch (visibility) {
    case ShaderVisibility::VERTEX: return VK_SHADER_STAGE_VERTEX_BIT;
    case ShaderVisibility::FRAGMENT: return VK_SHADER_STAGE_FRAGMENT_BIT;
    case ShaderVisibility::COMPUTE: return VK_SHADER_STAGE_COMPUTE_BIT;
    default: return VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  }
}

/// A view of all `mip_levels` levels of a 2D image.
inline auto toVkImageViewCreateInfo(VkImage image, VkFormat format, VkImageAspectFlags aspect_mask, uint32_t mip_levels)
    -> VkImageViewCreateInfo {
  VkImageViewCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  info.image = image;
  info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  info.format = format;
  info.subresourceRange.aspectMask = aspect_mask;
  info.subresourceRange.baseMipLevel = 0;
  info.subresourceRange.levelCount = mip_levels;
  info.subresourceRange.baseArrayLayer = 0;
  info.subresourceRange.layerCount = 1;
  return info;
}

// --- The state of a render pipeline --------------------------------------------------------
//
// regfx draws triangles without culling, depth or multisampling into one color attachment,
// with an optional stencil. The viewport, the scissor and the stencil reference are set
// while drawing.

inline auto toVkShaderStage(VkShaderStageFlagBits stage, VkShaderModule module, const char* entrypoint)
    -> VkPipelineShaderStageCreateInfo {
  VkPipelineShaderStageCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  info.stage = stage;
  info.module = module;
  info.pName = entrypoint;
  return info;
}

inline auto toVkInputAssemblyState(PrimitiveMode primitive_mode) -> VkPipelineInputAssemblyStateCreateInfo {
  VkPipelineInputAssemblyStateCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  info.topology = toVkTopology(primitive_mode);
  info.primitiveRestartEnable = VK_FALSE;
  return info;
}

/// One viewport and one scissor, both dynamic.
inline auto makeVkViewportState() -> VkPipelineViewportStateCreateInfo {
  VkPipelineViewportStateCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  info.viewportCount = 1;
  info.scissorCount = 1;
  return info;
}

inline auto makeVkRasterizationState() -> VkPipelineRasterizationStateCreateInfo {
  VkPipelineRasterizationStateCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  info.depthClampEnable = VK_FALSE;
  info.rasterizerDiscardEnable = VK_FALSE;
  info.polygonMode = VK_POLYGON_MODE_FILL;
  info.lineWidth = 1.0f;
  info.cullMode = VK_CULL_MODE_NONE;
  info.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  return info;
}

inline auto makeVkMultisampleState() -> VkPipelineMultisampleStateCreateInfo {
  VkPipelineMultisampleStateCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  info.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  return info;
}

inline auto toVkColorBlendAttachment(const ColorAttachmentDesc& desc) -> VkPipelineColorBlendAttachmentState {
  VkPipelineColorBlendAttachmentState state = {};
  state.blendEnable = desc.blending_enabled ? VK_TRUE : VK_FALSE;
  state.srcColorBlendFactor = toVkBlendFactor(desc.src_color_blend_factor);
  state.dstColorBlendFactor = toVkBlendFactor(desc.dst_color_blend_factor);
  state.colorBlendOp = toVkBlendOp(desc.color_blend_op);
  state.srcAlphaBlendFactor = toVkBlendFactor(desc.src_alpha_blend_factor);
  state.dstAlphaBlendFactor = toVkBlendFactor(desc.dst_alpha_blend_factor);
  state.alphaBlendOp = toVkBlendOp(desc.alpha_blend_op);
  state.colorWriteMask = desc.write_enabled ? VK_COLOR_COMPONENT_R_BIT |
                                                 VK_COLOR_COMPONENT_G_BIT |
                                                 VK_COLOR_COMPONENT_B_BIT |
                                                 VK_COLOR_COMPONENT_A_BIT
                                           : 0;
  return state;
}

/// No depth test. The stencil test is on if the description asks for it and there is a
/// stencil attachment to test.
inline auto toVkDepthStencilState(const StencilAttachmentDesc& desc) -> VkPipelineDepthStencilStateCreateInfo {
  VkPipelineDepthStencilStateCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  info.depthTestEnable = VK_FALSE;
  info.depthWriteEnable = VK_FALSE;
  info.depthCompareOp = VK_COMPARE_OP_ALWAYS;
  info.stencilTestEnable = desc.enabled && isVKStencilFormat(desc.pixel_format) ? VK_TRUE : VK_FALSE;
  info.front = toVkStencilOpState(desc.front);
  info.back = toVkStencilOpState(desc.back);
  return info;
}

/// What a texture of `desc` is as an image: every one may be copied from and into.
inline auto toVkImageCreateInfo(const TextureDesc& desc) -> VkImageCreateInfo {
  VkImageCreateInfo info = {};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = toVkFormat(desc.pixel_format);
  info.extent.width = desc.size.width;
  info.extent.height = desc.size.height;
  info.extent.depth = 1;
  info.mipLevels = desc.mip_levels;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (desc.usage & RG_TEXTURE_USAGE_SHADER_READ) {
    info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
  }
  if (desc.usage & RG_TEXTURE_USAGE_RENDER_TARGET) {
    info.usage |= isVKStencilFormat(desc.pixel_format) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  }
  return info;
}

} // namespace regfx
