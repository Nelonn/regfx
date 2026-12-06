// The same canvas scenes on D3D12, on Vulkan and on OpenGL, offscreen: the pixels of the
// last two are compared with those of the first and the frames are timed. The canvas hands a backend only what changed since the draw
// before (see PassBinder in src/canvas.cpp), so a backend that kept its bindings differently
// would draw a different picture here.
//
// Usage: regfx_backend_compare [out_dir]   (writes <scene>_<backend>.png and prints a report;
// exits with 1 if the pictures differ by more than what two rasterizers may).

#include <regfx/canvas.hpp>
#include <regfx/context.hpp>
#include <regfx/effects.hpp>
#include <regfx/ftmgr.hpp>
#include <regfx/image.hpp>
#include <regfx/path.hpp>
#include "effects_demo.hpp"

#include <regfx/backend_d3d12.hpp>
#include <regfx/backend_vulkan.hpp>
#if defined(REGFX_TEST_VMA)
// The Vulkan Memory Allocator, if the build was told where it is (REGFX_TEST_VMA_INCLUDE_DIR):
// REGFX_VK_VMA=1 then puts it behind the backend as its VKAllocator.
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
#endif
#if defined(REGFX_GPU_OPENGL)
#include <regfx/backend_gl.hpp>
#endif
#define NOMINMAX
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

using namespace regfx;
using Microsoft::WRL::ComPtr;

#include "support/compare_scenes.hpp"

using namespace regfx_compare;

namespace {


struct D3D12Gpu : Gpu {
  ComPtr<ID3D12Device> dev;
  ComPtr<ID3D12CommandQueue> queue;
  std::unique_ptr<DX12Device> backend;
  ComPtr<ID3D12Resource> target;
  regfx::Arc<Texture> wrapped;

  auto init() -> bool {
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) return false;
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return false;
    backend.reset(DX12Device::Create(dev.Get(), queue.Get()));
    if (!backend) return false;
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = W;
    rd.Height = H;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&target)))) return false;
    wrapped = backend->wrapFramebuffer(target.Get());
    return wrapped != nullptr;
  }

  auto name() const -> const char* override { return "d3d12"; }
  auto device() -> Device* override { return backend.get(); }
  auto surface() -> regfx::Arc<Texture> override { return wrapped; }

  auto readback() -> std::vector<uint8_t> override {
    D3D12_RESOURCE_DESC rd = target->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size, total;
    dev->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_size, &total);
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buf;
    dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buf));
    ComPtr<ID3D12CommandAllocator> alloc;
    dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> list;
    dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = target.Get();
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.pResource = buf.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource = target.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> fence;
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    queue->Signal(fence.Get(), 1);
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    fence->SetEventOnCompletion(1, ev);
    WaitForSingleObject(ev, INFINITE);
    CloseHandle(ev);
    std::vector<uint8_t> out(static_cast<size_t>(W) * H * 4);
    uint8_t* mapped = nullptr;
    buf->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
    for (uint32_t y = 0; y < H; y++) {
      const uint8_t* row = mapped + y * fp.Footprint.RowPitch;
      for (uint32_t x = 0; x < W; x++) {
        uint8_t* o = &out[(static_cast<size_t>(y) * W + x) * 4];
        o[0] = row[x * 4 + 2];
        o[1] = row[x * 4 + 1];
        o[2] = row[x * 4];
        o[3] = 255;
      }
    }
    buf->Unmap(0, nullptr);
    return out;
  }
};

#if defined(REGFX_TEST_VMA)
/// VKAllocator on the Vulkan Memory Allocator: resources share the blocks it makes.
class VmaBackedAllocator final : public VKAllocator {
public:
  explicit VmaBackedAllocator(VmaAllocator vma) : vma(vma) {}
  ~VmaBackedAllocator() override { vmaDestroyAllocator(vma); }

  auto allocateBufferMemory(VkBuffer buffer, const VkMemoryRequirements&, uint32_t memory_type, VKAllocation* out) -> VkResult override {
    VmaAllocationCreateInfo create = {};
    create.memoryTypeBits = 1u << memory_type;
    VmaAllocation allocation = nullptr;
    VmaAllocationInfo info = {};
    VkResult result = vmaAllocateMemoryForBuffer(vma, buffer, &create, &allocation, &info);
    if (result != VK_SUCCESS) return result;
    result = vmaBindBufferMemory(vma, allocation, buffer);
    if (result != VK_SUCCESS) {
      vmaFreeMemory(vma, allocation);
      return result;
    }
    *out = {allocation, info.deviceMemory, info.offset};
    count(info);
    return VK_SUCCESS;
  }

  auto allocateImageMemory(VkImage image, const VkMemoryRequirements&, uint32_t memory_type, VKAllocation* out) -> VkResult override {
    VmaAllocationCreateInfo create = {};
    create.memoryTypeBits = 1u << memory_type;
    VmaAllocation allocation = nullptr;
    VmaAllocationInfo info = {};
    VkResult result = vmaAllocateMemoryForImage(vma, image, &create, &allocation, &info);
    if (result != VK_SUCCESS) return result;
    result = vmaBindImageMemory(vma, allocation, image);
    if (result != VK_SUCCESS) {
      vmaFreeMemory(vma, allocation);
      return result;
    }
    *out = {allocation, info.deviceMemory, info.offset};
    count(info);
    return VK_SUCCESS;
  }

  void freeMemory(const VKAllocation& a) override { vmaFreeMemory(vma, static_cast<VmaAllocation>(a.handle)); }
  auto mapMemory(const VKAllocation& a, void** data) -> VkResult override {
    return vmaMapMemory(vma, static_cast<VmaAllocation>(a.handle), data);
  }
  void unmapMemory(const VKAllocation& a) override { vmaUnmapMemory(vma, static_cast<VmaAllocation>(a.handle)); }
  auto flushMemory(const VKAllocation& a, VkDeviceSize offset, VkDeviceSize size) -> VkResult override {
    return vmaFlushAllocation(vma, static_cast<VmaAllocation>(a.handle), offset, size);
  }

  /// How many allocations were made, and how many of them were not at the start of their
  /// memory object: the proof that resources shared one.
  std::atomic<unsigned> allocations {0};
  std::atomic<unsigned> suballocated {0};

private:
  void count(const VmaAllocationInfo& info) {
    ++allocations;
    if (info.offset != 0) {
      ++suballocated;
    }
  }

  VmaAllocator vma;
};
#endif

/// Vulkan without a window: the functions it needs, loaded from vulkan-1.dll by hand.
struct VulkanGpu : Gpu {
#define REGFX_VK_FUNCTIONS(X) \
  X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) \
  X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice) X(vkGetDeviceQueue) X(vkCreateImage) \
  X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkBindImageMemory) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) \
  X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
  X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) \
  X(vkResetCommandBuffer)
#define REGFX_VK_DECLARE(name) PFN_##name name = nullptr;
  REGFX_VK_FUNCTIONS(REGFX_VK_DECLARE)
#undef REGFX_VK_DECLARE

  PFN_vkGetInstanceProcAddr get_proc = nullptr;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice dev = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  VkImage image = VK_NULL_HANDLE;
  VkBuffer buffer = VK_NULL_HANDLE;
  void* mapped = nullptr;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  std::unique_ptr<VKDevice> backend;
  regfx::Arc<Texture> wrapped;
  std::string device_name;
#if defined(REGFX_TEST_VMA)
  VmaBackedAllocator* vma_allocator = nullptr; // the backend's, if REGFX_VK_VMA=1

  ~VulkanGpu() override {
    if (vma_allocator) {
      std::printf("vulkan memory through VMA: %u allocations, %u of them inside a shared memory object\n",
                  vma_allocator->allocations.load(), vma_allocator->suballocated.load());
    }
  }
#endif

  auto memoryType(uint32_t bits, VkMemoryPropertyFlags want) -> uint32_t {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(physical, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    }
    return 0;
  }

  auto init() -> bool {
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (!lib) return false;
    get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(lib, "vkGetInstanceProcAddr"));
    if (!get_proc) return false;
    vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "regfx", 0, "regfx", 0, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    // The device asks for the swapchain extension (see below), which builds on this one.
    const char* instance_extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME};
    ici.enabledExtensionCount = 1;
    ici.ppEnabledExtensionNames = instance_extensions;
    if (!vkCreateInstance || vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) return false;
#define REGFX_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(get_proc(instance, #name));
    REGFX_VK_FUNCTIONS(REGFX_VK_LOAD)
#undef REGFX_VK_LOAD

    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    if (count == 0) return false;
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    physical = devices[0];
    for (VkPhysicalDevice d : devices) {
      VkPhysicalDeviceProperties props;
      vkGetPhysicalDeviceProperties(d, &props);
      if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
        physical = d;
        break;
      }
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    device_name = props.deviceName;

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    for (uint32_t i = 0; i < count; i++) {
      if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
        family = i;
        break;
      }
    }
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    // The swapchain extension only for the PRESENT_SRC layout the backend leaves a wrapped
    // framebuffer in.
    const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceDynamicRenderingFeatures dynamic_rendering = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &dynamic_rendering};
    vkGetPhysicalDeviceFeatures2(physical, &features);
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = extensions;
    dci.pNext = &features;
    if (vkCreateDevice(physical, &dci, nullptr, &dev) != VK_SUCCESS) return false;
    vkGetDeviceQueue(dev, family, 0, &queue);

    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_B8G8R8A8_UNORM;
    ii.extent = {W, H, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev, &ii, nullptr, &image) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, image, &mr);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = memoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    if (vkAllocateMemory(dev, &mai, nullptr, &image_memory) != VK_SUCCESS) return false;
    vkBindImageMemory(dev, image, image_memory, 0);

    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = static_cast<VkDeviceSize>(W) * H * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(dev, &bi, nullptr, &buffer) != VK_SUCCESS) return false;
    vkGetBufferMemoryRequirements(dev, buffer, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = memoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory buffer_memory = VK_NULL_HANDLE;
    if (vkAllocateMemory(dev, &mai, nullptr, &buffer_memory) != VK_SUCCESS) return false;
    vkBindBufferMemory(dev, buffer, buffer_memory, 0);
    vkMapMemory(dev, buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped);

    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = family;
    VkCommandPool pool = VK_NULL_HANDLE;
    if (vkCreateCommandPool(dev, &pi, nullptr, &pool) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(dev, &cai, &cmd) != VK_SUCCESS) return false;

    VkInitInfo init;
    init.proc = get_proc;
    init.instance = instance;
    init.physical_device = physical;
    init.device = dev;
    init.graphics_queue_family_index = family;
    init.graphics_queue = queue;
    // REGFX_VK_RENDER_PASSES=1: draw with render passes and framebuffers, as on a device
    // without dynamic rendering - the path no current desktop driver takes by itself.
    const char* render_passes = std::getenv("REGFX_VK_RENDER_PASSES");
    init.enable_dynamic_rendering = dynamic_rendering.dynamicRendering == VK_TRUE && !(render_passes && render_passes[0] == '1');
    init.enable_dual_source_blending = features.features.dualSrcBlend == VK_TRUE;
    init.enable_independent_blend = features.features.independentBlend == VK_TRUE;
    init.error_callback = {nullptr, errorCallback};
#if defined(REGFX_TEST_VMA)
    if (const char* use_vma = std::getenv("REGFX_VK_VMA"); use_vma && use_vma[0] == '1') {
      VmaVulkanFunctions functions = {};
      functions.vkGetInstanceProcAddr = get_proc;
      functions.vkGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get_proc(instance, "vkGetDeviceProcAddr"));
      VmaAllocatorCreateInfo vma_info = {};
      vma_info.vulkanApiVersion = VK_API_VERSION_1_3;
      vma_info.instance = instance;
      vma_info.physicalDevice = physical;
      vma_info.device = dev;
      vma_info.pVulkanFunctions = &functions;
      VmaAllocator vma = nullptr;
      if (vmaCreateAllocator(&vma_info, &vma) != VK_SUCCESS) return false;
      auto allocator = std::make_unique<VmaBackedAllocator>(vma);
      vma_allocator = allocator.get();
      init.device_allocator = std::move(allocator);
    }
#endif
    backend.reset(VKDevice::Create(std::move(init)));
    if (!backend) return false;
    wrapped = backend->wrapFramebuffer(image, VK_FORMAT_B8G8R8A8_UNORM, {W, H});
    return wrapped != nullptr;
  }

  auto name() const -> const char* override { return "vulkan"; }
  auto device() -> Device* override { return backend.get(); }
  auto surface() -> regfx::Arc<Texture> override { return wrapped; }

  auto readback() -> std::vector<uint8_t> override {
    vkQueueWaitIdle(queue);
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cmd, &begin);
    VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy region = {};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {W, H, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    std::swap(barrier.oldLayout, barrier.newLayout);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
    std::vector<uint8_t> out(static_cast<size_t>(W) * H * 4);
    const uint8_t* src = static_cast<const uint8_t*>(mapped);
    for (size_t i = 0; i < out.size(); i += 4) {
      out[i] = src[i + 2];
      out[i + 1] = src[i + 1];
      out[i + 2] = src[i];
      out[i + 3] = 255;
    }
    return out;
  }
};

#if defined(REGFX_GPU_OPENGL)
/// OpenGL on a window nobody sees, drawing into a framebuffer of its own that the backend
/// takes for a window's: the way an application hands it one.
struct GLGpu : Gpu {
  HWND window = nullptr;
  HDC dc = nullptr;
  HGLRC rc = nullptr;
  std::unique_ptr<GLDevice> backend;
  regfx::Arc<Texture> wrapped;
  unsigned framebuffer = 0;
  unsigned color = 0;
  std::string device_name;

  using GenProc = void(__stdcall*)(int, unsigned*);
  using BindProc = void(__stdcall*)(unsigned, unsigned);
  void(__stdcall* read_pixels)(int, int, int, int, unsigned, unsigned, void*) = nullptr;
  void(__stdcall* pixel_store)(unsigned, int) = nullptr;
  BindProc bind_framebuffer = nullptr;

  static auto resolve(const char* name) -> void* {
    void* proc = reinterpret_cast<void*>(wglGetProcAddress(name));
    // (wglGetProcAddress answers small integers for what it does not know.)
    if (reinterpret_cast<uintptr_t>(proc) <= 3 || reinterpret_cast<intptr_t>(proc) == -1) {
      static const HMODULE opengl32 = LoadLibraryA("opengl32.dll");
      proc = reinterpret_cast<void*>(GetProcAddress(opengl32, name));
    }
    return proc;
  }

  auto init() -> bool {
    window = CreateWindowExA(0, "STATIC", "regfx", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
    if (!window) return false;
    dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    const int format = ChoosePixelFormat(dc, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd)) return false;
    rc = wglCreateContext(dc);
    if (!rc || !wglMakeCurrent(dc, rc)) return false;

    backend.reset(GLDevice::Create(resolve));
    if (!backend) return false;
    device_name = backend->getDeviceName();

    const auto gen_textures = reinterpret_cast<GenProc>(resolve("glGenTextures"));
    const auto bind_texture = reinterpret_cast<BindProc>(resolve("glBindTexture"));
    const auto tex_image = reinterpret_cast<void(__stdcall*)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*)>(resolve("glTexImage2D"));
    const auto gen_framebuffers = reinterpret_cast<GenProc>(resolve("glGenFramebuffers"));
    const auto framebuffer_texture = reinterpret_cast<void(__stdcall*)(unsigned, unsigned, unsigned, unsigned, int)>(resolve("glFramebufferTexture2D"));
    bind_framebuffer = reinterpret_cast<BindProc>(resolve("glBindFramebuffer"));
    read_pixels = reinterpret_cast<decltype(read_pixels)>(resolve("glReadPixels"));
    pixel_store = reinterpret_cast<decltype(pixel_store)>(resolve("glPixelStorei"));
    if (!gen_textures || !bind_texture || !tex_image || !gen_framebuffers || !framebuffer_texture || !bind_framebuffer || !read_pixels || !pixel_store) return false;

    gen_textures(1, &color);
    bind_texture(0x0DE1 /* GL_TEXTURE_2D */, color);
    tex_image(0x0DE1, 0, 0x8058 /* GL_RGBA8 */, W, H, 0, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, nullptr);
    bind_texture(0x0DE1, 0);
    gen_framebuffers(1, &framebuffer);
    bind_framebuffer(0x8D40 /* GL_FRAMEBUFFER */, framebuffer);
    framebuffer_texture(0x8D40, 0x8CE0 /* GL_COLOR_ATTACHMENT0 */, 0x0DE1, color, 0);
    bind_framebuffer(0x8D40, 0);
    wrapped = backend->wrapFramebuffer(framebuffer, Ownership::Borrowed, {W, H});
    return wrapped != nullptr;
  }

  auto name() const -> const char* override { return "opengl"; }
  auto device() -> Device* override { return backend.get(); }
  auto surface() -> regfx::Arc<Texture> override { return wrapped; }

  auto readback() -> std::vector<uint8_t> override {
    std::vector<uint8_t> rows(static_cast<size_t>(W) * H * 4);
    bind_framebuffer(0x8CA8 /* GL_READ_FRAMEBUFFER */, framebuffer);
    pixel_store(0x0D05 /* GL_PACK_ALIGNMENT */, 1);
    read_pixels(0, 0, W, H, 0x1908, 0x1401, rows.data());
    bind_framebuffer(0x8CA8, 0);
    // A window's framebuffer has its first row at the bottom.
    std::vector<uint8_t> out(rows.size());
    for (uint32_t y = 0; y < H; y++) {
      std::memcpy(&out[static_cast<size_t>(y) * W * 4], &rows[static_cast<size_t>(H - 1 - y) * W * 4], static_cast<size_t>(W) * 4);
    }
    for (size_t i = 3; i < out.size(); i += 4) {
      out[i] = 255;
    }
    return out;
  }
};
#endif

} // namespace

int main(int argc, char** argv) {
  const std::filesystem::path out_dir = argc > 1 ? argv[1] : "backend_compare";
  std::filesystem::create_directories(out_dir);

  D3D12Gpu d3d12;
  if (!d3d12.init()) {
    std::fprintf(stderr, "D3D12 unavailable\n");
    return 0;
  }
  // The backends compared with it: those that are there.
  std::vector<std::unique_ptr<Gpu>> checked_gpus;
  {
    auto vulkan = std::make_unique<VulkanGpu>();
    if (vulkan->init()) {
      std::printf("vulkan device: %s\n", vulkan->device_name.c_str());
      checked_gpus.push_back(std::move(vulkan));
    } else {
      std::fprintf(stderr, "Vulkan unavailable\n");
    }
  }
#if defined(REGFX_GPU_OPENGL)
  {
    auto opengl = std::make_unique<GLGpu>();
    if (opengl->init()) {
      std::printf("opengl device: %s\n", opengl->device_name.c_str());
      checked_gpus.push_back(std::move(opengl));
    } else {
      std::fprintf(stderr, "OpenGL unavailable\n");
    }
  }
#endif
  if (checked_gpus.empty()) return 0;

  int failures = 0;
  {
    Session reference;
    std::vector<std::unique_ptr<Session>> checked;
    if (!reference.init(d3d12)) {
      std::fprintf(stderr, "context setup failed\n");
      return 1;
    }
    for (auto& gpu : checked_gpus) {
      checked.push_back(std::make_unique<Session>());
      if (!checked.back()->init(*gpu)) {
        std::fprintf(stderr, "context setup failed (%s)\n", gpu->name());
        return 1;
      }
    }
    for (const Scene& scene : SCENES) {
      Timing t_ref;
      const std::vector<uint8_t> a = scene.churn ? renderChurn(d3d12, reference.env) : render(d3d12, reference.env, scene, scene.timed ? &t_ref : nullptr);
      writePng((out_dir / (std::string(scene.name) + "_d3d12.png")).string(), W, H, a);
      if (scene.timed) {
        std::printf("%-6s d3d12:  record %.3f, encodeCommands %.3f, submit %.3f, wait %.3f, frame %.3f ms\n", scene.name, t_ref.record, t_ref.encode,
                    t_ref.submit, t_ref.wait, t_ref.total);
      }
      for (size_t g = 0; g < checked_gpus.size(); g++) {
        Gpu& gpu = *checked_gpus[g];
        Timing t;
        const std::vector<uint8_t> b = scene.churn ? renderChurn(gpu, checked[g]->env) : render(gpu, checked[g]->env, scene, scene.timed ? &t : nullptr);
        writePng((out_dir / (std::string(scene.name) + "_" + gpu.name() + ".png")).string(), W, H, b);

        // Two rasterizers round differently: a level or two anywhere, more on a few edge
        // pixels. A binding that went missing is a region of wrong pixels, far above that.
        int max_diff = 0;
        size_t over_2 = 0, over_16 = 0;
        std::vector<uint8_t> diff(a.size(), 255);
        for (size_t i = 0; i < a.size(); i += 4) {
          int d = 0;
          for (int k = 0; k < 3; k++) {
            d = std::max(d, std::abs(static_cast<int>(a[i + k]) - static_cast<int>(b[i + k])));
          }
          max_diff = std::max(max_diff, d);
          if (d > 2) {
            over_2++;
          }
          if (d > 16) {
            over_16++;
          }
          diff[i] = diff[i + 1] = diff[i + 2] = static_cast<uint8_t>(std::min(d * 8, 255));
        }
        writePng((out_dir / (std::string(scene.name) + "_" + gpu.name() + "_diff.png")).string(), W, H, diff);
        const size_t pixels = a.size() / 4;
        const bool ok = over_16 * 2000 <= pixels; // 0.05%
        if (!ok) {
          failures++;
        }
        std::printf("       max |d3d12 - %s| = %3d/255, %zu px differ by > 2, %zu by > 16 (of %zu)  %s\n", gpu.name(), max_diff, over_2,
                    over_16, pixels, ok ? "ok" : "FAILED");
        if (scene.timed) {
          std::printf("       %s: record %.3f, encodeCommands %.3f, submit %.3f, wait %.3f, frame %.3f ms\n", gpu.name(), t.record, t.encode, t.submit,
                      t.wait, t.total);
        }
      }
    }
  }
  failures += g_errors;
  std::printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
  return failures ? 1 : 0;
}
