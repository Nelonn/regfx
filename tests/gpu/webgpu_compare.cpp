// The canvas scenes of backend_compare on WebGPU, offscreen, compared pixel by pixel with the
// same scenes on Vulkan where there is Vulkan. Every validation error WebGPU reports fails the
// test, as does a picture that differs by more than what two rasterizers may.
//
// Usage: regfx_webgpu_compare [out_dir]   (writes <scene>_<backend>.png and prints a report)
//
// The WebGPU implementation is whatever regfx was built against (cmake/webgpu.cmake). For
// wgpu-native, whose callbacks run when the device is polled, the backend is given
// wgpuDevicePoll.

#include <regfx/backend_webgpu.hpp>
#if defined(REGFX_GPU_VULKAN)
#include <regfx/backend_vulkan.hpp>
#endif
#if __has_include(<webgpu/wgpu.h>)
#include <webgpu/wgpu.h>
#define REGFX_TEST_WGPU_NATIVE 1
#endif

#include "support/compare_scenes.hpp"

#if defined(REGFX_GPU_VULKAN) && !defined(_WIN32)
#include <dlfcn.h>
#endif

using namespace regfx_compare;

namespace {

int g_webgpu_errors = 0;

auto toString(WGPUStringView view) -> std::string {
  if (!view.data) return {};
  if (view.length == WGPU_STRLEN) return view.data;
  return {view.data, view.length};
}

/// Pixels of a BGRA8 readback as RGBA8, alpha forced to opaque as backend_compare has them.
auto bgraToRgba(const TextureReadback& readback) -> std::vector<uint8_t> {
  std::vector<uint8_t> out(static_cast<size_t>(W) * H * 4);
  for (uint32_t y = 0; y < H; y++) {
    const uint8_t* row = readback.pixels.data() + y * readback.row_bytes;
    for (uint32_t x = 0; x < W; x++) {
      uint8_t* o = &out[(static_cast<size_t>(y) * W + x) * 4];
      o[0] = row[x * 4 + 2];
      o[1] = row[x * 4 + 1];
      o[2] = row[x * 4];
      o[3] = 255;
    }
  }
  return out;
}

/// A BGRA8 target the backend made itself, read back through Device::readTexture.
auto makeTarget(Device* device) -> regfx::Arc<Texture> {
  TextureDesc desc;
  desc.size = {W, H};
  desc.pixel_format = PixelFormat::B8G8R8A8Unorm;
  desc.usage = RG_TEXTURE_USAGE_RENDER_TARGET | RG_TEXTURE_USAGE_SHADER_READ;
  desc.label = "compare target";
  return device->createTexture(desc);
}

auto readTarget(Device* device, const regfx::Arc<Texture>& target) -> std::vector<uint8_t> {
  TextureReadback readback;
  std::string error;
  if (!device->readTexture(target, &readback, &error)) {
    std::fprintf(stderr, "readTexture failed: %s\n", error.c_str());
    g_errors++;
    return std::vector<uint8_t>(static_cast<size_t>(W) * H * 4, 0);
  }
  return bgraToRgba(readback);
}

struct WebGPUGpu : Gpu {
  WGPUInstance instance = nullptr;
  WGPUAdapter adapter = nullptr;
  WGPUDevice wgpu_device = nullptr;
  std::unique_ptr<WebGPUDevice> backend;
  regfx::Arc<Texture> target;
  std::string device_name;

  ~WebGPUGpu() override {
    target = nullptr;
    backend = nullptr;
    if (wgpu_device) wgpuDeviceRelease(wgpu_device);
    if (adapter) wgpuAdapterRelease(adapter);
    if (instance) wgpuInstanceRelease(instance);
  }

  auto init() -> bool {
    WGPUInstanceDescriptor instance_desc = WGPU_INSTANCE_DESCRIPTOR_INIT;
    instance = wgpuCreateInstance(&instance_desc);
    if (!instance) return false;

    struct Request {
      bool done = false;
      WGPUAdapter adapter = nullptr;
      WGPUDevice device = nullptr;
      std::string message;
    } request;
    WGPURequestAdapterOptions adapter_options = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    adapter_options.powerPreference = WGPUPowerPreference_HighPerformance;
    WGPURequestAdapterCallbackInfo adapter_callback = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    adapter_callback.mode = WGPUCallbackMode_AllowProcessEvents;
    adapter_callback.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void* userdata, void*) {
      auto* r = static_cast<Request*>(userdata);
      r->done = true;
      r->adapter = status == WGPURequestAdapterStatus_Success ? adapter : nullptr;
      r->message = toString(message);
    };
    adapter_callback.userdata1 = &request;
    wgpuInstanceRequestAdapter(instance, &adapter_options, adapter_callback);
    while (!request.done) {
      wgpuInstanceProcessEvents(instance);
    }
    adapter = request.adapter;
    if (!adapter) {
      std::fprintf(stderr, "no WebGPU adapter: %s\n", request.message.c_str());
      return false;
    }

    const std::vector<WGPUFeatureName> features = WebGPUDevice::RecommendedFeatures(adapter);
    WGPUDeviceDescriptor device_desc = WGPU_DEVICE_DESCRIPTOR_INIT;
    device_desc.label = {"regfx compare", WGPU_STRLEN};
    device_desc.requiredFeatureCount = features.size();
    device_desc.requiredFeatures = features.data();
    device_desc.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType type, WGPUStringView message, void*, void*) {
      std::fprintf(stderr, "WebGPU error (%d): %s\n", static_cast<int>(type), toString(message).c_str());
      g_webgpu_errors++;
    };
    device_desc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    device_desc.deviceLostCallbackInfo.callback = [](WGPUDevice const*, WGPUDeviceLostReason reason, WGPUStringView message, void*, void*) {
      if (reason != WGPUDeviceLostReason_Destroyed && reason != WGPUDeviceLostReason_CallbackCancelled) {
        std::fprintf(stderr, "WebGPU device lost (%d): %s\n", static_cast<int>(reason), toString(message).c_str());
        g_webgpu_errors++;
      }
    };
    request.done = false;
    WGPURequestDeviceCallbackInfo device_callback = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    device_callback.mode = WGPUCallbackMode_AllowProcessEvents;
    device_callback.callback = [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void* userdata, void*) {
      auto* r = static_cast<Request*>(userdata);
      r->done = true;
      r->device = status == WGPURequestDeviceStatus_Success ? device : nullptr;
      r->message = toString(message);
    };
    device_callback.userdata1 = &request;
    wgpuAdapterRequestDevice(adapter, &device_desc, device_callback);
    while (!request.done) {
      wgpuInstanceProcessEvents(instance);
    }
    wgpu_device = request.device;
    if (!wgpu_device) {
      std::fprintf(stderr, "no WebGPU device: %s\n", request.message.c_str());
      return false;
    }

    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(adapter, &info) == WGPUStatus_Success) {
      device_name = toString(info.device) + " (" + toString(info.description) + ")";
      wgpuAdapterInfoFreeMembers(info);
    }
    std::string feature_names;
    for (WGPUFeatureName f : features) {
      feature_names += std::to_string(static_cast<int>(f)) + " ";
    }
    std::printf("webgpu features: %s\n", feature_names.c_str());

    WebGPUInitInfo init;
    init.instance = instance;
    init.adapter = adapter;
    init.device = wgpu_device;
#if defined(REGFX_TEST_WGPU_NATIVE)
    init.poll = [](void*, WGPUDevice device, bool wait) { wgpuDevicePoll(device, wait, nullptr); };
#endif
    backend.reset(WebGPUDevice::Create(init));
    if (!backend) return false;
    target = makeTarget(backend.get());
    return target != nullptr;
  }

  auto name() const -> const char* override { return "webgpu"; }
  auto device() -> Device* override { return backend.get(); }
  auto surface() -> regfx::Arc<Texture> override { return target; }
  auto readback() -> std::vector<uint8_t> override { return readTarget(backend.get(), target); }
};

#if defined(REGFX_GPU_VULKAN) && !defined(_WIN32)
/// Vulkan without a window, its loader opened by hand: the reference.
struct VulkanGpu : Gpu {
  PFN_vkGetInstanceProcAddr get_proc = nullptr;
  VkInstance instance = VK_NULL_HANDLE;
  VkDevice dev = VK_NULL_HANDLE;
  std::unique_ptr<VKDevice> backend;
  regfx::Arc<Texture> target;
  std::string device_name;
  PFN_vkDestroyDevice vkDestroyDevice = nullptr;
  PFN_vkDestroyInstance vkDestroyInstance = nullptr;

  ~VulkanGpu() override {
    target = nullptr;
    backend = nullptr;
    if (dev) vkDestroyDevice(dev, nullptr);
    if (instance) vkDestroyInstance(instance, nullptr);
  }

  auto init() -> bool {
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libvulkan.dylib", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return false;
    get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
    if (!get_proc) return false;
    auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "regfx", 0, "regfx", 0, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (!vkCreateInstance || vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) return false;
#define REGFX_VK_LOAD(name) auto name = reinterpret_cast<PFN_##name>(get_proc(instance, #name));
    REGFX_VK_LOAD(vkEnumeratePhysicalDevices)
    REGFX_VK_LOAD(vkGetPhysicalDeviceProperties)
    REGFX_VK_LOAD(vkGetPhysicalDeviceQueueFamilyProperties)
    REGFX_VK_LOAD(vkGetPhysicalDeviceFeatures2)
    REGFX_VK_LOAD(vkCreateDevice)
    REGFX_VK_LOAD(vkGetDeviceQueue)
#undef REGFX_VK_LOAD
    vkDestroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(get_proc(instance, "vkDestroyDevice"));
    vkDestroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(get_proc(instance, "vkDestroyInstance"));

    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    if (count == 0) return false;
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    VkPhysicalDevice physical = devices[0];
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
    uint32_t family = 0;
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
    VkPhysicalDeviceDynamicRenderingFeatures dynamic_rendering = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &dynamic_rendering};
    vkGetPhysicalDeviceFeatures2(physical, &features);
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.pNext = &features;
    if (vkCreateDevice(physical, &dci, nullptr, &dev) != VK_SUCCESS) return false;
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, family, 0, &queue);

    VkInitInfo init;
    init.proc = get_proc;
    init.instance = instance;
    init.physical_device = physical;
    init.device = dev;
    init.graphics_queue_family_index = family;
    init.graphics_queue = queue;
    init.enable_dynamic_rendering = dynamic_rendering.dynamicRendering == VK_TRUE;
    init.enable_dual_source_blending = features.features.dualSrcBlend == VK_TRUE;
    init.enable_independent_blend = features.features.independentBlend == VK_TRUE;
    init.error_callback = {nullptr, errorCallback};
    backend.reset(VKDevice::Create(std::move(init)));
    if (!backend) return false;
    target = makeTarget(backend.get());
    return target != nullptr;
  }

  auto name() const -> const char* override { return "vulkan"; }
  auto device() -> Device* override { return backend.get(); }
  auto surface() -> regfx::Arc<Texture> override { return target; }
  auto readback() -> std::vector<uint8_t> override { return readTarget(backend.get(), target); }
};
#endif

} // namespace

int main(int argc, char** argv) {
  const std::filesystem::path out_dir = argc > 1 ? argv[1] : "webgpu_compare";
  std::filesystem::create_directories(out_dir);

  WebGPUGpu webgpu;
  if (!webgpu.init()) {
    std::fprintf(stderr, "WebGPU unavailable\n");
    return 0;
  }
  std::printf("webgpu device: %s\n", webgpu.device_name.c_str());

  std::unique_ptr<Gpu> reference;
#if defined(REGFX_GPU_VULKAN) && !defined(_WIN32)
  {
    auto vulkan = std::make_unique<VulkanGpu>();
    if (vulkan->init()) {
      std::printf("vulkan device: %s (the reference)\n", vulkan->device_name.c_str());
      reference = std::move(vulkan);
    } else {
      std::fprintf(stderr, "Vulkan unavailable: WebGPU is drawn without a reference\n");
    }
  }
#endif

  int failures = 0;
  lifetimeChecks(webgpu);
  if (reference) lifetimeChecks(*reference);
  std::printf("lifetime    checked\n");
  {
    Session checked;
    if (!checked.init(webgpu)) {
      std::fprintf(stderr, "context setup failed (webgpu)\n");
      return 1;
    }
    std::unique_ptr<Session> reference_session;
    if (reference) {
      reference_session = std::make_unique<Session>();
      if (!reference_session->init(*reference)) {
        std::fprintf(stderr, "context setup failed (%s)\n", reference->name());
        return 1;
      }
    }
    for (const Scene& scene : SCENES) {
      Timing t;
      const std::vector<uint8_t> b = scene.churn ? renderChurn(webgpu, checked.env) : render(webgpu, checked.env, scene, scene.timed ? &t : nullptr);
      writePng((out_dir / (std::string(scene.name) + "_webgpu.png")).string(), W, H, b);
      if (scene.timed) {
        std::printf("%-11s webgpu: record %.3f, encodeCommands %.3f, submit %.3f, wait %.3f, frame %.3f ms\n", scene.name, t.record, t.encode, t.submit,
                    t.wait, t.total);
      } else {
        std::printf("%-11s webgpu: drawn\n", scene.name);
      }
      if (!reference) continue;
      Timing t_ref;
      const std::vector<uint8_t> a =
          scene.churn ? renderChurn(*reference, reference_session->env) : render(*reference, reference_session->env, scene, scene.timed ? &t_ref : nullptr);
      writePng((out_dir / (std::string(scene.name) + "_" + reference->name() + ".png")).string(), W, H, a);
      if (scene.timed) {
        std::printf("%-11s %s: record %.3f, encodeCommands %.3f, submit %.3f, wait %.3f, frame %.3f ms\n", "", reference->name(), t_ref.record,
                    t_ref.encode, t_ref.submit, t_ref.wait, t_ref.total);
      }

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
        if (d > 2) over_2++;
        if (d > 16) over_16++;
        diff[i] = diff[i + 1] = diff[i + 2] = static_cast<uint8_t>(std::min(d * 8, 255));
      }
      writePng((out_dir / (std::string(scene.name) + "_webgpu_diff.png")).string(), W, H, diff);
      const size_t pixels = a.size() / 4;
      const bool ok = over_16 * 2000 <= pixels; // 0.05%
      if (!ok) failures++;
      std::printf("            max |%s - webgpu| = %3d/255, %zu px differ by > 2, %zu by > 16 (of %zu)  %s\n", reference->name(), max_diff, over_2,
                  over_16, pixels, ok ? "ok" : "FAILED");
    }
  }
  failures += g_errors + g_webgpu_errors;
  if (g_webgpu_errors) {
    std::fprintf(stderr, "%d WebGPU validation error(s)\n", g_webgpu_errors);
  }
  std::printf("%s\n", failures ? "FAILED" : "OK");
  return failures ? 1 : 0;
}
