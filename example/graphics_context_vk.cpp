#include "graphics_context_vk.hpp"

#if defined(REGFX_GPU_VULKAN)
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#define VULKAN_HPP_NO_EXCEPTIONS
#define VULKAN_HPP_ASSERT_ON_RESULT(value) assert(value)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.hpp>
#include <regfx/backend_vulkan.hpp>
#include <SDL3/SDL_vulkan.h>
#include <set>
#include <algorithm>

namespace {

class VKSwapChain : public ExampleSwapChain {
public:
  VKSwapChain(SDL_Window* window, regfx::VKDevice* backend, VkInstance instance, VkPhysicalDevice ph_dev, VkDevice device, vk::detail::DispatchLoaderDynamic& dld, uint32_t graphics_family, uint32_t present_family, VkQueue present_queue)
    : window(window), backend(backend), instance(instance), physical_device(ph_dev), device(device), dld(dld), graphics_family(graphics_family), present_family(present_family), present_queue(present_queue) {
    SDL_Vulkan_CreateSurface(window, instance, nullptr, &surface);
    
    VkFenceCreateInfo fence_info = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    dld.vkCreateFence(device, &fence_info, nullptr, &image_available_fence);
    
    createSwapchain(true);
  }

  ~VKSwapChain() override {
    cleanupSwapchain();
    if (image_available_fence) {
      dld.vkDestroyFence(device, image_available_fence, nullptr);
    }
    if (surface) {
      dld.vkDestroySurfaceKHR(instance, surface, nullptr);
    }
  }

  auto acquire(uint32_t frame_slot, SwapChainAcquireResult& out_result) -> bool override {
    int w, h; SDL_GetWindowSizeInPixels(window, &w, &h);
    if (needs_rebuild || extent.width != (uint32_t)w || extent.height != (uint32_t)h) {
      rebuild();
    }

    dld.vkResetFences(device, 1, &image_available_fence);
    uint32_t idx;
    VkResult res = dld.vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, VK_NULL_HANDLE, image_available_fence, &idx);
    if (res == VK_ERROR_OUT_OF_DATE_KHR) { needs_rebuild = true; return false; }
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) return false;

    dld.vkWaitForFences(device, 1, &image_available_fence, VK_TRUE, UINT64_MAX);

    out_result.surface_texture = backend->wrapFramebuffer(images[idx], format, {extent.width, extent.height});
    out_result.image_index = idx;
    acquired_idx = idx;
    return true;
  }

  void present(bool vsync) override {
    if (acquired_idx == UINT32_MAX) return;
    VkPresentInfoKHR info = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    info.swapchainCount = 1;
    info.pSwapchains = &swapchain;
    info.pImageIndices = &acquired_idx;
    dld.vkQueuePresentKHR(present_queue, &info);
    acquired_idx = UINT32_MAX;
  }

  void resize(uint32_t width, uint32_t height) override { needs_rebuild = true; }

private:
  void createSwapchain(bool vsync) {
    VkSurfaceCapabilitiesKHR caps; dld.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device, surface, &caps);
    uint32_t count = 0; dld.vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(count); dld.vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &count, fmts.data());
    
    // Better selection logic
    VkSurfaceFormatKHR fmt = fmts[0];
    bool found = false;
    for (auto& f : fmts) {
      if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        fmt = f; found = true; break;
      }
    }
    if (!found) {
      for (auto& f : fmts) {
        if (f.format == VK_FORMAT_R8G8B8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
          fmt = f; found = true; break;
        }
      }
    }
    if (!found) {
      for (auto& f : fmts) {
        if (f.format == VK_FORMAT_B8G8R8A8_SRGB && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
          fmt = f; found = true; break;
        }
      }
    }

    int w, h; SDL_GetWindowSizeInPixels(window, &w, &h);
    extent = { std::clamp((uint32_t)w, caps.minImageExtent.width, caps.maxImageExtent.width), std::clamp((uint32_t)h, caps.minImageExtent.height, caps.maxImageExtent.height) };

    VkSwapchainCreateInfoKHR info = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    info.surface = surface;
    info.minImageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && info.minImageCount > caps.maxImageCount) {
      info.minImageCount = caps.maxImageCount;
    }
    info.imageFormat = fmt.format; info.imageColorSpace = fmt.colorSpace;
    info.imageExtent = extent; info.imageArrayLayers = 1; info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    uint32_t q[] = { graphics_family, present_family };
    if (graphics_family != present_family) { info.imageSharingMode = VK_SHARING_MODE_CONCURRENT; info.queueFamilyIndexCount = 2; info.pQueueFamilyIndices = q; }
    else {
      info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    info.preTransform = caps.currentTransform; info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = vsync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    info.clipped = VK_TRUE;

    dld.vkCreateSwapchainKHR(device, &info, nullptr, &swapchain);
    format = fmt.format;
    dld.vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr);
    images.resize(count); dld.vkGetSwapchainImagesKHR(device, swapchain, &count, images.data());
  }

  void cleanupSwapchain() {
    if (swapchain) {
      dld.vkDestroySwapchainKHR(device, swapchain, nullptr);
    }
    swapchain = nullptr; images.clear();
  }

  void rebuild() { dld.vkDeviceWaitIdle(device); cleanupSwapchain(); createSwapchain(true); needs_rebuild = false; }

  SDL_Window* window;
  regfx::VKDevice* backend;
  VkInstance instance; VkPhysicalDevice physical_device; VkDevice device;
  vk::detail::DispatchLoaderDynamic& dld;
  uint32_t graphics_family, present_family;
  VkQueue present_queue;
  VkSurfaceKHR surface = nullptr;
  VkSwapchainKHR swapchain = nullptr;
  VkFormat format; VkExtent2D extent;
  std::vector<VkImage> images;
  VkFence image_available_fence = nullptr;
  uint32_t acquired_idx = UINT32_MAX;
  bool needs_rebuild = false;
};

class VKGraphicsContext : public GraphicsContext {
public:
  VKGraphicsContext() {
    dld.init();
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "regfx", 0, "regfx", 0, VK_API_VERSION_1_3 };
    uint32_t count = 0; const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&count);
    std::vector<const char*> exts(sdl_exts, sdl_exts + count);
#ifdef VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME
    exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    exts.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
#endif
    VkInstanceCreateInfo inst_info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
#ifdef VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME
    inst_info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif
    inst_info.pApplicationInfo = &app; inst_info.enabledExtensionCount = (uint32_t)exts.size(); inst_info.ppEnabledExtensionNames = exts.data();
    dld.vkCreateInstance(&inst_info, nullptr, &instance);
    dld.init(vk::Instance(instance));

    uint32_t dev_count = 0; dld.vkEnumeratePhysicalDevices(instance, &dev_count, nullptr);
    std::vector<VkPhysicalDevice> devs(dev_count); dld.vkEnumeratePhysicalDevices(instance, &dev_count, devs.data());
    physical_device = devs[0];

    uint32_t q_count = 0; dld.vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &q_count, nullptr);
    std::vector<VkQueueFamilyProperties> qs(q_count); dld.vkGetPhysicalDeviceQueueFamilyProperties(physical_device, &q_count, qs.data());
    for (uint32_t i = 0; i < q_count; i++) {
      if (qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { graphics_family = i; break; }
    }
    present_family = graphics_family;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = graphics_family; qci.queueCount = 1; qci.pQueuePriorities = &prio;
    
    std::vector<const char*> dev_exts = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    
    VkPhysicalDeviceDynamicRenderingFeatures dynamic_rendering_features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES };
    VkPhysicalDeviceFeatures2 features2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &dynamic_rendering_features };
    dld.vkGetPhysicalDeviceFeatures2(physical_device, &features2);

    VkDeviceCreateInfo dev_info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dev_info.queueCreateInfoCount = 1; dev_info.pQueueCreateInfos = &qci;
    dev_info.enabledExtensionCount = (uint32_t)dev_exts.size(); dev_info.ppEnabledExtensionNames = dev_exts.data();
    dev_info.pNext = &features2;
    
    dld.vkCreateDevice(physical_device, &dev_info, nullptr, &device);
    dld.init(vk::Device(device));
    dld.vkGetDeviceQueue(device, graphics_family, 0, &graphics_queue);
    present_queue = graphics_queue;

    regfx::VkInitInfo init;
    init.instance = instance; init.proc = dld.vkGetInstanceProcAddr;
    init.physical_device = physical_device; init.device = device;
    init.graphics_queue_family_index = graphics_family; init.graphics_queue = graphics_queue;
    init.enable_dynamic_rendering = dynamic_rendering_features.dynamicRendering;
    // The device was created with every feature the query above reported, this one included.
    init.enable_dual_source_blending = features2.features.dualSrcBlend == VK_TRUE;
    init.enable_independent_blend = features2.features.independentBlend == VK_TRUE;
    backend = std::unique_ptr<regfx::VKDevice>(regfx::VKDevice::Create(std::move(init)));
  }

  ~VKGraphicsContext() override {
    if (device) {
      dld.vkDestroyDevice(device, nullptr);
    }
    if (instance) {
      dld.vkDestroyInstance(instance, nullptr);
    }
  }

  auto getDevice() -> regfx::Device* override { return backend.get(); }
  auto createSwapChain(SDL_Window* window) -> std::unique_ptr<ExampleSwapChain> override {
    return std::make_unique<VKSwapChain>(window, backend.get(), instance, physical_device, device, dld, graphics_family, present_family, present_queue);
  }

private:
  vk::detail::DispatchLoaderDynamic dld;
  VkInstance instance = nullptr;
  VkPhysicalDevice physical_device = nullptr;
  VkDevice device = nullptr;
  uint32_t graphics_family, present_family;
  VkQueue graphics_queue, present_queue;
  std::unique_ptr<regfx::VKDevice> backend;
};

} // namespace

auto CreateVKGraphicsContext() -> std::unique_ptr<GraphicsContext> {
  return std::make_unique<VKGraphicsContext>();
}

#else

auto CreateVKGraphicsContext() -> std::unique_ptr<GraphicsContext> {
  return nullptr;
}

#endif
