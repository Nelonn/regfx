#pragma once

#if defined(REGFX_GPU_OPENGL)

#if !defined(REGFX_GL_HEADER)
#define REGFX_GL_HEADER <glad/glad.h>
#endif

#include REGFX_GL_HEADER
#include <regfx/backend.hpp>

namespace regfx {

using GLLoadProc = void* (*) (const char* name);

class GLDevicePrivate;

class REGFX_API GLDevice : public Device {
private:
  GLDevicePrivate* pimpl;

public:
  // NOLINTNEXTLINE(readability-identifier-naming)
  static auto Create(GLLoadProc resolver) -> GLDevice*;

  ~GLDevice() override;

  auto isES() const -> bool;

  auto wrapTexture(GLuint gl_texture, Ownership ownership) -> Arc<Texture>;

  auto wrapFramebuffer(GLuint gl_framebuffer, Ownership ownership, Size size) -> Arc<Texture>;

  auto getNativeHandle(Texture* texture) -> GLuint;

  auto getBackendType() -> BackendType final;

  auto getDeviceName() -> std::string final;

  auto getMemoryInfo() -> MemoryInfo final;

  auto getFeatures() -> DeviceFeatures final;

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
  explicit GLDevice(GLDevicePrivate* pimpl);
};

} // namespace regfx

#endif
