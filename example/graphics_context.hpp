#pragma once

#include <memory>
#include <string_view>
#include <regfx/backend.hpp>
#include <SDL3/SDL_video.h>
#include "swap_chain.hpp"

enum class GraphicsAPI : uint8_t {
  OpenGL,
  OpenGLES,
  D3D12,
  Metal,
  Vulkan,
};

/// Checks of the graphics API itself, from the command line. Only Direct3D 12 uses them so far.
struct GraphicsOptions {
  /// --gpuvalidation: the debug layer, whose messages go to stderr.
  bool validation = false;
  /// --gpuav: GPU-based validation and DRED on top (implies validation). Much slower, but it
  /// catches what the CPU cannot see: a shader reading freed or unbound memory, a resource
  /// in the wrong state. On a removed device the page fault and breadcrumbs are printed.
  bool gpu_validation = false;
};

class GraphicsContext {
public:
  virtual ~GraphicsContext() = default;

  virtual auto getDevice() -> regfx::Device* = 0;
  virtual auto createSwapChain(SDL_Window* window) -> std::unique_ptr<ExampleSwapChain> = 0;

  static void ApplyAttributes(GraphicsAPI api);
  static auto Create(GraphicsAPI api, const GraphicsOptions& options = {}) -> std::unique_ptr<GraphicsContext>;
};

class ScopedAutoreleasePool {
public:
  ScopedAutoreleasePool();
  ~ScopedAutoreleasePool();
private:
  void* pool;
};
