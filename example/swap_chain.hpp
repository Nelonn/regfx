#pragma once

#include <cstdint>
#include <regfx/backend.hpp>
#include <SDL3/SDL_video.h>

struct SwapChainAcquireResult {
  regfx::Arc<regfx::Texture> surface_texture;
  uint32_t image_index = UINT32_MAX;
};

class ExampleSwapChain {
public:
  virtual ~ExampleSwapChain() = default;

  virtual auto acquire(
      uint32_t frame_slot,
      SwapChainAcquireResult& out_result) -> bool = 0;

  virtual void present(bool vsync) = 0;

  virtual void resize(uint32_t width, uint32_t height) = 0;
};
