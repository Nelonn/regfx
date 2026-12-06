#pragma once

#if defined(REGFX_GPU_D3D12)

#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <d3d12.h>
#include <dxgiformat.h>
#include <regfx/backend.hpp>

namespace regfx {

class DX12DevicePrivate;

class REGFX_API DX12Device : public Device {
private:
  DX12DevicePrivate* pimpl;

public:
  // NOLINTNEXTLINE(readability-identifier-naming)
  static auto Create(ID3D12Device* device, ID3D12CommandQueue* command_queue) -> DX12Device*;

  ~DX12Device() override;

  auto wrapFramebuffer(ID3D12Resource* resource) -> Arc<Texture>;

  /// A texture the application owns and draws into itself - a frame of its own that regfx is
  /// to draw over - wrapped as a render target, in `state` as the command buffer that first
  /// draws into it finds it. regfx keeps a reference until the GPU is done with it, and never
  /// presents it. It needs ALLOW_RENDER_TARGET, and must not deny shader resources to be
  /// drawn with anything that reads what is under it (a backdrop filter). A wrapped texture is
  /// cheap: wrapping one per frame is fine.
  auto wrapExternalTexture(ID3D12Resource* resource, D3D12_RESOURCE_STATES state) -> Arc<Texture>;

  /// Records the transition of `texture` (from wrapExternalTexture) into `state`, after
  /// everything regfx recorded into it, which is how it is handed back to the application.
  auto releaseExternalTexture(CommandBuffer* command_buffer, Texture* texture, D3D12_RESOURCE_STATES state) -> bool;

  auto getBackendType() -> BackendType final;

  auto getDeviceName() -> std::string final;

  auto getMemoryInfo() -> MemoryInfo final;

  auto getFeatures() -> DeviceFeatures final;

  auto readTexture(const Arc<Texture>& texture, TextureReadback* out, std::string* error = nullptr) -> bool final;

  /// The device was removed (a TDR, a driver update, the adapter unplugged); see
  /// Device::isLost. It is noticed when a call fails because of it and at every submit.
  auto isLost() -> bool final;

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
  explicit DX12Device(DX12DevicePrivate* pimpl);
};

} // namespace regfx

#endif
