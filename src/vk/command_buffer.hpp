#pragma once

// A command buffer, its descriptor sets and the encoders of its passes.

#include "resources.hpp"

#include <bit>
#include <span>
#include <utility>

namespace regfx {

class VKRenderPassEncoder;
class VKBlitPassEncoder;
class VKComputePassEncoder;

class VKCommandBuffer : public CommandBuffer {
public:
  BlockAllocator allocator;
  std::shared_ptr<VKHandle> handle;
  VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
  /// Pools made when a frame needed more descriptors than `descriptor_pool` holds, and how
  /// many of them the frame being recorded has moved on to. They are kept: a frame like the
  /// last one finds them there.
  std::vector<VkDescriptorPool> overflow_pools;
  size_t overflow_used = 0;
  /// Sets are taken from the pool a block at a time: one call into the driver per block of
  /// a layout instead of one per set. The blocks of a layout grow from FIRST_BLOCK_SETS to
  /// SETS_PER_BLOCK: a program a frame draws with once or twice does not take 32 sets out of
  /// a pool that holds a few hundred.
  static constexpr uint32_t FIRST_BLOCK_SETS = 4;
  static constexpr uint32_t SETS_PER_BLOCK = 32;
  struct SetList {
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> sets;
    size_t used = 0;
    /// Kept sets whose objects are gone: `free` ones are written again before a new block is
    /// taken, `released` ones become free at reset().
    std::vector<VkDescriptorSet> free;
    std::vector<VkDescriptorSet> released;
  };
  /// Sets that are written anew for every use (compute dispatches): reset() makes all of
  /// them free again without touching the pools.
  std::vector<SetList> transient_sets;
  /// Sets of draws. They are kept across frames and found by what they hold: a draw whose
  /// textures and uniform buffers were drawn with before - earlier in the frame or in an
  /// earlier one - binds the set made then, and nothing is written. A key is the layout
  /// followed by the descriptors, as VKRenderPassEncoder::draw() lays them out.
  std::vector<SetList> kept_sets;
  struct CachedSet {
    uint64_t hash = 0;
    uint32_t key_first = 0; // into set_keys
    uint32_t key_count = 0;
    VkDescriptorSet set = VK_NULL_HANDLE;
  };
  /// More sets than this are not kept: uniform pages rotate between frames, and a set of a
  /// page that left the rotation is never asked for again.
  static constexpr size_t MAX_KEPT_SETS = 32768;
  uint64_t set_epoch = 0;  // VKDestroyedLog::epoch the kept sets were last checked against
  bool sets_stale = false; // lists of sets were dropped; the pools still hold them
  std::vector<uint64_t> destroyed_scratch;
  std::vector<uint64_t> set_keys;
  std::vector<CachedSet> cached_sets;
  std::vector<uint32_t> set_table; // open addressing: index into cached_sets + 1, 0 if free
  VkCommandPool command_pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd_buffer = VK_NULL_HANDLE;
  /// What VKRetireQueue knows this recording by, from begin() until it is submitted or reset:
  /// what is let go meanwhile is kept until then. 0 when nothing is being recorded.
  uint64_t record_serial = 0;
  /// vkBeginCommandBuffer succeeded for the recording at hand.
  bool begun = true;
  std::vector<UniquePtr<VKRenderPassEncoder>> render_pass_pool;
  std::vector<UniquePtr<VKBlitPassEncoder>> blit_pass_pool;
  std::vector<UniquePtr<VKComputePassEncoder>> compute_pass_pool;
#if defined(REGFX_ENABLE_GPU_TRACE)
  /// GPU trace (see VKGpuTrace): null unless it is on. One timestamp per mark, read back
  /// when the buffer is next reset or begun.
  VKGpuTrace* trace = nullptr;
  VkQueryPool trace_pool = VK_NULL_HANDLE;
  std::vector<VKGpuTrace::Span> trace_spans;
  bool trace_written = false; // the last recording ended with its closing mark
  std::string trace_pass;      // the key of the render pass being recorded
#endif

public:
  explicit VKCommandBuffer()
      : allocator(&heapAlloc()) {}
  ~VKCommandBuffer() override {
    if (!handle) return;
    handle->retired.endRecording(record_serial);
    // The batch it was last submitted with may still be running (a command buffer dropped
    // right after its submit): its pools wait for the queue like every other object does.
    const auto retire = [&](VKRetired&& object) { handle->retired.retire(std::move(object)); };
    if (descriptor_pool) {
      VKRetired object;
      object.descriptor_pool = descriptor_pool;
      retire(std::move(object));
    }
    for (VkDescriptorPool pool : overflow_pools) {
      if (!pool) continue;
      VKRetired object;
      object.descriptor_pool = pool;
      retire(std::move(object));
    }
#if defined(REGFX_ENABLE_GPU_TRACE)
    if (trace_pool) {
      VKRetired object;
      object.query_pool = trace_pool;
      retire(std::move(object));
    }
#endif
    if (command_pool) {
      VKRetired object;
      object.command_pool = command_pool;
      retire(std::move(object));
    }
  }

  void begin() final {
    handle->retired.endRecording(record_serial);
    record_serial = handle->retired.beginRecording();

    VkCommandBufferBeginInfo begin_info = {};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

#if defined(REGFX_ENABLE_GPU_TRACE)
    traceCollect(); // (begun again without a reset: read now, if the GPU has run it)
#endif
    // (If it fails, nothing is being recorded: Queue::submit drops the batch.)
    begun = handle->check(handle->vk.vkBeginCommandBuffer(cmd_buffer, &begin_info), "vkBeginCommandBuffer");
#if defined(REGFX_ENABLE_GPU_TRACE)
    if (trace) {
      handle->vk.vkCmdResetQueryPool(cmd_buffer, trace_pool, 0, VKGpuTrace::MAX_MARKS);
      traceMark("(between passes)");
    }
#endif
  }

  void end() final {
#if defined(REGFX_ENABLE_GPU_TRACE)
    traceEnd();
#endif
    handle->check(handle->vk.vkEndCommandBuffer(cmd_buffer), "vkEndCommandBuffer");
  }

#if defined(REGFX_ENABLE_GPU_TRACE)
  /// Ends the span being timed and starts `key`. Outside a render pass only.
  void traceMark(std::string key, uint64_t area_pixels = 0, uint64_t target_pixels = 0) {
    if (!trace || trace_spans.size() + 1 >= VKGpuTrace::MAX_MARKS) return;
    if (!trace_spans.empty() && trace_spans.back().key == key && area_pixels == 0) return;
    handle->vk.vkCmdWriteTimestamp(cmd_buffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, trace_pool,
                                   static_cast<uint32_t>(trace_spans.size()));
    VKGpuTrace::Span& span = trace_spans.emplace_back();
    span.key = std::move(key);
    span.area_pixels = area_pixels;
    span.target_pixels = target_pixels;
  }

  /// A draw of the span being timed, with the program of `label`.
  void traceDraw(const std::string& label, uint32_t instances) {
    if (!trace || trace_spans.empty()) return;
    VKGpuTrace::Span& span = trace_spans.back();
    span.draws++;
    span.instances += instances;
    for (auto& [program, draws] : span.programs) {
      if (program == label) {
        draws++;
        return;
      }
    }
    span.programs.emplace_back(label, 1u);
  }

  void traceEnd() {
    if (!trace || trace_spans.empty()) return;
    handle->vk.vkCmdWriteTimestamp(cmd_buffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, trace_pool,
                                   static_cast<uint32_t>(trace_spans.size()));
    trace_written = true;
  }

  /// What the last run of the buffer took, before it is recorded into again. Nothing if the
  /// GPU has not run it (it was reset unsubmitted): the results are not ready then.
  void traceCollect() {
    if (!trace) return;
    if (trace_written && !trace_spans.empty()) {
      std::vector<uint64_t> ticks(trace_spans.size() + 1);
      const VkResult result = handle->vk.vkGetQueryPoolResults(
          handle->device, trace_pool, 0, static_cast<uint32_t>(ticks.size()), ticks.size() * sizeof(uint64_t),
          ticks.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
      if (result == VK_SUCCESS) {
        trace->collect(trace_spans, ticks.data());
      }
    }
    trace_written = false;
    trace_spans.clear();
  }
#endif

  void forgetKeptSets() {
    set_keys.clear();
    cached_sets.clear();
    std::fill(set_table.begin(), set_table.end(), 0u);
  }

  /// Puts every kept set into a table of `size` slots (a power of two).
  void rebuildSetTable(size_t size) {
    set_table.assign(size, 0u);
    const size_t mask = set_table.size() - 1;
    for (size_t i = 0; i < cached_sets.size(); ++i) {
      size_t slot = cached_sets[i].hash & mask;
      while (set_table[slot] != 0) {
        slot = (slot + 1) & mask;
      }
      set_table[slot] = static_cast<uint32_t>(i + 1);
    }
  }

  /// Nothing made before is handed out again: what was destroyed is not known, or a layout
  /// is among it. What was recorded keeps its sets until reset(), which empties the pools.
  void dropAllSets();

  /// Forgets the kept sets that name one of `destroyed` (sorted). They are written again
  /// from reset() on; until then what was recorded may still be bound to them.
  void dropSetsNaming(std::span<const uint64_t> destroyed);

  /// Catches up with what was destroyed since the last look (VKDestroyedLog): a
  /// handle in a key, or the layout a list of sets was made for, may by now be another
  /// object's. Before any set is looked up or handed out.
  void syncSetEpoch() {
    if (handle->destroyed.epoch() == set_epoch) return;
    destroyed_scratch.clear();
    const bool known = handle->destroyed.since(set_epoch, destroyed_scratch);
    if (kept_sets.empty() && transient_sets.empty()) return;
    if (!known) {
      dropAllSets();
      return;
    }
    std::sort(destroyed_scratch.begin(), destroyed_scratch.end());
    dropSetsNaming(destroyed_scratch);
  }

  void reset() final;

  /// A descriptor set of `layout` to write. A kept one (`keep`) is the caller's to remember
  /// (rememberDescriptorSet); any other is the caller's until reset(). Null only if the device is out of memory: a
  /// pool that is full is followed by another one.
  auto allocateDescriptorSet(VkDescriptorSetLayout layout, bool keep = false) -> VkDescriptorSet;

  /// The set kept for `key`, or null.
  auto findDescriptorSet(std::span<const uint64_t> key, uint64_t hash) -> VkDescriptorSet {
    syncSetEpoch();
    if (set_table.empty()) return VK_NULL_HANDLE;
    const size_t mask = set_table.size() - 1;
    for (size_t slot = hash & mask;; slot = (slot + 1) & mask) {
      const uint32_t index = set_table[slot];
      if (index == 0) return VK_NULL_HANDLE;
      const CachedSet& cached = cached_sets[index - 1];
      if (cached.hash == hash && cached.key_count == key.size() &&
          std::memcmp(set_keys.data() + cached.key_first, key.data(), key.size_bytes()) == 0) {
        return cached.set;
      }
    }
  }

  void rememberDescriptorSet(std::span<const uint64_t> key, uint64_t hash, VkDescriptorSet set) {
    if ((cached_sets.size() + 1) * 2 > set_table.size()) {
      rebuildSetTable(set_table.empty() ? 256 : set_table.size() * 2);
    }
    CachedSet& cached = cached_sets.emplace_back();
    cached.hash = hash;
    cached.key_first = static_cast<uint32_t>(set_keys.size());
    cached.key_count = static_cast<uint32_t>(key.size());
    cached.set = set;
    set_keys.insert(set_keys.end(), key.begin(), key.end());
    const size_t mask = set_table.size() - 1;
    size_t slot = hash & mask;
    while (set_table[slot] != 0) {
      slot = (slot + 1) & mask;
    }
    set_table[slot] = static_cast<uint32_t>(cached_sets.size());
  }

  auto beginRenderPass(RenderPassDesc desc) -> RenderPassEncoder* final;

  void endRenderPass(RenderPassEncoder* render_pass) final;

  auto beginBlitPass() -> BlitPassEncoder* final;

  void endBlitPass(BlitPassEncoder* blit_pass) final;

  auto beginComputePass() -> ComputePassEncoder* final;

  void endComputePass(ComputePassEncoder* compute_pass) final;
};

/// What a descriptor set of a draw holds, in words: the layout, then {binding, view, sampler}
/// per texture and {UNIFORM | binding, buffer, length, offset} per uniform buffer. Sets are
/// kept under it and found by it.
struct VKSetKey {
  static constexpr uint64_t UNIFORM = uint64_t(1) << 32;
  static constexpr uint32_t MAX_WORDS = 1 + RG_MAX_BINDINGS * 3 + RG_MAX_BINDINGS * 4;

  std::array<uint64_t, MAX_WORDS> words; // (not cleared: `count` of them are written)
  uint32_t count = 0;

  void push(uint64_t word) {
    words[count++] = word;
  }

  auto span() const -> std::span<const uint64_t> {
    return {words.data(), count};
  }

  auto hash() const -> uint64_t {
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (uint32_t i = 0; i < count; ++i) {
      h = (h ^ words[i]) * 0xFF51AFD7ED558CCDull;
      h ^= h >> 32;
    }
    return h;
  }
};

/// Whether `named` holds for one of the handles in a key: its layout, views, samplers and
/// buffers (as vkHandleBits).
template <typename NAMED>
inline auto anyVKSetKeyHandle(std::span<const uint64_t> key, NAMED&& named) -> bool {
  if (named(key[0])) return true;
  for (size_t i = 1; i < key.size();) {
    if (key[i] & VKSetKey::UNIFORM) {
      if (named(key[i + 1])) return true;
      i += 4;
    } else {
      if (named(key[i + 1]) || named(key[i + 2])) return true;
      i += 3;
    }
  }
  return false;
}

/// The part of `a` inside `b` (an empty extent if there is none).
inline auto intersectVkRect(const VkRect2D& a, const VkRect2D& b) -> VkRect2D {
  const int32_t x0 = std::max(a.offset.x, b.offset.x);
  const int32_t y0 = std::max(a.offset.y, b.offset.y);
  const int32_t x1 = std::min(a.offset.x + static_cast<int32_t>(a.extent.width), b.offset.x + static_cast<int32_t>(b.extent.width));
  const int32_t y1 = std::min(a.offset.y + static_cast<int32_t>(a.extent.height), b.offset.y + static_cast<int32_t>(b.extent.height));
  VkRect2D r = {};
  r.offset = {x0, y0};
  r.extent = {static_cast<uint32_t>(std::max(x1 - x0, 0)), static_cast<uint32_t>(std::max(y1 - y0, 0))};
  return r;
}

/// What a pass has bound for its next draw or dispatch, by binding. setTexture and setSampler
/// say whether they bound another object than was bound: a descriptor set made of the
/// bindings before then no longer holds.
///
/// Textures and samplers are kept as their Vulkan handles, not as the objects: an object may
/// be let go between two draws of a pass and another be made at its address, which would
/// look like the same binding. Its handle stays the one object's until the command buffer
/// being recorded is submitted (VKRetireQueue), and is all a descriptor set is made of.
struct VKBindings {
  std::array<VkImageView, RG_MAX_BINDINGS> views {};
  /// Null where no sampler was bound: the texture is sampled with VKHandle::default_sampler.
  std::array<VkSampler, RG_MAX_BINDINGS> samplers {};
  std::array<BufferView, RG_MAX_BINDINGS> uniforms;

  void clear() {
    views.fill(VK_NULL_HANDLE);
    samplers.fill(VK_NULL_HANDLE);
    for (BufferView& view : uniforms) {
      view = {};
    }
  }

  auto setTexture(uint8_t binding, const Arc<Texture>& texture_ptr) -> bool {
    RG_CHECK(binding < RG_MAX_BINDINGS && "Texture binding out of bounds");
    if (binding >= RG_MAX_BINDINGS) return false; // (the number is the caller's: checked in release builds too)
    const auto* texture = DynamicCast<VKTexture>(texture_ptr.get());
    RG_CHECK(texture);
    const VkImageView view = texture ? texture->view : VK_NULL_HANDLE;
    return std::exchange(views[binding], view) != view;
  }

  auto setSampler(uint8_t binding, const Arc<Sampler>& sampler_ptr) -> bool {
    RG_CHECK(binding < RG_MAX_BINDINGS && "Sampler binding out of bounds");
    if (binding >= RG_MAX_BINDINGS) return false;
    const auto* sampler = DynamicCast<VKSampler>(sampler_ptr.get());
    RG_CHECK(sampler);
    const VkSampler vk_sampler = sampler ? sampler->sampler : VK_NULL_HANDLE;
    return std::exchange(samplers[binding], vk_sampler) != vk_sampler;
  }

  /// What the texture bound at `binding` is sampled with: the sampler bound for it, or the
  /// one of the device.
  auto samplerAt(uint32_t binding, VkSampler default_sampler) const -> VkSampler {
    return samplers[binding] ? samplers[binding] : default_sampler;
  }
};

class VKRenderPassEncoder : public RenderPassEncoder {
public:
  VKCommandBuffer& command_encoder;
  /// The target of the pass, kept until it ends: it is moved to the layout it rests in then.
  Arc<VKTexture> color_attachment;
  Arc<VKTexture> color_attachment1; // RenderPassDesc::color_attachment1, if any

  Arc<VKRenderPipeline> pipeline;
  uint32_t element_count = 0;
  uint32_t instance_count = 0;

  IndexType index_type = IndexType::None;

  BufferView vertex_buffer;
  BufferView index_buffer;
  BufferView instance_buffer;

  VKBindings bindings;
  uint32_t stencil_reference = 0;

  // What the command buffer was last given. Consecutive draws of a canvas differ in little,
  // so a draw only sends what changed: the pipeline, the vertex and index buffers, the
  // viewport, the scissor, and - the expensive part - the descriptor set. A set is looked up (and, the
  // first time in a frame, written) only when a texture, a sampler, a uniform's buffer or
  // the program changed; uniforms written elsewhere in the same buffer rebind the set that
  // is bound with other offsets.
  VkPipeline applied_pipeline = VK_NULL_HANDLE;
  VkBuffer applied_vertex_buffer = VK_NULL_HANDLE;
  VkDeviceSize applied_vertex_offset = 0;
  VkBuffer applied_instance_buffer = VK_NULL_HANDLE;
  VkDeviceSize applied_instance_offset = 0;
  VkBuffer applied_index_buffer = VK_NULL_HANDLE;
  VkDeviceSize applied_index_offset = 0;
  VkIndexType applied_index_type = VK_INDEX_TYPE_UINT16;
  const VKRenderProgram* descriptor_program = nullptr; // the program the bound set is for
  VkDescriptorSet applied_set = VK_NULL_HANDLE;
  bool set_dirty = true;     // what a set holds changed
  bool offsets_dirty = true; // a uniform moved within its buffer
  bool viewport_applied = false;
  VkViewport applied_viewport = {};
  bool scissor_applied = false;
  VkRect2D applied_scissor = {};
  /// The render area the pass was begun with, when it is not the whole target: drawing
  /// outside the render area is undefined, so scissors are cut to it.
  bool area_restricted = false;
  VkRect2D render_area = {};
  bool stencil_reference_applied = false;
  uint32_t applied_stencil_reference = 0;

  explicit VKRenderPassEncoder(VKCommandBuffer& command_encoder)
      : command_encoder(command_encoder) {
    resetState();
  }

  void resetState() {
    color_attachment = nullptr;
    color_attachment1 = nullptr;
    pipeline = nullptr;
    element_count = 0;
    instance_count = 0;
    index_type = IndexType::None;
    vertex_buffer = {};
    index_buffer = {};
    instance_buffer = {};
    bindings.clear();
    stencil_reference = 0;
    // Other passes used the command buffer since: nothing on it is known.
    applied_pipeline = VK_NULL_HANDLE;
    applied_vertex_buffer = VK_NULL_HANDLE;
    applied_instance_buffer = VK_NULL_HANDLE;
    applied_index_buffer = VK_NULL_HANDLE;
    descriptor_program = nullptr;
    applied_set = VK_NULL_HANDLE;
    set_dirty = true;
    offsets_dirty = true;
    viewport_applied = false;
    scissor_applied = false;
    stencil_reference_applied = false;
  }

  void applyStencilReference() {
    if (stencil_reference_applied && applied_stencil_reference == stencil_reference) return;
    stencil_reference_applied = true;
    applied_stencil_reference = stencil_reference;
    command_encoder.handle->vk.vkCmdSetStencilReference(command_encoder.cmd_buffer, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_reference);
  }

  void setRenderTarget(Arc<VKTexture> color_texture, Arc<VKTexture> color_texture1, const VkRect2D& area) {
    render_area = area;
    area_restricted = area.offset.x != 0 || area.offset.y != 0 || area.extent.width != color_texture->desc.size.width ||
                      area.extent.height != color_texture->desc.size.height;
    color_attachment = std::move(color_texture);
    color_attachment1 = std::move(color_texture1);
  }

  void setPipeline(const Arc<Pipeline>& pipeline_ptr) final {
    // (The pipeline that is set already is not taken again: no reference count is touched.)
    if (pipeline.get() != pipeline_ptr.get()) {
      pipeline = DynamicCast<VKRenderPipeline>(pipeline_ptr);
    }
    if (pipeline) {
      if (pipeline->pipeline != applied_pipeline) {
#if defined(REGFX_ENABLE_GPU_TRACE)
        if (command_encoder.trace && command_encoder.trace->marks_in_passes) {
          command_encoder.traceMark(command_encoder.trace_pass + " | " + (pipeline->program->label.empty() ? "?" : pipeline->program->label));
        }
#endif
        applied_pipeline = pipeline->pipeline;
        command_encoder.handle->vk.vkCmdBindPipeline(command_encoder.cmd_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
      }
      if (pipeline->stencil_enabled) {
        applyStencilReference();
      }
    }
  }

  void setViewport(Viewport viewport) final {
    VkViewport vk_viewport = {};
    vk_viewport.x = viewport.x;
    vk_viewport.y = viewport.y + viewport.height;
    vk_viewport.width = viewport.width;
    vk_viewport.height = -viewport.height;
    vk_viewport.minDepth = 0.0f;
    vk_viewport.maxDepth = 1.0f;
    if (viewport_applied && std::memcmp(&applied_viewport, &vk_viewport, sizeof(vk_viewport)) == 0) return;
    viewport_applied = true;
    applied_viewport = vk_viewport;
    command_encoder.handle->vk.vkCmdSetViewport(command_encoder.cmd_buffer, 0, 1, &vk_viewport);
  }

  void setScissor(Scissor scissor) final {
    VkRect2D vk_scissor = {};
    vk_scissor.offset = {static_cast<int32_t>(scissor.x), static_cast<int32_t>(scissor.y)};
    vk_scissor.extent = {scissor.width, scissor.height};
    if (area_restricted) {
      vk_scissor = intersectVkRect(vk_scissor, render_area);
    }
#if defined(REGFX_ENABLE_GPU_TRACE)
    // (An experiment, see VKGpuTrace::pixel_scissors: as many scissors as before, of a pixel.)
    if (command_encoder.trace && command_encoder.trace->pixel_scissors && vk_scissor.extent.width && vk_scissor.extent.height) {
      vk_scissor.extent = {1, 1};
    }
#endif
    if (scissor_applied && std::memcmp(&applied_scissor, &vk_scissor, sizeof(vk_scissor)) == 0) return;
    scissor_applied = true;
    applied_scissor = vk_scissor;
    command_encoder.handle->vk.vkCmdSetScissor(command_encoder.cmd_buffer, 0, 1, &vk_scissor);
  }

  void setElementCount(uint32_t count) final {
    element_count = count;
  }

  void setInstanceCount(uint32_t count) final {
    instance_count = count;
  }

  void setIndexType(IndexType type) final {
    index_type = type;
  }

  void setVertexBuffer(BufferView buffer_view) final {
    vertex_buffer = std::move(buffer_view);
  }

  void setIndexBuffer(BufferView buffer_view) final {
    index_buffer = std::move(buffer_view);
  }

  void setInstanceBuffer(BufferView buffer_view) final {
    instance_buffer = std::move(buffer_view);
  }

  void bindTexture(uint8_t binding, const Arc<Texture>& texture) final {
    set_dirty |= bindings.setTexture(binding, texture);
  }

  void bindSampler(uint8_t binding, const Arc<Sampler>& sampler) final {
    set_dirty |= bindings.setSampler(binding, sampler);
  }

  void bindUniform(uint8_t binding, BufferView buffer_view) final {
    RG_CHECK(binding < RG_MAX_BINDINGS && "Uniform binding out of bounds");
    if (binding >= RG_MAX_BINDINGS) return;
    const BufferView& bound = bindings.uniforms[binding];
    if (bound.buffer != buffer_view.buffer || bound.range.length != buffer_view.range.length) {
      set_dirty = true;
    }
    if (bound.range.offset != buffer_view.range.offset) {
      offsets_dirty = true;
    }
    bindings.uniforms[binding] = std::move(buffer_view);
  }

  void setStencilReference(uint32_t reference) final {
    stencil_reference = reference;
    if (pipeline && pipeline->stencil_enabled) {
      applyStencilReference();
    }
  }

  void draw() final;
};

class VKBlitPassEncoder : public BlitPassEncoder {
public:
  VKCommandBuffer& command_encoder;
  /// The textures this pass copies into. One stays ready to be written for the whole pass -
  /// further copies into it, the regions of an atlas or the levels of an image, need no
  /// barrier - and is left to be sampled when the pass ends (finish).
  std::vector<Arc<VKTexture>> written;

  explicit VKBlitPassEncoder(VKCommandBuffer& command_encoder) : command_encoder(command_encoder) {}

  void beginWrite(const Arc<VKTexture>& texture) {
    if (texture->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) return;
    texture->transition(command_encoder.cmd_buffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    written.push_back(texture);
  }

  /// The end of the pass: what was written is left to be sampled.
  void finish() {
    for (const Arc<VKTexture>& texture : written) {
      // (One that cannot be sampled, a target or a stencil buffer, goes back to being an
      // attachment; one that is neither stays as it was written.)
      if (texture->desc.usage & RG_TEXTURE_USAGE_SHADER_READ) {
        texture->transition(command_encoder.cmd_buffer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      } else if (texture->desc.usage & RG_TEXTURE_USAGE_RENDER_TARGET) {
        texture->transition(command_encoder.cmd_buffer, texture->getAttachmentLayout());
      }
    }
    written.clear();
  }

  void generateMipmap(const Arc<Texture>& texture_ptr) final {
    auto texture = DynamicCast<VKTexture>(texture_ptr);
    RG_CHECK(texture);
    RG_CHECK(texture->desc.mip_levels > 1 && "Texture has no mip levels to generate");
    if (texture->desc.mip_levels < 2) return;

    auto& vk = command_encoder.handle->vk;
    auto cmd = command_encoder.cmd_buffer;

    const uint8_t caps = command_encoder.handle->format_caps[static_cast<size_t>(texture->desc.pixel_format)];
    if (!(caps & VKHandle::FORMAT_BLIT)) {
      command_encoder.handle->report("Mipmaps cannot be generated: the device does not blit this pixel format");
      return;
    }
    // A format that cannot be filtered (the integer ones) takes the nearest texel.
    const VkFilter filter = (caps & VKHandle::FORMAT_FILTER_LINEAR) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;

    int32_t mip_width = static_cast<int32_t>(texture->desc.size.width);
    int32_t mip_height = static_cast<int32_t>(texture->desc.size.height);

    // Level 0 is read into level 1, that one into level 2 and so on. What the levels below
    // the first hold is thrown away, so they are made ready to be written all at once (after
    // whatever sampled them before, if the chain is being made anew); each becomes readable
    // when it has been written, and the whole chain is left to be sampled at the end. A
    // barrier per level instead of three, and the two at either end in one call.
    const uint32_t levels = texture->desc.mip_levels;
    const VkImageLayout READ = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkImageLayout WRITTEN = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    const VkImageLayout SAMPLED = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    texture->transitionLevels(
        cmd, texture->levelBarrier(texture->layout, READ, 0, 1), texture->levelBarrier(texture->layout, WRITTEN, 1, levels - 1, true));

    for (uint32_t i = 1; i < levels; i++) {
      VkImageBlit blit = {};
      blit.srcOffsets[0] = {0, 0, 0};
      blit.srcOffsets[1] = {mip_width, mip_height, 1};
      blit.srcSubresource.aspectMask = texture->getAspectMask();
      blit.srcSubresource.mipLevel = i - 1;
      blit.srcSubresource.baseArrayLayer = 0;
      blit.srcSubresource.layerCount = 1;
      blit.dstOffsets[0] = {0, 0, 0};
      blit.dstOffsets[1] = {mip_width > 1 ? mip_width / 2 : 1, mip_height > 1 ? mip_height / 2 : 1, 1};
      blit.dstSubresource.aspectMask = texture->getAspectMask();
      blit.dstSubresource.mipLevel = i;
      blit.dstSubresource.baseArrayLayer = 0;
      blit.dstSubresource.layerCount = 1;

      vk.vkCmdBlitImage(
          cmd,
          texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          1, &blit,
          filter);

      if (i + 1 < levels) {
        texture->transitionLevels(cmd, WRITTEN, READ, i, 1);
      }

      if (mip_width > 1) {
        mip_width /= 2;
      }
      if (mip_height > 1) {
        mip_height /= 2;
      }
    }

    // Every level but the last was read from, the last one only written.
    texture->transitionLevels(
        cmd, texture->levelBarrier(READ, SAMPLED, 0, levels - 1), texture->levelBarrier(WRITTEN, SAMPLED, levels - 1, 1));
    texture->layout = SAMPLED;
  }

  void copyBufferToTexture(BufferView src, const Arc<Texture>& dst, uint32_t dst_x, uint32_t dst_y, Size size) final {
    copyRegion(std::move(src), dst, 0, dst_x, dst_y, size);
  }

  void copyBufferToTextureLevel(BufferView src, const Arc<Texture>& dst, uint32_t mip_level, Size size) final {
    copyRegion(std::move(src), dst, mip_level, 0, 0, size);
  }

  void copyRegion(BufferView src, const Arc<Texture>& dst, uint32_t mip_level, uint32_t dst_x, uint32_t dst_y, Size size) {
    auto* buffer = DynamicCast<VKBuffer>(src.buffer.get());
    RG_CHECK(buffer);
    auto texture = DynamicCast<VKTexture>(dst);
    RG_CHECK(texture);
    if (!buffer || !texture || mip_level >= std::max(texture->desc.mip_levels, 1u)) return;

    [[maybe_unused]] const uint32_t texture_width = std::max(texture->desc.size.width >> mip_level, 1u);
    [[maybe_unused]] const uint32_t texture_height = std::max(texture->desc.size.height >> mip_level, 1u);

    RG_CHECK(dst_x < texture_width && dst_y < texture_height && "Texture copy origin out of bounds");
    RG_CHECK(dst_x + size.width <= texture_width && dst_y + size.height <= texture_height && "Texture copy out of bounds");
    RG_CHECK(size.width > 0 && size.height > 0 && "Texture copy size is empty");
    // (In a release build too: a copy past the level is undefined behaviour in the driver.)
    if (size.width == 0 || size.height == 0 || dst_x >= texture_width || dst_y >= texture_height ||
        size.width > texture_width - dst_x || size.height > texture_height - dst_y) {
      return;
    }

    beginWrite(texture);

    VkBufferImageCopy region = {};
    region.bufferOffset = src.range.offset;
    region.bufferRowLength = 0;
    region.bufferImageHeight = 0;

    region.imageSubresource.aspectMask = texture->getAspectMask();
    region.imageSubresource.mipLevel = mip_level;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;

    region.imageOffset = {static_cast<int32_t>(dst_x), static_cast<int32_t>(dst_y), 0};
    region.imageExtent = {size.width, size.height, 1};

    command_encoder.handle->vk.vkCmdCopyBufferToImage(
        command_encoder.cmd_buffer,
        buffer->buffer,
        texture->image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region);
  }

  /// Level 0 of `src` over level 0 of `dst`: the part both have, if their sizes differ.
  void copyTexture(const Arc<Texture>& src_ptr, const Arc<Texture>& dst_ptr) final {
    RG_CHECK(src_ptr);
    RG_CHECK(dst_ptr);
    if (!src_ptr || !dst_ptr) return;
    const Size src_size = src_ptr->getDesc().size;
    const Size dst_size = dst_ptr->getDesc().size;
    Size size = {};
    size.width = std::min(src_size.width, dst_size.width);
    size.height = std::min(src_size.height, dst_size.height);
    copyTextureToTextureLevel(src_ptr, 0, 0, dst_ptr, 0, size);
  }

  void copyTextureToTextureLevel(const Arc<Texture>& src_ptr, uint32_t src_x, uint32_t src_y, const Arc<Texture>& dst_ptr,
                                 uint32_t dst_level, Size size) final {
    auto* src = DynamicCast<VKTexture>(src_ptr.get());
    auto dst = DynamicCast<VKTexture>(dst_ptr);
    RG_CHECK(src);
    RG_CHECK(dst);
    RG_CHECK(src != dst.get() && "A texture is not copied into itself");
    RG_CHECK(dst_level < std::max(dst->desc.mip_levels, 1u) && "Copy destination mip level is out of range");
    RG_CHECK(src_x + size.width <= src->desc.size.width && src_y + size.height <= src->desc.size.height && "Texture copy source out of bounds");
    RG_CHECK(size.width > 0 && size.height > 0 && "Texture copy size is empty");
    if (!src || !dst || src == dst.get() || dst_level >= std::max(dst->desc.mip_levels, 1u)) return;
    {
      const uint32_t dst_width = std::max(dst->desc.size.width >> dst_level, 1u);
      const uint32_t dst_height = std::max(dst->desc.size.height >> dst_level, 1u);
      if (size.width == 0 || size.height == 0 || src_x >= src->desc.size.width || src_y >= src->desc.size.height ||
          size.width > src->desc.size.width - src_x || size.height > src->desc.size.height - src_y ||
          size.width > dst_width || size.height > dst_height) {
        return;
      }
    }

    auto& vk = command_encoder.handle->vk;
    VkCommandBuffer cmd = command_encoder.cmd_buffer;

    // The source goes back to the layout it was in: whoever rendered it tracks that. The
    // destination is left to be sampled when the pass ends, like after an upload from a buffer.
    const VkImageLayout src_layout = src->layout;
    RG_CHECK(src_layout != VK_IMAGE_LAYOUT_UNDEFINED && "Copy source was never written");
    if (src_layout == VK_IMAGE_LAYOUT_UNDEFINED) return; // (nothing to copy, and no layout to go back to)
    src->transition(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    beginWrite(dst);

    VkImageCopy copy = {};
    copy.srcSubresource.aspectMask = src->getAspectMask();
    copy.srcSubresource.mipLevel = 0;
    copy.srcSubresource.baseArrayLayer = 0;
    copy.srcSubresource.layerCount = 1;
    copy.srcOffset = {static_cast<int32_t>(src_x), static_cast<int32_t>(src_y), 0};
    copy.dstSubresource.aspectMask = dst->getAspectMask();
    copy.dstSubresource.mipLevel = dst_level;
    copy.dstSubresource.baseArrayLayer = 0;
    copy.dstSubresource.layerCount = 1;
    copy.dstOffset = {0, 0, 0};
    copy.extent = {size.width, size.height, 1};
    vk.vkCmdCopyImage(cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      dst->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    src->transition(cmd, src_layout);
  }
};

class VKComputePassEncoder : public ComputePassEncoder {
public:
  VKCommandBuffer& command_encoder;
  /// (Kept alive until the pass ends: dispatch() reads its program.)
  Arc<VKComputePipeline> pipeline;
  VKBindings bindings;
  std::array<BufferView, RG_MAX_BINDINGS> storage;
  bool dispatched = false; // since the pass began

  explicit VKComputePassEncoder(VKCommandBuffer& command_encoder) : command_encoder(command_encoder) {}

  void resetState() {
    pipeline = nullptr;
    dispatched = false;
    bindings.clear();
    for (BufferView& view : storage) {
      view = {};
    }
  }

  void setPipeline(Pipeline* pipeline_ptr) final {
    auto* compute_pipeline = DynamicCast<VKComputePipeline>(pipeline_ptr);
    pipeline = compute_pipeline ? std::static_pointer_cast<VKComputePipeline>(compute_pipeline->shared_from_this()) : nullptr;
    if (pipeline) {
      command_encoder.handle->vk.vkCmdBindPipeline(command_encoder.cmd_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->pipeline);
    }
  }

  void bindTexture(uint8_t binding, const Arc<Texture>& texture) final {
    bindings.setTexture(binding, texture);
  }

  void bindSampler(uint8_t binding, const Arc<Sampler>& sampler) final {
    bindings.setSampler(binding, sampler);
  }

  void bindUniform(uint8_t binding, BufferView view) final {
    RG_CHECK(binding < RG_MAX_BINDINGS && "Uniform binding out of bounds");
    if (binding >= RG_MAX_BINDINGS) return;
    bindings.uniforms[binding] = std::move(view);
  }

  void bindStorage(uint8_t binding, BufferView view) final {
    RG_CHECK(binding < RG_MAX_BINDINGS && "Storage binding out of bounds");
    if (binding >= RG_MAX_BINDINGS) return;
    storage[binding] = std::move(view);
  }

  void dispatch(uint32_t groups_x, uint32_t groups_y, uint32_t groups_z) final;
};

} // namespace regfx
