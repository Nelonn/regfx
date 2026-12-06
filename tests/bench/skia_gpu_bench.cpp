// The Skia half of regfx_gpu_bench: the scenes of gpu_bench_scene.hpp on Skia Graphite over
// Dawn, measured the same way. regfx_gpu_bench runs this program and reads its RESULT lines;
// it can also be run by itself with the same options.
//
//   regfx_skia_gpu_bench [--size WxH] [--fps N] [--seconds S] [--scene NAME] [--out DIR]
//                        [--backend d3d12|vulkan|d3d11]
//
// Built only when REGFX_SKIA_DIR points at a Skia build with Graphite + Dawn; it does not link
// regfx (the Skia build uses the static C runtime).

#include "gpu_bench_scene.hpp"
#include "support/svg_scene.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkImage.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "include/effects/SkGradient.h"
#include "include/gpu/graphite/Context.h"
#include "include/gpu/graphite/ContextOptions.h"
#include "include/gpu/graphite/Image.h"
#include "include/gpu/graphite/Recorder.h"
#include "include/gpu/graphite/Recording.h"
#include "include/gpu/graphite/Surface.h"
#include "include/gpu/graphite/dawn/DawnBackendContext.h"
#include "include/ports/SkFontMgr_data.h"

#include "dawn/dawn_proc.h"
#include "dawn/native/DawnNative.h"
#include "webgpu/webgpu_cpp.h"

#include <filesystem>
#include <map>
#include <memory>

namespace {

auto toColor(gpubench::Rgba c) -> SkColor4f {
  return {c.r, c.g, c.b, c.a};
}

class SkiaPainter final : public gpubench::Painter {
public:
  SkCanvas* canvas = nullptr;
  sk_sp<SkTypeface> face;
  std::vector<sk_sp<SkImage>> images;
  std::map<int, SkFont> fonts; // by size in 1/4 px

  static auto shape(float x, float y, float w, float h, float radius) -> SkRRect {
    return SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y, w, h), radius, radius);
  }

  void clear(gpubench::Rgba color) override { canvas->clear(toColor(color)); }

  void rect(float x, float y, float w, float h, float radius, gpubench::Rgba color) override {
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor4f(toColor(color));
    if (radius > 0.0f) {
      canvas->drawRRect(shape(x, y, w, h, radius), paint);
    } else {
      canvas->drawRect(SkRect::MakeXYWH(x, y, w, h), paint);
    }
  }

  void gradient(float x, float y, float w, float h, float radius, gpubench::Rgba top, gpubench::Rgba bottom) override {
    const SkPoint points[2] = {{x, y}, {x, y + h}};
    const SkColor4f colors[2] = {toColor(top), toColor(bottom)};
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setShader(SkShaders::LinearGradient(points, SkGradient(SkGradient::Colors(colors, SkTileMode::kClamp), {})));
    canvas->drawRRect(shape(x, y, w, h, radius), paint);
  }

  // What a Skia toolkit draws for a CSS box-shadow: the box blurred by a mask filter (Skia's
  // analytic rounded-rect blur), with the box itself clipped out.
  void shadow(float x, float y, float w, float h, float radius, float dy, float blur, gpubench::Rgba color) override {
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor4f(toColor(color));
    paint.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur * 0.5f));
    canvas->save();
    canvas->clipRRect(shape(x, y, w, h, radius), SkClipOp::kDifference, true);
    canvas->drawRRect(shape(x, y + dy, w, h, radius), paint);
    canvas->restore();
  }

  void image(int index, float x, float y, float w, float h, float radius) override {
    const sk_sp<SkImage>& img = images[static_cast<size_t>(index) % images.size()];
    const SkRect dst = SkRect::MakeXYWH(x, y, w, h);
    const SkSamplingOptions sampling(SkFilterMode::kLinear);
    if (radius > 0.0f) {
      canvas->save();
      canvas->clipRRect(shape(x, y, w, h, radius), true);
      canvas->drawImageRect(img, dst, sampling);
      canvas->restore();
    } else {
      canvas->drawImageRect(img, dst, sampling);
    }
  }

  void text(float x, float y, float size, gpubench::Rgba color, const char* utf8) override {
    const int key = static_cast<int>(size * 4.0f + 0.5f);
    auto it = fonts.find(key);
    if (it == fonts.end()) {
      SkFont font(face, size);
      font.setEdging(SkFont::Edging::kAntiAlias);
      font.setSubpixel(true);
      font.setHinting(SkFontHinting::kNone);
      it = fonts.emplace(key, font).first;
    }
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor4f(toColor(color));
    canvas->drawSimpleText(utf8, std::strlen(utf8), SkTextEncoding::kUTF8, x, y, it->second, paint);
  }

  void pushClip(float x, float y, float w, float h, float radius, float dx, float dy) override {
    canvas->save();
    if (radius > 0.0f) {
      canvas->clipRRect(shape(x, y, w, h, radius), true);
    } else {
      canvas->clipRect(SkRect::MakeXYWH(x, y, w, h), true);
    }
    canvas->translate(dx, dy);
  }

  void popClip() override { canvas->restore(); }
};

} // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  gpubench::Options options;
  if (!options.parse(argc, argv)) {
    gpubench::printUsage("regfx_skia_gpu_bench");
    return 1;
  }
  if (!options.out_dir.empty()) {
    std::filesystem::create_directories(options.out_dir);
  }

  wgpu::BackendType backend_type = wgpu::BackendType::D3D12;
  const char* backend_name = "d3d12";
  if (options.backend == "vulkan") {
    backend_type = wgpu::BackendType::Vulkan;
    backend_name = "vulkan";
  } else if (options.backend == "d3d11") {
    backend_type = wgpu::BackendType::D3D11;
    backend_name = "d3d11";
  } else if (!options.backend.empty() && options.backend != "d3d12") {
    std::fprintf(stderr, "unknown backend: %s\n", options.backend.c_str());
    return 1;
  }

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
  adapter_options.backendType = backend_type;
  adapter_options.powerPreference = wgpu::PowerPreference::HighPerformance;
  adapter_options.nextInChain = &toggles;
  std::vector<dawn::native::Adapter> adapters = instance->EnumerateAdapters(&adapter_options);
  if (adapters.empty()) {
    std::printf("Skia Graphite: Dawn has no %s adapter\n", backend_name);
    return 1;
  }
  wgpu::Adapter adapter = adapters[0].Get();
  wgpu::AdapterInfo adapter_info;
  adapter.GetInfo(&adapter_info);
  std::vector<wgpu::FeatureName> features;
  for (wgpu::FeatureName f : {wgpu::FeatureName::MSAARenderToSingleSampled, wgpu::FeatureName::TransientAttachments,
                              wgpu::FeatureName::DualSourceBlending, wgpu::FeatureName::FramebufferFetch,
                              wgpu::FeatureName::BufferMapExtendedUsages}) {
    if (adapter.HasFeature(f)) {
      features.push_back(f);
    }
  }
  wgpu::DeviceDescriptor device_desc;
  device_desc.requiredFeatureCount = features.size();
  device_desc.requiredFeatures = features.data();
  device_desc.nextInChain = &toggles;
  wgpu::Device device = wgpu::Device::Acquire(adapters[0].CreateDevice(&device_desc));
  std::unique_ptr<skgpu::graphite::Context> context;
  if (device) {
    skgpu::graphite::DawnBackendContext backend;
    backend.fInstance = wgpu::Instance(instance->Get());
    backend.fDevice = device;
    backend.fQueue = device.GetQueue();
    context = skgpu::graphite::ContextFactory::MakeDawn(backend, skgpu::graphite::ContextOptions());
  }
  if (!context) {
    std::printf("Skia Graphite: no context on Dawn / %s\n", backend_name);
    return 1;
  }
  std::unique_ptr<skgpu::graphite::Recorder> recorder = context->makeRecorder();
  const int W = options.width, H = options.height;
  sk_sp<SkSurface> surface = SkSurfaces::RenderTarget(recorder.get(), SkImageInfo::Make(W, H, kBGRA_8888_SkColorType, kPremul_SkAlphaType));
  if (!surface) {
    std::printf("Skia Graphite: no render target\n");
    return 1;
  }
  const std::string renderer = std::string("skia-graphite-") + backend_name;
  std::printf("Skia Graphite on Dawn / %s: %.*s, %dx%d\n", backend_name, static_cast<int>(adapter_info.device.length),
              adapter_info.device.data, W, H);

  SkiaPainter painter;
  sk_sp<SkData> font_data = SkData::MakeFromFileName("C:\\Windows\\Fonts\\segoeui.ttf");
  if (!font_data) {
    std::printf("C:\\Windows\\Fonts\\segoeui.ttf not found\n");
    return 1;
  }
  sk_sp<SkData> font_files[] = {font_data};
  sk_sp<SkFontMgr> font_mgr = SkFontMgr_New_Custom_Data(font_files);
  painter.face = font_mgr ? font_mgr->makeFromData(font_data) : nullptr;
  if (!painter.face) {
    std::printf("the typeface could not be loaded\n");
    return 1;
  }
  std::vector<sk_sp<SkImage>> raster_images;
  for (int i = 0; i < gpubench::IMAGE_COUNT; i++) {
    const std::vector<uint8_t> px = gpubench::makeImagePixels(i);
    const SkImageInfo info = SkImageInfo::Make(gpubench::IMAGE_SIZE, gpubench::IMAGE_SIZE, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
    sk_sp<SkImage> raster = SkImages::RasterFromData(info, SkData::MakeWithCopy(px.data(), px.size()), gpubench::IMAGE_SIZE * 4);
    raster_images.push_back(raster);
    // On the GPU once, as an application keeps its pictures.
    sk_sp<SkImage> texture = SkImages::TextureFromImage(recorder.get(), raster);
    painter.images.push_back(texture ? texture : raster);
  }

  for (const gpubench::Scene& scene : gpubench::scenes()) {
    if (!options.only.empty() && options.only != scene.name) continue;
    painter.canvas = surface->getCanvas();
    auto frame = [&](int index) -> double {
      const auto t0 = std::chrono::steady_clock::now();
      scene.draw(painter, index, options.scale());
      std::unique_ptr<skgpu::graphite::Recording> recording = recorder->snap();
      const auto t1 = std::chrono::steady_clock::now();
      if (recording) {
        skgpu::graphite::InsertRecordingInfo info;
        info.fRecording = recording.get();
        context->insertRecording(info);
        context->submit(skgpu::graphite::SyncToCpu::kYes);
      }
      return std::chrono::duration<double, std::milli>(t1 - t0).count();
    };
    const gpubench::Result r = gpubench::measure(options, scene.name, frame);
    std::printf("%-8s GPU %7.4f ms/frame, CPU %6.3f ms/frame\n", scene.name, r.gpu_ms, r.cpu_ms);
    gpubench::printResult(renderer.c_str(), r);

    if (!options.out_dir.empty()) {
      // The picture comes from Skia's CPU rasterizer: the same canvas calls, no readback.
      SkBitmap bitmap;
      bitmap.allocPixels(SkImageInfo::Make(W, H, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
      sk_sp<SkSurface> cpu = SkSurfaces::WrapPixels(bitmap.info(), bitmap.getPixels(), bitmap.rowBytes());
      std::vector<sk_sp<SkImage>> textures = std::move(painter.images);
      painter.images = raster_images;
      painter.canvas = cpu->getCanvas();
      scene.draw(painter, 40, options.scale());
      painter.images = std::move(textures);
      std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
      for (int y = 0; y < H; y++) {
        std::memcpy(&rgba[static_cast<size_t>(y) * W * 4], bitmap.getAddr(0, y), static_cast<size_t>(W) * 4);
      }
      for (size_t i = 3; i < rgba.size(); i += 4) {
        rgba[i] = 255;
      }
      svgscene::writePng((std::filesystem::path(options.out_dir) / (std::string(scene.name) + "_skia.png")).string(),
                         static_cast<uint32_t>(W), static_cast<uint32_t>(H), rgba.data());
    }
  }
  painter.images.clear();
  surface.reset();
  recorder.reset();
  context.reset();
  return 0;
}
