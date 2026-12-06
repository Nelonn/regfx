#pragma once

#if defined(REGFX_GPU_METAL)

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>
#include <regfx/backend.hpp>

namespace regfx {

class MetalDevicePrivate;

class REGFX_API MetalDevice : public Device {
private:
  friend class MetalDevicePrivate;
  MetalDevicePrivate* pimpl;

public:
  // NOLINTNEXTLINE(readability-identifier-naming)
  static auto Create() -> MetalDevice*;

  ~MetalDevice() override;

  void init(MTL::Device* device, MTL::CommandQueue* queue);

  auto wrapSurface(MTL::Texture* mtl_texture, Size size) -> Arc<Texture>;

  auto getBackendType() -> BackendType final;

  auto getDeviceName() -> std::string final;

  auto getMemoryInfo() -> MemoryInfo final;

  auto getFeatures() -> DeviceFeatures final;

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
  explicit MetalDevice(MetalDevicePrivate* pimpl);
};

} // namespace regfx

#endif
