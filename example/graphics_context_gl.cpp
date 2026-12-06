#include "graphics_context_gl.hpp"
#include <regfx/backend_gl.hpp>
#include <SDL3/SDL_opengl.h>

namespace {

class GLSwapChain : public ExampleSwapChain {
public:
  GLSwapChain(SDL_Window* window, regfx::GLDevice* backend, SDL_GLContext gl_context)
    : window(window), backend(backend), gl_context(gl_context) {}

  auto acquire(uint32_t frame_slot, SwapChainAcquireResult& out_result) -> bool override {
    if (!SDL_GL_MakeCurrent(window, gl_context)) return false;
    int w, h;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    if (w <= 0 || h <= 0) return false;

    if (!surface_texture || surface_texture->getDesc().size.width != static_cast<uint32_t>(w) ||
        surface_texture->getDesc().size.height != static_cast<uint32_t>(h)) {
      surface_texture = backend->wrapFramebuffer(0, regfx::Ownership::Borrowed, {static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
    }

    out_result.surface_texture = surface_texture;
    out_result.image_index = UINT32_MAX;
    (void)frame_slot;
    return static_cast<bool>(surface_texture);
  }

  void present(bool vsync) override {
    SDL_GL_MakeCurrent(window, gl_context);
    int interval = vsync ? 1 : 0;
    if (interval != swap_interval) {
      SDL_GL_SetSwapInterval(interval);
      swap_interval = interval;
    }
    SDL_GL_SwapWindow(window);
  }

  void resize(uint32_t width, uint32_t height) override {
    surface_texture.reset();
  }

private:
  SDL_Window* window;
  regfx::GLDevice* backend;
  SDL_GLContext gl_context;
  regfx::Arc<regfx::Texture> surface_texture;
  int swap_interval = -1;
};

class GLGraphicsContext : public GraphicsContext {
public:
  GLGraphicsContext(bool es) {
    dummy_window = SDL_CreateWindow("", 1, 1, SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
    gl_context = SDL_GL_CreateContext(dummy_window);
    if (!gl_context) return;
    backend = std::unique_ptr<regfx::GLDevice>(regfx::GLDevice::Create(reinterpret_cast<regfx::GLLoadProc>(SDL_GL_GetProcAddress)));
  }

  ~GLGraphicsContext() override {
    if (gl_context) {
      SDL_GL_DestroyContext(gl_context);
    }
    if (dummy_window) {
      SDL_DestroyWindow(dummy_window);
    }
  }

  auto getDevice() -> regfx::Device* override { return backend.get(); }
  auto createSwapChain(SDL_Window* window) -> std::unique_ptr<ExampleSwapChain> override {
    return std::make_unique<GLSwapChain>(window, backend.get(), gl_context);
  }

private:
  SDL_Window* dummy_window = nullptr;
  SDL_GLContext gl_context = nullptr;
  std::unique_ptr<regfx::GLDevice> backend;
};

} // namespace

auto CreateGLGraphicsContext(bool es) -> std::unique_ptr<GraphicsContext> {
  return std::make_unique<GLGraphicsContext>(es);
}
