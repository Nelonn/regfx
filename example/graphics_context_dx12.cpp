#include "graphics_context_dx12.hpp"

#if defined(_WIN32) && defined(REGFX_GPU_D3D12)
#include <regfx/backend_d3d12.hpp>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <cstdio>

namespace {

using Microsoft::WRL::ComPtr;

/// What the debug layer says, on stderr: by default it only goes to a debugger's output.
void CALLBACK printDebugMessage(D3D12_MESSAGE_CATEGORY category, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                                LPCSTR description, void* context) {
  (void)category;
  (void)context;
  // (The callback is not bound by the storage filter: the same exception as there.)
  if (id == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE) return;
  const char* level = "message";
  switch (severity) {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION: level = "CORRUPTION"; break;
    case D3D12_MESSAGE_SEVERITY_ERROR: level = "ERROR"; break;
    case D3D12_MESSAGE_SEVERITY_WARNING: level = "WARNING"; break;
    case D3D12_MESSAGE_SEVERITY_INFO: level = "INFO"; break;
    default: break;
  }
  std::fprintf(stderr, "D3D12 %s #%d: %s\n", level, static_cast<int>(id), description ? description : "");
  std::fflush(stderr);
}

auto allocationTypeName(D3D12_DRED_ALLOCATION_TYPE type) -> const char* {
  switch (type) {
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_QUEUE: return "command queue";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_ALLOCATOR: return "command allocator";
    case D3D12_DRED_ALLOCATION_TYPE_PIPELINE_STATE: return "pipeline state";
    case D3D12_DRED_ALLOCATION_TYPE_COMMAND_LIST: return "command list";
    case D3D12_DRED_ALLOCATION_TYPE_FENCE: return "fence";
    case D3D12_DRED_ALLOCATION_TYPE_DESCRIPTOR_HEAP: return "descriptor heap";
    case D3D12_DRED_ALLOCATION_TYPE_HEAP: return "heap";
    case D3D12_DRED_ALLOCATION_TYPE_QUERY_HEAP: return "query heap";
    case D3D12_DRED_ALLOCATION_TYPE_RESOURCE: return "resource";
    default: return "object";
  }
}

void printAllocations(const char* title, const D3D12_DRED_ALLOCATION_NODE* node) {
  if (!node) return;
  std::fprintf(stderr, "  %s:\n", title);
  for (int shown = 0; node && shown < 32; node = node->pNext, shown++) {
    std::fprintf(stderr, "    %s \"%s\"\n", allocationTypeName(node->AllocationType),
                 node->ObjectNameA ? node->ObjectNameA : "(no name)");
  }
}

/// Why the device was removed, from DRED (which --gpuav turns on): the commands the GPU did
/// not finish, and, for a page fault, the objects at that address and those freed recently.
void printDeviceRemoved(ID3D12Device* device) {
  std::fprintf(stderr, "D3D12 device removed: reason 0x%08lx\n", static_cast<unsigned long>(device->GetDeviceRemovedReason()));
  ComPtr<ID3D12DeviceRemovedExtendedData> dred;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dred)))) {
    std::fprintf(stderr, "  (no DRED data: run with --gpuav)\n");
    return;
  }
  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs = {};
  if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&breadcrumbs))) {
    for (const D3D12_AUTO_BREADCRUMB_NODE* node = breadcrumbs.pHeadAutoBreadcrumbNode; node; node = node->pNext) {
      const UINT done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
      if (done >= node->BreadcrumbCount) continue; // ran to the end
      std::fprintf(stderr, "  unfinished: %s on %s, %u of %u operations done",
                   node->pCommandListDebugNameA ? node->pCommandListDebugNameA : "(command list)",
                   node->pCommandQueueDebugNameA ? node->pCommandQueueDebugNameA : "(queue)", done, node->BreadcrumbCount);
      if (node->pCommandHistory) {
        // (A D3D12_AUTO_BREADCRUMB_OP.)
        std::fprintf(stderr, ", next op %d", static_cast<int>(node->pCommandHistory[done]));
      }
      std::fprintf(stderr, "\n");
    }
  }
  D3D12_DRED_PAGE_FAULT_OUTPUT fault = {};
  if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&fault)) && fault.PageFaultVA != 0) {
    std::fprintf(stderr, "  page fault at GPU address 0x%llx\n", static_cast<unsigned long long>(fault.PageFaultVA));
    printAllocations("alive there", fault.pHeadExistingAllocationNode);
    printAllocations("freed there recently (used after it was released?)", fault.pHeadRecentFreedAllocationNode);
  }
  std::fflush(stderr);
}

class DX12SwapChain : public ExampleSwapChain {
public:
  static constexpr UINT BACKBUFFER_COUNT = 2;

  DX12SwapChain(SDL_Window* window, regfx::DX12Device* backend, ID3D12Device* device, ID3D12CommandQueue* queue, bool debug)
      : backend(backend), device(device) {
    ComPtr<IDXGIFactory4> factory;
    HRESULT hr = CreateDXGIFactory2(debug ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
      std::fprintf(stderr, "CreateDXGIFactory2 failed: 0x%08lx\n", static_cast<unsigned long>(hr));
      return;
    }

    int w, h; SDL_GetWindowSizeInPixels(window, &w, &h);
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd) {
      std::fprintf(stderr, "SDL window has no Win32 HWND\n");
      return;
    }

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = w;
    desc.Height = h;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = BACKBUFFER_COUNT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    ComPtr<IDXGISwapChain1> sc1;
    hr = factory->CreateSwapChainForHwnd(queue, hwnd, &desc, nullptr, nullptr, &sc1);
    if (FAILED(hr)) {
      std::fprintf(stderr, "CreateSwapChainForHwnd failed: 0x%08lx\n", static_cast<unsigned long>(hr));
      return;
    }
    hr = sc1->QueryInterface(IID_PPV_ARGS(&swap_chain));
    HRESULT association_hr = factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    if (FAILED(association_hr)) {
      std::fprintf(stderr, "IDXGIFactory::MakeWindowAssociation failed: 0x%08lx\n", static_cast<unsigned long>(association_hr));
    }
    if (FAILED(hr)) {
      std::fprintf(stderr, "IDXGISwapChain3 QueryInterface failed: 0x%08lx\n", static_cast<unsigned long>(hr));
      swap_chain = nullptr;
    }
  }

  ~DX12SwapChain() override = default;

  auto acquire(uint32_t frame_slot, SwapChainAcquireResult& out_result) -> bool override {
    (void)frame_slot;
    if (!swap_chain) return false;
    uint32_t idx = swap_chain->GetCurrentBackBufferIndex();
    if (idx >= backbuffer_textures.size()) return false;
    if (!backbuffer_textures[idx]) {
      ComPtr<ID3D12Resource> res;
      HRESULT hr = swap_chain->GetBuffer(idx, IID_PPV_ARGS(&res));
      if (FAILED(hr)) {
        std::fprintf(stderr, "IDXGISwapChain::GetBuffer failed: 0x%08lx\n", static_cast<unsigned long>(hr));
        return false;
      }
      backbuffer_textures[idx] = backend->wrapFramebuffer(res.Get());
    }
    out_result.surface_texture = backbuffer_textures[idx];
    out_result.image_index = idx;
    return static_cast<bool>(out_result.surface_texture);
  }

  void present(bool vsync) override {
    if (!swap_chain) return;
    HRESULT hr = swap_chain->Present(vsync ? 1 : 0, 0);
    if (FAILED(hr)) {
      std::fprintf(stderr, "IDXGISwapChain::Present failed: 0x%08lx\n", static_cast<unsigned long>(hr));
    }
    if (!removal_told && (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || backend->isLost())) {
      removal_told = true;
      printDeviceRemoved(device);
    }
  }

  void resize(uint32_t width, uint32_t height) override {
    if (!swap_chain) return;
    if (width == 0 || height == 0) return;
    backbuffer_textures = {};
    HRESULT hr = swap_chain->ResizeBuffers(BACKBUFFER_COUNT, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    if (FAILED(hr)) {
      std::fprintf(stderr, "IDXGISwapChain::ResizeBuffers failed: 0x%08lx\n", static_cast<unsigned long>(hr));
    }
  }

private:
  regfx::DX12Device* backend;
  ID3D12Device* device;
  bool removal_told = false;
  ComPtr<IDXGISwapChain3> swap_chain;
  std::array<regfx::Arc<regfx::Texture>, BACKBUFFER_COUNT> backbuffer_textures;
};

class DX12GraphicsContext : public GraphicsContext {
public:
  explicit DX12GraphicsContext(const GraphicsOptions& options) : debug(options.validation || options.gpu_validation) {
    // All of it before the device is made: it decides what the device checks.
    if (debug) {
      ComPtr<ID3D12Debug> debug_interface;
      if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_interface)))) {
        debug_interface->EnableDebugLayer();
        ComPtr<ID3D12Debug1> debug1;
        if (options.gpu_validation && SUCCEEDED(debug_interface.As(&debug1))) {
          debug1->SetEnableGPUBasedValidation(TRUE);
          debug1->SetEnableSynchronizedCommandQueueValidation(TRUE);
        }
        std::fprintf(stderr, "D3D12 debug layer on%s\n", options.gpu_validation ? ", with GPU-based validation" : "");
      } else {
        std::fprintf(stderr, "D3D12 debug layer not available (Graphics Tools not installed?)\n");
      }
    }
    if (options.gpu_validation) {
      ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dred;
      if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred)))) {
        dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
      }
    }

    HRESULT hr = D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
    if (FAILED(hr)) {
      std::fprintf(stderr, "D3D12CreateDevice failed: 0x%08lx\n", static_cast<unsigned long>(hr));
      return;
    }
    if (debug) {
      watchMessages();
    }

    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    if (FAILED(hr)) {
      std::fprintf(stderr, "ID3D12Device::CreateCommandQueue failed: 0x%08lx\n", static_cast<unsigned long>(hr));
      device = nullptr;
      return;
    }
    queue->SetName(L"regfx example queue");

    backend = std::unique_ptr<regfx::DX12Device>(regfx::DX12Device::Create(device.Get(), queue.Get()));
    if (!backend) {
      std::fprintf(stderr, "DX12Device::Create failed\n");
    }
  }

  ~DX12GraphicsContext() override {
    if (info_queue1 && message_cookie != 0) {
      info_queue1->UnregisterMessageCallback(message_cookie);
    }
  }

  auto getDevice() -> regfx::Device* override { return backend.get(); }
  auto createSwapChain(SDL_Window* window) -> std::unique_ptr<ExampleSwapChain> override {
    if (!backend || !queue) return nullptr;
    return std::make_unique<DX12SwapChain>(window, backend.get(), device.Get(), queue.Get(), debug);
  }

private:
  /// The messages of the debug layer go to stderr as they come, and under a debugger an
  /// error stops right in the call that caused it.
  void watchMessages() {
    ComPtr<ID3D12InfoQueue> info;
    if (FAILED(device.As(&info))) return;
    // A render target cleared to another color than the one it was made for is how pooled
    // layers work, not a mistake.
    D3D12_MESSAGE_ID deny[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE};
    D3D12_INFO_QUEUE_FILTER filter = {};
    filter.DenyList.NumIDs = static_cast<UINT>(std::size(deny));
    filter.DenyList.pIDList = deny;
    info->AddStorageFilterEntries(&filter);
    if (IsDebuggerPresent()) {
      info->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
      info->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
    }
    if (SUCCEEDED(info.As(&info_queue1)) &&
        SUCCEEDED(info_queue1->RegisterMessageCallback(printDebugMessage, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &message_cookie))) {
      return;
    }
    info_queue1 = nullptr;
    std::fprintf(stderr, "D3D12 messages go to the debugger only (no ID3D12InfoQueue1 in this runtime)\n");
  }

  bool debug = false;
  ComPtr<ID3D12InfoQueue1> info_queue1;
  DWORD message_cookie = 0;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  std::unique_ptr<regfx::DX12Device> backend;
};

} // namespace

auto CreateDX12GraphicsContext(const GraphicsOptions& options) -> std::unique_ptr<GraphicsContext> {
  auto context = std::make_unique<DX12GraphicsContext>(options);
  if (!context->getDevice()) {
    return nullptr;
  }
  return context;
}

#else

auto CreateDX12GraphicsContext(const GraphicsOptions&) -> std::unique_ptr<GraphicsContext> {
  return nullptr;
}

#endif
