// The barriers the Vulkan backend records, when it destroys what was let go and what it does
// when the device is lost, on a recording dispatch table, without a GPU.
#include <vk/command_buffer.hpp>
#include <cstdio>
#include <vector>

using namespace regfx;
namespace {
unsigned failures = 0;

void fail(const char* what) {
  std::fprintf(stderr, "%s\n", what);
  ++failures;
}

// --- What the fake device was asked to do ---------------------------------------------------

struct Barrier {
  VkImage image;
  VkImageLayout from, to;
  uint32_t base_mip, mip_count;
};
std::vector<Barrier> barriers;
VkPipelineStageFlags barrier_stages = 0; // every stage a barrier named, on either side
unsigned copies = 0, blits = 0;
unsigned views_destroyed = 0, buffers_destroyed = 0;
unsigned samplers_destroyed = 0, pipelines_destroyed = 0, layouts_destroyed = 0;
unsigned batches = 0;       // command buffers given to the queue
unsigned fence_batches = 0; // empty batches that only carry a fence
bool fence_signaled = false;
VkResult submit_result = VK_SUCCESS; // what the queue answers to a command buffer

VKAPI_ATTR void VKAPI_CALL pipelineBarrier(VkCommandBuffer, VkPipelineStageFlags src_stages, VkPipelineStageFlags dst_stages,
                                         VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*,
                                         uint32_t count, const VkImageMemoryBarrier* b) {
  barrier_stages |= src_stages | dst_stages;
  for (uint32_t i = 0; i < count; ++i) {
    barriers.push_back({b[i].image, b[i].oldLayout, b[i].newLayout, b[i].subresourceRange.baseMipLevel, b[i].subresourceRange.levelCount});
  }
}
VKAPI_ATTR void VKAPI_CALL copyBufferToImage(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout layout, uint32_t, const VkBufferImageCopy*) {
  if (layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
    fail("a copy into an image that is not ready to be written");
  }
  ++copies;
}
VKAPI_ATTR void VKAPI_CALL blitImage(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, uint32_t, const VkImageBlit*, VkFilter) {
  ++blits;
}
VKAPI_ATTR void VKAPI_CALL beginRendering(VkCommandBuffer, const VkRenderingInfo*) {}
VKAPI_ATTR void VKAPI_CALL endRendering(VkCommandBuffer) {}
VKAPI_ATTR VkResult VKAPI_CALL beginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL resetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags) { return VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL destroyImageView(VkDevice, VkImageView, const VkAllocationCallbacks*) { ++views_destroyed; }
VKAPI_ATTR void VKAPI_CALL destroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*) { ++buffers_destroyed; }
VKAPI_ATTR void VKAPI_CALL destroyImage(VkDevice, VkImage, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL destroySampler(VkDevice, VkSampler, const VkAllocationCallbacks*) { ++samplers_destroyed; }
VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice, VkPipeline, const VkAllocationCallbacks*) { ++pipelines_destroyed; }
VKAPI_ATTR void VKAPI_CALL destroyPipelineLayout(VkDevice, VkPipelineLayout, const VkAllocationCallbacks*) { ++layouts_destroyed; }
VKAPI_ATTR void VKAPI_CALL destroyShaderModule(VkDevice, VkShaderModule, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL destroySetLayout(VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL queueSubmit(VkQueue, uint32_t count, const VkSubmitInfo*, VkFence fence) {
  if (count != 0 && submit_result != VK_SUCCESS) return submit_result;
  if (fence != VK_NULL_HANDLE) {
    fence_signaled = false;
  }
  if (count == 0) {
    ++fence_batches;
  } else {
    ++batches;
  }
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL queueWaitIdle(VkQueue) {
  fence_signaled = true;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL createFence(VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence* fence) {
  *fence = reinterpret_cast<VkFence>(uintptr_t(77));
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroyFence(VkDevice, VkFence, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL getFenceStatus(VkDevice, VkFence) { return fence_signaled ? VK_SUCCESS : VK_NOT_READY; }
VKAPI_ATTR VkResult VKAPI_CALL resetFences(VkDevice, uint32_t, const VkFence*) { return VK_SUCCESS; }

auto makeHandle() -> std::shared_ptr<VKHandle> {
  auto handle = std::make_shared<VKHandle>();
  handle->dynamic_rendering_supported = true;
  handle->vk.vkCmdPipelineBarrier = pipelineBarrier;
  handle->vk.vkCmdCopyBufferToImage = copyBufferToImage;
  handle->vk.vkCmdBlitImage = blitImage;
  handle->format_caps.fill(VKHandle::FORMAT_BLIT | VKHandle::FORMAT_FILTER_LINEAR);
  handle->vk.vkCmdBeginRendering = beginRendering;
  handle->vk.vkCmdEndRendering = endRendering;
  handle->vk.vkBeginCommandBuffer = beginCommandBuffer;
  handle->vk.vkResetCommandBuffer = resetCommandBuffer;
  handle->vk.vkDestroyImageView = destroyImageView;
  handle->vk.vkDestroyBuffer = destroyBuffer;
  handle->vk.vkDestroyImage = destroyImage;
  handle->vk.vkDestroySampler = destroySampler;
  handle->vk.vkDestroyPipeline = destroyPipeline;
  handle->vk.vkDestroyPipelineLayout = destroyPipelineLayout;
  handle->vk.vkDestroyShaderModule = destroyShaderModule;
  handle->vk.vkDestroyDescriptorSetLayout = destroySetLayout;
  handle->vk.vkQueueSubmit = queueSubmit;
  handle->vk.vkQueueWaitIdle = queueWaitIdle;
  handle->vk.vkCreateFence = createFence;
  handle->vk.vkDestroyFence = destroyFence;
  handle->vk.vkGetFenceStatus = getFenceStatus;
  handle->vk.vkResetFences = resetFences;
  handle->retired.setQueue(reinterpret_cast<VkQueue>(uintptr_t(1)));
  return handle;
}

auto makeTexture(const std::shared_ptr<VKHandle>& handle, uintptr_t id, PixelFormat format, uint32_t usage, uint32_t mip_levels = 1)
    -> Arc<VKTexture> {
  auto texture = NewResource<VKTexture>();
  texture->handle = handle;
  texture->image = reinterpret_cast<VkImage>(id);
  texture->view = reinterpret_cast<VkImageView>(id);
  texture->desc.size = {64, 64};
  texture->desc.pixel_format = format;
  texture->desc.usage = usage;
  texture->desc.mip_levels = mip_levels;
  return texture;
}

/// The barriers recorded for `texture` since `first`, as "from>to" layout pairs.
auto barriersOf(const Arc<VKTexture>& texture, size_t first = 0) -> std::vector<Barrier> {
  std::vector<Barrier> out;
  for (size_t i = first; i < barriers.size(); ++i) {
    if (barriers[i].image == texture->image) {
      out.push_back(barriers[i]);
    }
  }
  return out;
}

auto is(const Barrier& b, VkImageLayout from, VkImageLayout to) -> bool {
  return b.from == from && b.to == to;
}

constexpr VkImageLayout UNDEFINED = VK_IMAGE_LAYOUT_UNDEFINED;
constexpr VkImageLayout WRITTEN = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
constexpr VkImageLayout READ = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr VkImageLayout SAMPLED = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr VkImageLayout COLOR = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout STENCIL = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

// --- Barriers -------------------------------------------------------------------------------

void testUploads(const std::shared_ptr<VKHandle>& handle) {
  VKCommandBuffer command;
  command.handle = handle;
  auto staging = NewResource<VKBuffer>();
  auto atlas = makeTexture(handle, 10, PixelFormat::R8Unorm, RG_TEXTURE_USAGE_SHADER_READ);
  auto image = makeTexture(handle, 11, PixelFormat::R8G8B8A8Unorm, RG_TEXTURE_USAGE_SHADER_READ);

  // Several regions of one texture and one of another, in one pass: each texture is made
  // ready to be written once and left to be sampled once, however many copies go into it.
  barriers.clear();
  copies = 0;
  BlitPassEncoder* blit = command.beginBlitPass();
  blit->copyBufferToTexture({staging, {0, 16}}, atlas, 0, 0, {4, 4});
  blit->copyBufferToTexture({staging, {16, 16}}, atlas, 8, 0, {4, 4});
  blit->copyBufferToTexture({staging, {32, 16}}, atlas, 0, 8, {4, 4});
  blit->copyBufferToTexture({staging, {48, 64}}, image, 0, 0, {4, 4});
  if (barriers.size() != 2) {
    fail("copies into a texture that is being written recorded barriers of their own");
  }
  command.endBlitPass(blit);
  const auto of_atlas = barriersOf(atlas);
  const auto of_image = barriersOf(image);
  if (copies != 4 || of_atlas.size() != 2 || of_image.size() != 2 || !is(of_atlas[0], UNDEFINED, WRITTEN) ||
      !is(of_atlas[1], WRITTEN, SAMPLED) || !is(of_image[1], WRITTEN, SAMPLED)) {
    fail("an upload pass did not record one barrier before and one after the copies of each texture");
  }
  if (atlas->layout != SAMPLED || image->layout != SAMPLED) {
    fail("a texture was not left to be sampled when its upload pass ended");
  }

  // The next pass starts from a sampled texture, and finds nothing left over from the last.
  barriers.clear();
  blit = command.beginBlitPass();
  blit->copyBufferToTexture({staging, {0, 16}}, atlas, 0, 0, {4, 4});
  command.endBlitPass(blit);
  if (barriers.size() != 2 || !is(barriers[0], SAMPLED, WRITTEN) || !is(barriers[1], WRITTEN, SAMPLED)) {
    fail("an upload into a sampled texture was not a barrier there and one back");
  }
}

void testMipmaps(const std::shared_ptr<VKHandle>& handle) {
  VKCommandBuffer command;
  command.handle = handle;
  auto staging = NewResource<VKBuffer>();
  const uint32_t levels = 5;
  auto image = makeTexture(handle, 20, PixelFormat::R8G8B8A8Unorm, RG_TEXTURE_USAGE_SHADER_READ, levels);

  barriers.clear();
  blits = 0;
  BlitPassEncoder* blit = command.beginBlitPass();
  blit->copyBufferToTexture({staging, {0, 64}}, image, 0, 0, {4, 4});
  const size_t after_upload = barriers.size();
  blit->generateMipmap(image);
  command.endBlitPass(blit);

  // A barrier per level and two for the whole chain: the first level is read, the others
  // are made ready to be written together, each becomes readable after it was written, and
  // all are left to be sampled.
  const size_t for_mips = barriers.size() - after_upload;
  if (blits != levels - 1 || for_mips != levels + 2) {
    std::fprintf(stderr, "mipmaps of %u levels: %u blits, %zu barriers\n", levels, blits, for_mips);
    fail("a mip chain was not generated with a barrier per level");
  }
  if (!is(barriers[after_upload], WRITTEN, READ) || barriers[after_upload].mip_count != 1 ||
      !is(barriers[after_upload + 1], UNDEFINED, WRITTEN) || barriers[after_upload + 1].base_mip != 1 ||
      barriers[after_upload + 1].mip_count != levels - 1) {
    fail("the levels of a mip chain were not made ready together");
  }
  // Every level ends up sampled, exactly once.
  std::vector<unsigned> sampled(levels, 0);
  for (size_t i = after_upload; i < barriers.size(); ++i) {
    if (barriers[i].to != SAMPLED) continue;
    for (uint32_t level = barriers[i].base_mip; level < barriers[i].base_mip + barriers[i].mip_count; ++level) {
      sampled[level]++;
    }
  }
  for (unsigned count : sampled) {
    if (count != 1) {
      fail("a level of a mip chain was not left to be sampled exactly once");
    }
  }
  if (image->layout != SAMPLED) {
    fail("a texture was not left to be sampled after its mips were generated");
  }
}

void testRenderPasses(const std::shared_ptr<VKHandle>& handle) {
  VKCommandBuffer command;
  command.handle = handle;
  auto color = makeTexture(handle, 30, PixelFormat::R8G8B8A8Unorm, RG_TEXTURE_USAGE_SHADER_READ | RG_TEXTURE_USAGE_RENDER_TARGET);
  auto stencil = makeTexture(handle, 31, PixelFormat::Stencil8, RG_TEXTURE_USAGE_RENDER_TARGET);
  RenderPassDesc desc;
  desc.color_attachment.texture = color;
  desc.stencil_attachment.texture = stencil;

  barriers.clear();
  command.endRenderPass(command.beginRenderPass(desc));
  auto of_color = barriersOf(color);
  auto of_stencil = barriersOf(stencil);
  if (of_color.size() != 2 || !is(of_color[0], UNDEFINED, COLOR) || !is(of_color[1], COLOR, SAMPLED) || of_stencil.size() != 1 ||
      !is(of_stencil[0], UNDEFINED, STENCIL)) {
    fail("the first pass into its targets did not move each of them once in and the color one out");
  }

  // The second pass: the stencil attachment is where it was left, so nothing is recorded
  // for it; the color one comes back from being sampled.
  const size_t first = barriers.size();
  command.endRenderPass(command.beginRenderPass(desc));
  of_color = barriersOf(color, first);
  if (!barriersOf(stencil, first).empty()) {
    fail("a stencil attachment that stays an attachment got a barrier at every pass");
  }
  if (of_color.size() != 2 || !is(of_color[0], SAMPLED, COLOR) || !is(of_color[1], COLOR, SAMPLED)) {
    fail("a color target that is sampled between passes was not moved there and back");
  }
}

// --- A queue that cannot compute ------------------------------------------------------------

void testStages() {
  const uint32_t usage = RG_TEXTURE_USAGE_SHADER_READ | RG_TEXTURE_USAGE_RENDER_TARGET;
  const auto drawAndSample = [&](const std::shared_ptr<VKHandle>& handle) {
    VKCommandBuffer command;
    command.handle = handle;
    auto staging = NewResource<VKBuffer>();
    auto color = makeTexture(handle, 80, PixelFormat::R8G8B8A8Unorm, usage, 3);
    RenderPassDesc desc;
    desc.color_attachment.texture = color;
    barrier_stages = 0;
    // Into and out of every layout a texture rests in: drawn, sampled, written, read.
    command.endRenderPass(command.beginRenderPass(desc));
    command.endRenderPass(command.beginRenderPass(desc));
    BlitPassEncoder* blit = command.beginBlitPass();
    blit->copyBufferToTexture({staging, {0, 64}}, color, 0, 0, {4, 4});
    blit->generateMipmap(color);
    command.endBlitPass(blit);
    blit = command.beginBlitPass();
    blit->copyBufferToTexture({staging, {0, 64}}, color, 0, 0, {4, 4});
    command.endBlitPass(blit);
  };

  // The queue only draws: no barrier may name the compute stage, which it does not have,
  // and there are no compute passes.
  auto graphics_only = makeHandle();
  drawAndSample(graphics_only);
  if (barrier_stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) {
    fail("a barrier named the compute stage on a queue that cannot compute");
  }
  if (!(barrier_stages & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)) {
    fail("no barrier waited for the fragment stage that samples a texture");
  }
  {
    VKCommandBuffer command;
    command.handle = graphics_only;
    if (command.beginComputePass() != nullptr) {
      fail("a compute pass was begun on a queue that cannot compute");
    }
  }

  // The queue computes too: a compute shader may sample a texture, so barriers wait for it.
  auto with_compute = makeHandle();
  with_compute->compute_supported = true;
  with_compute->sampling_stages |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  drawAndSample(with_compute);
  if (!(barrier_stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)) {
    fail("no barrier waited for the compute stage of a queue that computes");
  }
}

// --- What was let go ------------------------------------------------------------------------

void testLifetime(const std::shared_ptr<VKHandle>& handle) {
  const uint32_t sampled = RG_TEXTURE_USAGE_SHADER_READ;
  VKRetireQueue& queue = handle->retired;
  VKCommandBuffer frame_a;
  frame_a.handle = handle;
  VKCommandBuffer frame_b;
  frame_b.handle = handle;

  // Nothing is recorded and nothing is on the queue: there is nothing to wait for.
  views_destroyed = 0;
  buffers_destroyed = 0;
  makeTexture(handle, 40, PixelFormat::R8Unorm, sampled);
  {
    auto buffer = NewResource<VKBuffer>();
    buffer->handle = handle;
    buffer->buffer = reinterpret_cast<VkBuffer>(uintptr_t(41));
  }
  if (views_destroyed != 1 || buffers_destroyed != 1) {
    fail("an object let go while the device is idle was not destroyed at once");
  }

  // A command buffer is being recorded: what is let go now may have been drawn with into
  // it, so it stays until that command buffer has run.
  views_destroyed = 0;
  frame_a.begin();
  makeTexture(handle, 42, PixelFormat::R8Unorm, sampled);
  if (views_destroyed != 0) {
    fail("a texture let go while a command buffer is recorded was destroyed before it was submitted");
  }
  queue.submit(frame_a.cmd_buffer, frame_a.record_serial, VK_NULL_HANDLE);
  if (views_destroyed != 0 || frame_a.record_serial != 0) {
    fail("a texture was destroyed as soon as the command buffer that may draw with it was submitted");
  }
  // The caller gave no fence, so the batch went with one of the queue's own: the texture
  // goes when that has signaled.
  queue.collect();
  if (views_destroyed != 0) {
    fail("a texture was destroyed before the fence behind its command buffer signaled");
  }
  fence_signaled = true;
  queue.collect();
  if (views_destroyed != 1) {
    fail("a texture was not destroyed when the fence behind its command buffer had signaled");
  }

  // Two command buffers are recorded at once. What goes while both are open waits for both,
  // whichever is submitted first.
  views_destroyed = 0;
  frame_a.begin();
  makeTexture(handle, 43, PixelFormat::R8Unorm, sampled);
  frame_b.begin();
  makeTexture(handle, 44, PixelFormat::R8Unorm, sampled);
  queue.submit(frame_b.cmd_buffer, frame_b.record_serial, VK_NULL_HANDLE);
  queue.waitIdle();
  if (views_destroyed != 0) {
    fail("a texture was destroyed while a command buffer recorded before it went is not submitted");
  }
  queue.submit(frame_a.cmd_buffer, frame_a.record_serial, VK_NULL_HANDLE);
  queue.waitIdle();
  if (views_destroyed != 2) {
    fail("textures were not destroyed once every command buffer that may draw with them had run");
  }

  // Samplers, pipelines and the layouts of programs are drawn with like textures are: what
  // is let go while a command buffer is recorded stays until that one has run.
  samplers_destroyed = pipelines_destroyed = layouts_destroyed = 0;
  frame_a.begin();
  {
    auto sampler = NewResource<VKSampler>();
    sampler->handle = handle;
    sampler->sampler = reinterpret_cast<VkSampler>(uintptr_t(50));
    auto program = NewResource<VKRenderProgram>();
    program->handle = handle;
    program->layout = reinterpret_cast<VkPipelineLayout>(uintptr_t(51));
    auto pipeline = NewResource<VKRenderPipeline>();
    pipeline->handle = handle;
    pipeline->program = program;
    pipeline->pipeline = reinterpret_cast<VkPipeline>(uintptr_t(52));
  }
  if (samplers_destroyed != 0 || pipelines_destroyed != 0 || layouts_destroyed != 0) {
    fail("a sampler, a pipeline or its layout was destroyed while a command buffer that may use it is recorded");
  }
  queue.submit(frame_a.cmd_buffer, frame_a.record_serial, VK_NULL_HANDLE);
  if (samplers_destroyed != 0 || pipelines_destroyed != 0 || layouts_destroyed != 0) {
    fail("a sampler, a pipeline or its layout was destroyed before the command buffer that may use it had run");
  }
  queue.waitIdle();
  if (samplers_destroyed != 1 || pipelines_destroyed != 1 || layouts_destroyed != 1) {
    fail("a sampler, a pipeline or its layout was not destroyed once the queue was done with it");
  }

  // A recording that is thrown away holds nothing back.
  views_destroyed = 0;
  frame_a.begin();
  makeTexture(handle, 45, PixelFormat::R8Unorm, sampled);
  frame_a.reset();
  if (views_destroyed != 1 || frame_a.record_serial != 0) {
    fail("a texture stayed held for a command buffer that was reset without being submitted");
  }

  // A swapchain image's view cannot wait: the swapchain may go right after it.
  views_destroyed = 0;
  frame_a.begin();
  queue.submit(frame_a.cmd_buffer, frame_a.record_serial, VK_NULL_HANDLE);
  {
    auto surface = makeTexture(handle, 46, PixelFormat::B8G8R8A8Unorm, RG_TEXTURE_USAGE_RENDER_TARGET);
    surface->is_swapchain_image = true;
  }
  if (views_destroyed != 1) {
    fail("the view of a swapchain image was not destroyed before its texture was gone");
  }

  // The device goes away: everything goes, held or not.
  views_destroyed = 0;
  frame_a.begin();
  makeTexture(handle, 47, PixelFormat::R8Unorm, sampled);
  queue.close();
  if (views_destroyed != 1 || handle->alive) {
    fail("closing the queue left something behind");
  }
  views_destroyed = 0;
  makeTexture(handle, 48, PixelFormat::R8Unorm, sampled);
  if (views_destroyed != 1) {
    fail("a texture let go after the device was not destroyed at once");
  }
}
// --- Whose fence the retired wait for ---------------------------------------------------------

void testFences() {
  auto handle = makeHandle();
  const uint32_t sampled = RG_TEXTURE_USAGE_SHADER_READ;
  VKRetireQueue& queue = handle->retired;
  VKCommandBuffer frame;
  frame.handle = handle;
  auto fence = NewResource<VKFence>();
  fence->handle = handle;
  fence->fence = reinterpret_cast<VkFence>(uintptr_t(9));

  // A frame is on the queue, so what is let go has something to wait for.
  frame.begin();
  queue.submit(frame.cmd_buffer, frame.record_serial, VK_NULL_HANDLE);
  views_destroyed = 0;
  makeTexture(handle, 70, PixelFormat::R8Unorm, sampled);
  if (views_destroyed != 0) {
    fail("a texture did not wait for the frame on the queue");
  }

  // The next frame comes with the caller's fence: the texture waits for that one.
  frame.begin();
  queue.submit(frame.cmd_buffer, frame.record_serial, fence->fence, fence);
  fence->submitted = true;
  queue.collect();
  if (views_destroyed != 0) {
    fail("a texture was destroyed before the fence of the frame after it signaled");
  }
  fence_signaled = true;
  queue.collect();
  if (views_destroyed != 1) {
    fail("a texture was not destroyed when the caller's fence had signaled");
  }
  fence->reset();

  // The caller may find its fence signaled and reset it before the queue looks at it again:
  // what waited for it goes then, not never.
  frame.begin();
  queue.submit(frame.cmd_buffer, frame.record_serial, VK_NULL_HANDLE);
  views_destroyed = 0;
  makeTexture(handle, 71, PixelFormat::R8Unorm, sampled);
  frame.begin();
  queue.submit(frame.cmd_buffer, frame.record_serial, fence->fence, fence);
  fence->submitted = true;
  if (views_destroyed != 0) {
    fail("a texture was destroyed before the fence of the frame after it signaled");
  }
  fence_signaled = true;
  fence->reset();
  if (views_destroyed != 1 || fence->submitted) {
    fail("what waited for a fence stayed when its owner reset it");
  }

  // The last frame of an application that then stops drawing: nothing waited when it was
  // submitted, but its fence tells when it has run. What is let go while it runs waits; what
  // is let go afterwards goes at once, with no further submit to carry a fence.
  fence_signaled = false;
  frame.begin();
  queue.submit(frame.cmd_buffer, frame.record_serial, fence->fence, fence);
  fence->submitted = true;
  views_destroyed = 0;
  makeTexture(handle, 72, PixelFormat::R8Unorm, sampled);
  if (views_destroyed != 0) {
    fail("a texture did not wait for the last frame on the queue");
  }
  fence_signaled = true;
  makeTexture(handle, 73, PixelFormat::R8Unorm, sampled);
  if (views_destroyed != 2) {
    fail("textures let go after the last frame had run stayed until a submit that never comes");
  }
}

// --- A lost device --------------------------------------------------------------------------

void testDeviceLost() {
  auto handle = makeHandle();
  unsigned reports = 0;
  handle->error_callback = {&reports, [](void* context, std::string_view) { ++*static_cast<unsigned*>(context); }};
  VKRetireQueue& queue = handle->retired;
  VKCommandBuffer frame;
  frame.handle = handle;
  auto fence = NewResource<VKFence>();
  fence->handle = handle;
  fence->fence = reinterpret_cast<VkFence>(uintptr_t(5));

  // A frame is on the queue; a texture let go now waits behind a fence.
  fence_signaled = false;
  frame.begin();
  queue.submit(frame.cmd_buffer, frame.record_serial, VK_NULL_HANDLE);
  views_destroyed = 0;
  makeTexture(handle, 60, PixelFormat::R8Unorm, RG_TEXTURE_USAGE_SHADER_READ);
  if (views_destroyed != 0 || handle->lost) {
    fail("a texture did not wait for the frame on the queue");
  }

  // The next submit finds the device lost. It is told once.
  const unsigned batches_before = batches;
  submit_result = VK_ERROR_DEVICE_LOST;
  frame.begin();
  const VkResult result = queue.submit(frame.cmd_buffer, frame.record_serial, fence->fence);
  handle->check(result, "vkQueueSubmit");
  if (result != VK_ERROR_DEVICE_LOST || !handle->lost || reports != 1) {
    fail("a lost device was not noticed and told exactly once");
  }

  // Nothing runs on it any more, so nothing waits: a submitted fence counts as signaled,
  // and what was behind a fence that will never signal goes.
  fence->submitted = true;
  if (!fence->isSignaled()) {
    fail("a fence of a lost device does not count as signaled");
  }
  queue.collect();
  if (views_destroyed != 1) {
    fail("what waited for a lost device stayed behind a fence that never signals");
  }
  makeTexture(handle, 61, PixelFormat::R8Unorm, RG_TEXTURE_USAGE_SHADER_READ);
  if (views_destroyed != 2) {
    fail("a texture let go on a lost device was not destroyed at once");
  }

  // And it is given nothing more, whatever it would answer.
  submit_result = VK_SUCCESS;
  frame.begin();
  if (queue.submit(frame.cmd_buffer, frame.record_serial, VK_NULL_HANDLE) != VK_ERROR_DEVICE_LOST || batches != batches_before ||
      reports != 1) {
    fail("a command buffer was given to a lost device, or its loss was told again");
  }
}
}

int main() {
  auto handle = makeHandle();
  testUploads(handle);
  testMipmaps(handle);
  testRenderPasses(handle);
  testStages();
  testLifetime(handle);
  testFences();
  testDeviceLost();
  if (fence_batches != 0) {
    fail("a batch without a command buffer was put on the queue only to carry a fence");
  }
  std::printf("Vulkan barriers, lifetimes and device loss: %u failures\n", failures);
  return failures ? 1 : 0;
}
