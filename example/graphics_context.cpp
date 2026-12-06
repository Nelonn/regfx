#include "graphics_context.hpp"
#include "graphics_context_gl.hpp"
#include "graphics_context_vk.hpp"
#include "graphics_context_metal.hpp"
#include "graphics_context_dx12.hpp"
#include <SDL3/SDL_video.h>

auto GraphicsContext::Create(GraphicsAPI api, [[maybe_unused]] const GraphicsOptions& options) -> std::unique_ptr<GraphicsContext> {
  switch (api) {
#if defined(REGFX_GPU_OPENGL)
    case GraphicsAPI::OpenGL: return CreateGLGraphicsContext(false);
    case GraphicsAPI::OpenGLES: return CreateGLGraphicsContext(true);
#endif
#if defined(REGFX_GPU_D3D12)
    case GraphicsAPI::D3D12: return CreateDX12GraphicsContext(options);
#endif
#if defined(REGFX_GPU_METAL)
    case GraphicsAPI::Metal: return CreateMetalGraphicsContext();
#endif
#if defined(REGFX_GPU_VULKAN)
    case GraphicsAPI::Vulkan: return CreateVKGraphicsContext();
#endif
    default: return nullptr;
  }
}

#if !defined(__APPLE__)
ScopedAutoreleasePool::ScopedAutoreleasePool() : pool(nullptr) {}
ScopedAutoreleasePool::~ScopedAutoreleasePool() {}
#endif

void GraphicsContext::ApplyAttributes(GraphicsAPI api) {
  if (api == GraphicsAPI::OpenGL || api == GraphicsAPI::OpenGLES) {
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    if (api == GraphicsAPI::OpenGLES) {
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    } else {
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
#if defined(__APPLE__)
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    }
    SDL_GL_SetAttribute(SDL_GL_FRAMEBUFFER_SRGB_CAPABLE, 1);
  }
}
