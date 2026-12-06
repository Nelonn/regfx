#include "graphics_context_metal.hpp"

#if defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <QuartzCore/CAMetalLayer.h>
#include <regfx/backend_metal.hpp>

namespace {

class MetalSwapChain : public ExampleSwapChain {
public:
  MetalSwapChain(SDL_Window* window, regfx::MetalDevice* backend, MTL::Device* device, MTL::CommandQueue* queue)
    : window(window), backend(backend), device(device), queue(queue) {
    CAMetalLayer* layer = [CAMetalLayer layer];
    layer.device = (id<MTLDevice>)device;
    // regfx writes sRGB-encoded values itself (like the UNORM swapchains of the other
    // backends): an _sRGB target would encode them a second time and wash the colors out.
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;

    NSWindow* nswin = (NSWindow*)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    NSView* view = [nswin contentView];
    [view setWantsLayer:YES];
    [view setLayer:layer];
    this->layer = (__bridge void*)layer;
  }

  ~MetalSwapChain() override {
  }

  auto acquire(uint32_t frame_slot, SwapChainAcquireResult& out_result) -> bool override {
    CAMetalLayer* metal_layer = (CAMetalLayer*)layer;
    // The layer does not follow the window by itself: its drawables are as large as it was
    // last told, in pixels (a Retina window has more of them than points).
    int w, h; SDL_GetWindowSizeInPixels(window, &w, &h);
    if (w <= 0 || h <= 0) return false;
    const CGSize wanted = CGSizeMake(w, h);
    if (!CGSizeEqualToSize(metal_layer.drawableSize, wanted)) {
      metal_layer.drawableSize = wanted;
    }

    id<CAMetalDrawable> drawable = [metal_layer nextDrawable];
    if (!drawable) return false;
    current_drawable = (__bridge void*)drawable;

    // The size of what is drawn into, which for a frame may still be the old one.
    id<MTLTexture> target = drawable.texture;
    out_result.surface_texture = backend->wrapSurface((__bridge MTL::Texture*)target, { (uint32_t)target.width, (uint32_t)target.height });
    out_result.image_index = UINT32_MAX;
    return true;
  }

  void present(bool vsync) override {
    if (!current_drawable) return;
    CAMetalLayer* metal_layer = (CAMetalLayer*)layer;
    if (metal_layer.displaySyncEnabled != vsync) {
      metal_layer.displaySyncEnabled = vsync;
    }
    id<MTLCommandBuffer> buffer = [((id<MTLCommandQueue>)queue) commandBuffer];
    [buffer presentDrawable:(id<CAMetalDrawable>)current_drawable];
    [buffer commit];
    current_drawable = nullptr;
  }

  void resize(uint32_t width, uint32_t height) override {}

private:
  SDL_Window* window;
  regfx::MetalDevice* backend;
  MTL::Device* device;
  MTL::CommandQueue* queue;
  void* layer;
  void* current_drawable = nullptr;
};

class MetalGraphicsContext : public GraphicsContext {
public:
  MetalGraphicsContext() {
    device = MTL::CreateSystemDefaultDevice();
    queue = device->newCommandQueue();
    backend = std::unique_ptr<regfx::MetalDevice>(regfx::MetalDevice::Create());
    backend->init(device, queue);
  }

  ~MetalGraphicsContext() override {
    queue->release();
    device->release();
  }

  auto getDevice() -> regfx::Device* override { return backend.get(); }
  auto createSwapChain(SDL_Window* window) -> std::unique_ptr<ExampleSwapChain> override {
    return std::make_unique<MetalSwapChain>(window, backend.get(), device, queue);
  }

private:
  MTL::Device* device;
  MTL::CommandQueue* queue;
  std::unique_ptr<regfx::MetalDevice> backend;
};

} // namespace

auto CreateMetalGraphicsContext() -> std::unique_ptr<GraphicsContext> {
  return std::make_unique<MetalGraphicsContext>();
}

ScopedAutoreleasePool::ScopedAutoreleasePool() {
  pool = [[NSAutoreleasePool alloc] init];
}

ScopedAutoreleasePool::~ScopedAutoreleasePool() {
  [(NSAutoreleasePool*)pool release];
}

#else

auto CreateMetalGraphicsContext() -> std::unique_ptr<GraphicsContext> {
  return nullptr;
}

#endif
