// Exercise the real Vulkan encoder with a recording dispatch table, without a GPU.
// The backend-private types come from its internal header, not from the public API.
#include <vk/command_buffer.hpp>
#include <cstdio>
#include <unordered_map>

using namespace regfx;
namespace {
unsigned draws = 0, failures = 0;
unsigned allocations = 0;   // calls of vkAllocateDescriptorSets that succeeded
unsigned updates = 0;       // sets written
unsigned binds = 0;         // calls of vkCmdBindDescriptorSets
unsigned pools_created = 0;
unsigned pools_reset = 0;
bool first_pool_full = false;
uintptr_t next_set = 1;
uintptr_t bound_set = 0;
std::unordered_map<uintptr_t, unsigned> writes_of; // descriptors written into each set
VkDeviceSize expected_offset = 0;

void fail(const char* what) {
  std::fprintf(stderr, "%s\n", what);
  ++failures;
}

VKAPI_ATTR VkResult VKAPI_CALL allocate(VkDevice, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* sets) {
  // The first pool a command buffer makes is the one it starts with (see createPool).
  if (first_pool_full && info->descriptorPool == reinterpret_cast<VkDescriptorPool>(uintptr_t(101))) return VK_ERROR_OUT_OF_POOL_MEMORY;
  for (uint32_t i = 0; i < info->descriptorSetCount; ++i) {
    sets[i] = reinterpret_cast<VkDescriptorSet>(next_set++);
  }
  ++allocations;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL update(VkDevice, uint32_t count, const VkWriteDescriptorSet* w, uint32_t, const VkCopyDescriptorSet*) {
  ++updates;
  // (A set is written whole, in one call: one written again holds what the last call wrote.)
  if (count > 0) {
    writes_of[reinterpret_cast<uintptr_t>(w[0].dstSet)] = 0;
  }
  for (uint32_t i = 0; i < count; ++i) {
    writes_of[reinterpret_cast<uintptr_t>(w[i].dstSet)]++;
    // Where a uniform is in its buffer is not a set's business: it goes with the bind.
    if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
      fail("a uniform of a draw was not a dynamic descriptor");
    }
    if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC && w[i].pBufferInfo->offset != 0) {
      fail("a dynamic uniform was written with an offset");
    }
  }
}
VKAPI_ATTR void VKAPI_CALL bind(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t,
                              const VkDescriptorSet* sets, uint32_t offset_count, const uint32_t* offsets) {
  bound_set = reinterpret_cast<uintptr_t>(sets[0]);
  ++binds;
  if (offset_count != 1 || offsets[0] != expected_offset) {
    fail("a set was bound with a stale uniform offset");
  }
}
VKAPI_ATTR void VKAPI_CALL draw(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t) {
  // Whatever set is bound at a draw holds the texture and the uniform: a draw that changes
  // no binding keeps the set of the draw before it.
  if (bound_set == 0 || writes_of[bound_set] != 2) {
    std::fprintf(stderr, "draw %u: the bound set holds %u descriptors, expected 2\n", draws, bound_set ? writes_of[bound_set] : 0);
    ++failures;
  }
  ++draws;
}
VKAPI_ATTR VkResult VKAPI_CALL createPool(VkDevice, const VkDescriptorPoolCreateInfo*, const VkAllocationCallbacks*, VkDescriptorPool* pool) {
  *pool = reinterpret_cast<VkDescriptorPool>(uintptr_t(100 + ++pools_created));
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL resetPool(VkDevice, VkDescriptorPool, VkDescriptorPoolResetFlags) {
  ++pools_reset;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroyPool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL destroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL destroyImageView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL destroySetLayout(VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*) {}
VKAPI_ATTR VkResult VKAPI_CALL resetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags) { return VK_SUCCESS; }
}
int main() {
  auto handle = std::make_shared<VKHandle>();
  handle->vk.vkAllocateDescriptorSets = allocate;
  handle->vk.vkUpdateDescriptorSets = update;
  handle->vk.vkCmdBindDescriptorSets = bind;
  handle->vk.vkCmdDraw = draw;
  handle->vk.vkCreateDescriptorPool = createPool;
  handle->vk.vkResetDescriptorPool = resetPool;
  handle->vk.vkDestroyDescriptorPool = destroyPool;
  handle->vk.vkDestroyBuffer = destroyBuffer;
  handle->vk.vkDestroyImageView = destroyImageView;
  handle->vk.vkDestroyDescriptorSetLayout = destroySetLayout;
  handle->vk.vkResetCommandBuffer = resetCommandBuffer;
  auto texture = NewResource<VKTexture>();
  texture->view = reinterpret_cast<VkImageView>(uintptr_t(3));
  auto buffer = NewResource<VKBuffer>();
  buffer->buffer = reinterpret_cast<VkBuffer>(uintptr_t(1));
  buffer->size = 1 << 20; // (a uniform range past the buffer is not bound)
  auto program = NewResource<VKRenderProgram>();
  program->descriptor_set_layout = reinterpret_cast<VkDescriptorSetLayout>(uintptr_t(1));
  program->texture_bindings = 1u << 5;
  program->uniform_bindings = 1u << 0;
  program->dynamic_uniform_bindings[0] = 0;
  program->dynamic_uniform_count = 1;
  auto pipeline = NewResource<VKRenderPipeline>();
  pipeline->program = program;
  auto other_program = NewResource<VKRenderProgram>();
  other_program->descriptor_set_layout = reinterpret_cast<VkDescriptorSetLayout>(uintptr_t(2));
  other_program->texture_bindings = 1u << 5;
  other_program->uniform_bindings = 1u << 0;
  other_program->dynamic_uniform_bindings[0] = 0;
  other_program->dynamic_uniform_count = 1;
  auto other_texture = NewResource<VKTexture>();
  other_texture->view = reinterpret_cast<VkImageView>(uintptr_t(7));
  auto third_texture = NewResource<VKTexture>();
  third_texture->view = reinterpret_cast<VkImageView>(uintptr_t(9));
  auto other_pipeline = NewResource<VKRenderPipeline>();
  other_pipeline->program = other_program;
  {
    VKCommandBuffer command;
    command.handle = handle;
    VKRenderPassEncoder pass(command);
    pass.pipeline = pipeline;
    pass.bindTexture(5, texture);
    pass.bindUniform(0, {buffer, {0, 96}});
    pass.setElementCount(6);
    pass.setInstanceCount(6553);
    pass.draw();
    pass.setInstanceCount(100);
    pass.draw(); // Second chunk must retain every binding - and needs no set of its own.
    if (updates != 1 || binds != 1) {
      fail("a draw that changed no binding wrote or bound a descriptor set");
    }
    pass.bindUniform(0, {buffer, {0, 96}});
    pass.bindTexture(5, texture);
    pass.draw(); // Binding what is bound already changes nothing either.
    if (updates != 1 || binds != 1) {
      fail("binding the same resources again wrote or bound a descriptor set");
    }
    expected_offset = 256;
    pass.bindUniform(0, {buffer, {256, 96}});
    pass.draw(); // A uniform elsewhere in the buffer: the same set, bound with another offset.
    if (updates != 1) {
      fail("a uniform that moved within its buffer got a descriptor set of its own");
    }
    if (binds != 2) {
      fail("a uniform that moved within its buffer was not bound");
    }
    if (allocations != 1) {
      fail("sets of one program were not taken from the pool as one block");
    }

    // Another texture is another set; the first texture again is the set it had.
    const uintptr_t first_set = bound_set;
    pass.bindTexture(5, other_texture);
    pass.draw();
    if (updates != 2 || bound_set == first_set) {
      fail("another texture did not get a descriptor set of its own");
    }
    pass.bindTexture(5, texture);
    pass.draw();
    if (updates != 2 || bound_set != first_set) {
      fail("a texture drawn with before did not get its set back");
    }

    // Another program: its bindings go elsewhere, so no set of the first one is its set.
    // And the pool is full: the draw must still happen, from a pool made for it.
    first_pool_full = true;
    pass.pipeline = other_pipeline;
    pass.draw();
    if (updates != 3) {
      fail("a draw with another program reused a set of the first one");
    }
    if (pools_created != 2 || draws != 7) {
      fail("a full descriptor pool lost a draw");
    }

    // The next frame draws the same things: the sets are still there, nothing is written.
    command.reset();
    if (pools_reset != 0) {
      fail("the descriptor pools were reset although every set in them still holds");
    }
    pass.resetState();
    if (pass.bindings.views[5] || pass.bindings.uniforms[0].buffer) {
      fail("resetState kept bindings");
    }
    pass.pipeline = pipeline;
    pass.bindTexture(5, texture);
    pass.bindUniform(0, {buffer, {256, 96}});
    pass.setElementCount(6);
    pass.draw();
    if (updates != 3 || bound_set != first_set) {
      fail("the frame after did not find the set of the frame before");
    }

    // An object no set names is destroyed: every set still holds, nothing is written.
    {
      auto unrelated = NewResource<VKBuffer>();
      unrelated->handle = handle;
      unrelated->buffer = reinterpret_cast<VkBuffer>(uintptr_t(99));
    }
    pass.bindTexture(5, other_texture);
    pass.draw();
    const uintptr_t other_set = bound_set;
    pass.bindTexture(5, texture);
    pass.draw();
    if (updates != 3 || other_set == first_set || bound_set != first_set) {
      fail("sets were dropped for an object none of them names");
    }

    // An object a set names is destroyed: its handle can come back as another object, so
    // that set - and only that one - is not found again. It stays out of use for the rest
    // of the frame: what was recorded may be bound to it.
    {
      auto doomed = NewResource<VKTexture>();
      doomed->handle = handle;
      doomed->view = reinterpret_cast<VkImageView>(uintptr_t(7)); // the view of other_texture
    }
    pass.bindTexture(5, other_texture);
    pass.draw();
    if (updates != 4 || bound_set == other_set || bound_set == first_set) {
      fail("a set outlived an object it names");
    }
    pass.bindTexture(5, texture);
    pass.draw();
    if (updates != 4 || bound_set != first_set) {
      fail("a set that names nothing destroyed was dropped with one that does");
    }
    command.reset();
    if (pools_reset != 0) {
      fail("the pools were emptied although one set was dropped");
    }

    // The frame after: the set that was dropped is the next one written, no new block.
    const unsigned allocations_before = allocations;
    pass.resetState();
    pass.pipeline = pipeline;
    pass.bindTexture(5, third_texture);
    pass.bindUniform(0, {buffer, {256, 96}});
    pass.setElementCount(6);
    pass.draw();
    if (updates != 5 || bound_set != other_set || allocations != allocations_before) {
      fail("the set of a destroyed object was not written again");
    }

    // A set layout is destroyed: the sets made for it go with it, the others stay. The next
    // frame empties the pools, since the sets of that layout cannot be given back one by one.
    {
      auto doomed = NewResource<VKRenderProgram>();
      doomed->handle = handle;
      doomed->descriptor_set_layout = reinterpret_cast<VkDescriptorSetLayout>(uintptr_t(2)); // of other_program
    }
    pass.bindTexture(5, texture);
    pass.draw();
    if (updates != 5 || bound_set != first_set) {
      fail("a destroyed layout took the sets of another layout along");
    }
    pass.pipeline = other_pipeline;
    pass.draw();
    if (updates != 6) {
      fail("a set outlived the layout it was made for");
    }
    const unsigned draws_before = draws;
    command.reset();
    if (pools_reset != 2) {
      fail("the pools were not emptied after a layout was destroyed");
    }
    first_pool_full = false;
    pass.resetState();
    pass.pipeline = pipeline;
    pass.bindTexture(5, texture);
    pass.bindUniform(0, {buffer, {256, 96}});
    pass.setElementCount(6);
    pass.draw();
    if (updates != 7 || pools_created != 2 || draws != draws_before + 1) {
      fail("the frame after the pools were emptied did not draw from the first pool");
    }

    // A texture is let go and another one is made where it was in memory: the same object
    // as far as its address goes, but another view, and so another set.
    {
      const uintptr_t set_before = bound_set;
      const unsigned updates_before = updates;
      const VkImageView view_before = texture->view;
      texture->view = reinterpret_cast<VkImageView>(uintptr_t(11));
      pass.bindTexture(5, texture);
      pass.draw();
      if (updates != updates_before + 1 || bound_set == set_before) {
        fail("a texture made at the address of one that was bound drew with the set of the old one");
      }
      texture->view = view_before;
      pass.bindTexture(5, texture);
      pass.draw();
      if (updates != updates_before + 1 || bound_set != set_before) {
        fail("a texture drawn with before did not get its set back");
      }
    }
    pass.resetState();
  }
  texture->view = VK_NULL_HANDLE;
  other_texture->view = VK_NULL_HANDLE;
  third_texture->view = VK_NULL_HANDLE;
  buffer->buffer = VK_NULL_HANDLE;
  program->descriptor_set_layout = VK_NULL_HANDLE;
  other_program->descriptor_set_layout = VK_NULL_HANDLE;
  std::printf("Vulkan descriptor persistence: %u draws, %u failures\n", draws, failures);
  return failures ? 1 : 0;
}
