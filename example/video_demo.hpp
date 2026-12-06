#pragma once

#include <memory>
#include <regfx/video.hpp>

// Synthetic SDR NV12 (BT.709) and HDR10 P010 (BT.2020 PQ, 4000 nits) frames for --video.
class VideoDemo {
public:
  static auto Create(regfx::Context* context, regfx::Resources resources, regfx::ErrorCallback error) -> std::unique_ptr<VideoDemo>;

  void render(regfx::CommandBuffer* cmd, const regfx::Arc<regfx::Texture>& surface, float time);

  ~VideoDemo();

private:
  VideoDemo() = default;

  std::unique_ptr<regfx::video::Renderer> sdr_renderer_;
  std::unique_ptr<regfx::video::Renderer> hdr_renderer_;
  regfx::video::Frame sdr_frame_;
  regfx::video::Frame hdr_frame_;
};
