#pragma once

#if defined(REGFX_GPU_WEBGPU)

#include <webgpu/webgpu.h>
#include <regfx/backend.hpp>
#include <vector>

namespace regfx {

/// What a WebGPUDevice works with. The application makes the instance, the adapter and the
/// device, so it chooses the features and limits and handles errors and the loss of the device
/// (WGPUDeviceDescriptor's callbacks); WebGPUDevice::RecommendedFeatures lists the optional
/// features regfx makes use of.
struct REGFX_API WebGPUInitInfo {
  /// Used to wait for the GPU (fences, readTexture, shader errors): wgpuInstanceWaitAny, or
  /// wgpuInstanceProcessEvents where the instance has no timed wait. Required unless `poll`
  /// is given.
  WGPUInstance instance = nullptr;
  /// Optional: where the device name (Device::getDeviceName) comes from.
  WGPUAdapter adapter = nullptr;
  WGPUDevice device = nullptr;
  /// Optional: called in a loop while the backend waits for the GPU, instead of the instance.
  /// For implementations whose callbacks only run when the device is polled, e.g.
  /// `wgpuDevicePoll(device, wait, nullptr)` of wgpu-native. `wait` asks it to block until
  /// the queue has finished what was submitted.
  void (*poll)(void* context, WGPUDevice device, bool wait) = nullptr;
  void* poll_context = nullptr;
};

class WebGPUDevicePrivate;

/// regfx on WebGPU, through the standard webgpu.h (webgpu-native/webgpu-headers): Dawn,
/// wgpu-native, and the browser through Emscripten's emdawnwebgpu port.
///
/// In the browser nothing may block, so a fence there does not wait (Fence::wait returns at
/// once, isSignaled says whether the GPU is done) and readTexture needs ASYNCIFY or JSPI. That
/// is safe for regfx: WebGPU copies what is written to a buffer at the time of the write, so a
/// buffer may be written again while the GPU still reads what was there before.
class REGFX_API WebGPUDevice : public Device {
private:
  friend class WebGPUDevicePrivate;
  WebGPUDevicePrivate* pimpl;

public:
  // NOLINTNEXTLINE(readability-identifier-naming)
  static auto Create(const WebGPUInitInfo& info) -> WebGPUDevice*;

  /// The optional features of `adapter` that regfx uses: give them to wgpuAdapterRequestDevice
  /// (WGPUDeviceDescriptor::requiredFeatures). Dual-source blending (one pass for the
  /// coverage-sensitive blend modes), 16-bit normalized formats (video), filterable 32-bit
  /// float textures.
  // NOLINTNEXTLINE(readability-identifier-naming)
  static auto RecommendedFeatures(WGPUAdapter adapter) -> std::vector<WGPUFeatureName>;

  ~WebGPUDevice() override;

  auto getWGPUDevice() const -> WGPUDevice;

  auto getWGPUQueue() const -> WGPUQueue;

  /// A regfx texture of `texture` (e.g. the WGPUSurfaceTexture of a frame). Borrowed: the
  /// caller keeps its reference and has to keep the texture alive as long as the result is
  /// used. Transfer: the result takes over the caller's reference.
  auto wrapTexture(WGPUTexture texture, Ownership ownership) -> Arc<Texture>;

  auto getNativeHandle(Texture* texture) -> WGPUTexture;

  auto getBackendType() -> BackendType final;

  auto getDeviceName() -> std::string final;

  auto getMemoryInfo() -> MemoryInfo final;

  auto getFeatures() -> DeviceFeatures final;

  auto isLost() -> bool final;

  auto readTexture(const Arc<Texture>& texture, TextureReadback* out, std::string* error = nullptr) -> bool final;

  auto getGraphicsQueue() -> Queue* final;

  auto getComputeQueue() -> Queue* final;

  auto createRenderProgram(RenderProgramDesc desc, ErrorCallback error_callback) -> Arc<Program> final;

  auto createComputeProgram(ComputeProgramDesc desc, ErrorCallback error_callback) -> Arc<Program> final;

  auto createRenderPipeline(RenderPipelineDesc desc) -> Arc<Pipeline> final;

  auto createComputePipeline(ComputePipelineDesc desc) -> Arc<Pipeline> final;

  auto createTexture(TextureDesc desc) -> Arc<Texture> final;

  auto createSampler(SamplerDesc desc) -> Arc<Sampler> final;

  auto createBuffer(BufferDesc desc) -> Arc<Buffer> final;

  auto createFence() -> Arc<Fence> final;

  auto createCommandBuffer() -> Arc<CommandBuffer> final;

  void waitForAllFences(std::span<Fence*> fences, uint64_t timeout_ns) final;

private:
  explicit WebGPUDevice(WebGPUDevicePrivate* pimpl);
};

} // namespace regfx

#endif
