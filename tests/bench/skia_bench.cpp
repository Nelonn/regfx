// Skia on the scenes of `regfx_effects_gm --svg-bench` (tests/support/svg_scene.hpp): the same shapes,
// the same view matrices, the same 1920x1080 target, the same measurement (wall time per frame
// with the GPU work finished).
//
//   Graphite on Dawn / D3D12   Skia's current GPU backend
//   CPU raster                 SkSurfaces::Raster, also the reference image
//
// Usage: regfx_skia_bench <assets dir> [out dir]
// Built only when REGFX_SKIA_DIR points at a Skia build with Graphite + Dawn; it does not link
// regfx.

#include "support/svg_scene.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkSurface.h"
#include "include/gpu/graphite/Context.h"
#include "include/gpu/graphite/ContextOptions.h"
#include "include/gpu/graphite/Recorder.h"
#include "include/gpu/graphite/Recording.h"
#include "include/gpu/graphite/Surface.h"
#include "include/gpu/graphite/dawn/DawnBackendContext.h"

#include "dawn/dawn_proc.h"
#include "dawn/native/DawnNative.h"
#include "webgpu/webgpu_cpp.h"

#include <chrono>
#include <filesystem>
#include <memory>

namespace {

struct Item {
  SkPath path;
  SkMatrix m;
  SkPaint fill, stroke;
  bool has_fill = false, has_stroke = false;
};

auto toColor(const float c[4]) -> SkColor4f {
  return {c[0], c[1], c[2], c[3]};
}

auto buildItems(const svgscene::Scene& scene) -> std::vector<Item> {
  std::vector<Item> items;
  for (const svgscene::Shape& sh : scene.shapes) {
    Item it;
    SkPathBuilder b;
    const float* p = sh.pts.data();
    for (uint8_t v : sh.verbs) {
      switch (v) {
        case svgscene::MOVE: b.moveTo(p[0], p[1]); p += 2; break;
        case svgscene::LINE: b.lineTo(p[0], p[1]); p += 2; break;
        case svgscene::CUBIC: b.cubicTo(p[0], p[1], p[2], p[3], p[4], p[5]); p += 6; break;
        default: b.close(); break;
      }
    }
    b.setFillType(sh.even_odd ? SkPathFillType::kEvenOdd : SkPathFillType::kWinding);
    it.path = b.detach();
    it.m = SkMatrix::MakeAll(sh.m[0], sh.m[2], sh.m[4], sh.m[1], sh.m[3], sh.m[5], 0, 0, 1);
    it.has_fill = sh.has_fill;
    it.has_stroke = sh.has_stroke;
    it.fill.setAntiAlias(true);
    it.fill.setColor4f(toColor(sh.fill), nullptr);
    it.stroke.setAntiAlias(true);
    it.stroke.setStyle(SkPaint::kStroke_Style);
    it.stroke.setStrokeWidth(sh.stroke_width);
    it.stroke.setStrokeMiter(4.0f);
    it.stroke.setColor4f(toColor(sh.stroke), nullptr);
    items.push_back(std::move(it));
  }
  return items;
}

void draw(SkCanvas* canvas, const svgscene::Scene& scene, const std::vector<Item>& items, int mode, int f, float w, float h) {
  canvas->clear(SK_ColorWHITE);
  float v[6];
  svgscene::viewMatrix(scene, mode, f, w, h, v);
  canvas->save();
  canvas->concat(SkMatrix::MakeAll(v[0], v[2], v[4], v[1], v[3], v[5], 0, 0, 1));
  for (const Item& it : items) {
    canvas->save();
    canvas->concat(it.m);
    if (it.has_fill) {
      canvas->drawPath(it.path, it.fill);
    }
    if (it.has_stroke) {
      canvas->drawPath(it.path, it.stroke);
    }
    canvas->restore();
  }
  canvas->restore();
}

auto ms(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) -> double {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

} // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 2) {
    std::printf("usage: regfx_skia_bench <assets dir> [out dir]\n");
    return 1;
  }
  const std::filesystem::path assets = argv[1];
  const std::filesystem::path out_dir = argc > 2 ? argv[2] : "svg_bench";
  std::filesystem::create_directories(out_dir);
  const int W = 1920, H = 1080;
  const char* files[] = {"Ghostscript_Tiger.svg", "paris-30k.svg"};
  const char* names[] = {"tiger", "paris-30k"};
  const char* modes[] = {"static", "pan (whole px)", "zoom + rotate"};

  // --- Graphite on Dawn / D3D12 ---------------------------------------------------------------
  DawnProcTable procs = dawn::native::GetProcs();
  dawnProcSetProcs(&procs);
  // Graphite waits on Dawn futures (pipeline creation, submitted work).
  static constexpr wgpu::InstanceFeatureName INSTANCE_FEATURES[] = {wgpu::InstanceFeatureName::TimedWaitAny};
  wgpu::InstanceDescriptor instance_desc;
  instance_desc.requiredFeatureCount = std::size(INSTANCE_FEATURES);
  instance_desc.requiredFeatures = INSTANCE_FEATURES;
  auto instance = std::make_unique<dawn::native::Instance>(&instance_desc);
  static constexpr const char* TOGGLES[] = {"allow_unsafe_apis"};
  wgpu::DawnTogglesDescriptor toggles;
  toggles.enabledToggleCount = std::size(TOGGLES);
  toggles.enabledToggles = TOGGLES;
  wgpu::RequestAdapterOptions adapter_options;
  adapter_options.backendType = wgpu::BackendType::D3D12;
  adapter_options.powerPreference = wgpu::PowerPreference::HighPerformance;
  adapter_options.nextInChain = &toggles;
  std::vector<dawn::native::Adapter> adapters = instance->EnumerateAdapters(&adapter_options);
  std::unique_ptr<skgpu::graphite::Context> context;
  std::unique_ptr<skgpu::graphite::Recorder> recorder;
  sk_sp<SkSurface> gpu_surface;
  if (!adapters.empty()) {
    wgpu::Adapter adapter = adapters[0].Get();
    wgpu::AdapterInfo info;
    adapter.GetInfo(&info);
    std::printf("Skia Graphite on Dawn: %.*s\n", static_cast<int>(info.device.length), info.device.data);
    std::vector<wgpu::FeatureName> features;
    for (wgpu::FeatureName f : {wgpu::FeatureName::MSAARenderToSingleSampled, wgpu::FeatureName::TransientAttachments,
                                wgpu::FeatureName::DualSourceBlending, wgpu::FeatureName::FramebufferFetch,
                                wgpu::FeatureName::BufferMapExtendedUsages}) {
      if (adapter.HasFeature(f)) {
        features.push_back(f);
      }
    }
    wgpu::DeviceDescriptor desc;
    desc.requiredFeatureCount = features.size();
    desc.requiredFeatures = features.data();
    desc.nextInChain = &toggles;
    wgpu::Device device = wgpu::Device::Acquire(adapters[0].CreateDevice(&desc));
    if (device) {
      skgpu::graphite::DawnBackendContext backend;
      backend.fInstance = wgpu::Instance(instance->Get());
      backend.fDevice = device;
      backend.fQueue = device.GetQueue();
      context = skgpu::graphite::ContextFactory::MakeDawn(backend, skgpu::graphite::ContextOptions());
    }
    if (context) {
      recorder = context->makeRecorder();
      gpu_surface = SkSurfaces::RenderTarget(recorder.get(), SkImageInfo::Make(W, H, kBGRA_8888_SkColorType, kPremul_SkAlphaType));
    }
  }
  if (!gpu_surface) {
    std::printf("Skia Graphite / Dawn D3D12 is not available: CPU raster only\n");
  }

  SkBitmap bitmap;
  bitmap.allocPixels(SkImageInfo::Make(W, H, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
  sk_sp<SkSurface> cpu_surface = SkSurfaces::WrapPixels(bitmap.info(), bitmap.getPixels(), bitmap.rowBytes());

  for (int si = 0; si < 2; si++) {
    svgscene::Scene scene;
    if (!svgscene::load((assets / files[si]).string(), scene)) {
      std::printf("%s: not found\n", files[si]);
      continue;
    }
    const std::vector<Item> items = buildItems(scene);
    std::printf("%s: %zu paths, %zu segments, %.0f x %.0f -> %dx%d\n", names[si], items.size(), scene.segments, scene.width,
                scene.height, W, H);

    if (gpu_surface) {
      for (int mode = 0; mode < 3; mode++) {
        double rec = 0.0, wait = 0.0, total = 0.0;
        const int frames = 60;
        for (int f = 0; f < 10 + frames; f++) {
          const auto t0 = std::chrono::steady_clock::now();
          draw(gpu_surface->getCanvas(), scene, items, mode, f, static_cast<float>(W), static_cast<float>(H));
          std::unique_ptr<skgpu::graphite::Recording> recording = recorder->snap();
          const auto t1 = std::chrono::steady_clock::now();
          if (recording) {
            skgpu::graphite::InsertRecordingInfo info;
            info.fRecording = recording.get();
            context->insertRecording(info);
            context->submit(skgpu::graphite::SyncToCpu::kYes);
          }
          const auto t2 = std::chrono::steady_clock::now();
          if (f >= 10) {
            rec += ms(t0, t1);
            wait += ms(t1, t2);
            total += ms(t0, t2);
          }
        }
        std::printf("  Skia Graphite %-16s %7.2f ms/frame  (CPU record + snap %.2f, insert + submit + GPU %.2f)\n", modes[mode],
                    total / frames, rec / frames, wait / frames);
      }
    }

    for (int mode = 0; mode < 3; mode++) {
      const int frames = si == 0 ? 30 : 5;
      draw(cpu_surface->getCanvas(), scene, items, mode, 0, static_cast<float>(W), static_cast<float>(H));
      const auto t0 = std::chrono::steady_clock::now();
      for (int f = 0; f < frames; f++) {
        draw(cpu_surface->getCanvas(), scene, items, mode, 10 + f, static_cast<float>(W), static_cast<float>(H));
      }
      std::printf("  Skia CPU      %-16s %7.2f ms/frame\n", modes[mode], ms(t0, std::chrono::steady_clock::now()) / frames);
    }
    // Reference image: frame 10 of the static mode, as regfx writes it.
    draw(cpu_surface->getCanvas(), scene, items, 0, 10, static_cast<float>(W), static_cast<float>(H));
    std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
    for (int y = 0; y < H; y++) {
      std::memcpy(&rgba[static_cast<size_t>(y) * W * 4], bitmap.getAddr(0, y), static_cast<size_t>(W) * 4);
    }
    for (size_t i = 3; i < rgba.size(); i += 4) {
      rgba[i] = 255;
    }
    svgscene::writePng((out_dir / (std::string(names[si]) + "_skia_cpu.png")).string(), W, H, rgba.data());
    svgscene::writeRaw((out_dir / (std::string(names[si]) + "_skia_cpu.rgba")).string(), rgba);
  }
  gpu_surface.reset();
  recorder.reset();
  context.reset();
  return 0;
}
