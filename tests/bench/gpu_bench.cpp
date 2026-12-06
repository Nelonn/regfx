// regfx against Skia on the GPU: the scenes of gpu_bench_scene.hpp -- the kinds of frame an
// application draws -- rendered off screen by both, frame after frame at a display's pace, and
// the time the GPU was busy with each.
//
//   regfx_gpu_bench [--size WxH] [--fps N] [--seconds S] [--scene NAME] [--out DIR] [--no-skia]
//
// The Skia half is regfx_skia_gpu_bench (Graphite on Dawn), built when REGFX_SKIA_DIR is set;
// this program runs it when it sits next to it and prints the two side by side. It is a
// program of its own because the Skia build uses the static C runtime and regfx does not.
//
// --out writes a picture of every scene from each renderer, to check they draw the same thing.
// --fps 0 does not pace the frames: the CPU column is then the cost of a frame flat out.
//
// REGFX_GPU_TRACE=<frames> adds regfx's own per-pass breakdown (see DX12GpuTrace), in a build
// configured with -DREGFX_GPU_TRACE=ON.

#include "gpu_bench_scene.hpp"
#include "support/svg_scene.hpp"

#include <regfx/backend_d3d12.hpp>
#include <regfx/canvas.hpp>
#include <regfx/context.hpp>
#include <regfx/ftmgr.hpp>
#include <regfx/text.hpp>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <unordered_map>

using namespace regfx;
using Microsoft::WRL::ComPtr;

namespace {

auto loadFile(const std::filesystem::path& p) -> std::vector<uint8_t> {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return {};
  std::vector<uint8_t> data(static_cast<size_t>(f.tellg()));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  return data;
}

auto shaderLoader(void*, std::string_view name, uint8_t* buffer) -> size_t {
  static std::unordered_map<std::string, std::vector<uint8_t>> cache;
  std::string key(name);
  auto it = cache.find(key);
  if (it == cache.end()) {
    it = cache.emplace(key, loadFile(std::filesystem::path(REGFX_PREBUILT_DIR) / key)).first;
  }
  if (buffer) {
    std::memcpy(buffer, it->second.data(), it->second.size());
  }
  return it->second.size();
}

void errorCallback(void*, std::string_view s) {
  std::fprintf(stderr, "regfx error: %.*s\n", static_cast<int>(s.size()), s.data());
}

auto toColor(gpubench::Rgba c) -> Color {
  return ColorF(c.r, c.g, c.b, c.a);
}

class RegfxPainter final : public gpubench::Painter {
public:
  Canvas* canvas = nullptr;
  regfx::Arc<Typeface> face;
  std::vector<regfx::Arc<Image>> images;
  std::map<int, Font> fonts; // by size in 1/4 px

  void clear(gpubench::Rgba color) override { canvas->clearColor(toColor(color)); }

  void rect(float x, float y, float w, float h, float radius, gpubench::Rgba color) override {
    Paint paint;
    paint.color = toColor(color);
    canvas->drawRoundedRect(paint, RRect {Rect::MakeXYWH(x, y, w, h), Rounding(radius)});
  }

  void gradient(float x, float y, float w, float h, float radius, gpubench::Rgba top, gpubench::Rgba bottom) override {
    Gradient g;
    g.start = {x, y};
    g.end = {x, y + h};
    g.stop_count = 2;
    g.stops[0] = 0.0f;
    g.stops[1] = 1.0f;
    g.colors[0] = toColor(top);
    g.colors[1] = toColor(bottom);
    Paint paint;
    paint.color = RG_WHITE;
    paint.color_source.fill = g;
    canvas->drawRoundedRect(paint, RRect {Rect::MakeXYWH(x, y, w, h), Rounding(radius)});
  }

  void shadow(float x, float y, float w, float h, float radius, float dy, float blur, gpubench::Rgba color) override {
    BoxShadow s;
    s.offset = {0, dy};
    s.blur_radius = blur;
    s.color = toColor(color);
    canvas->drawBoxShadow(RRect {Rect::MakeXYWH(x, y, w, h), Rounding(radius)}, s);
  }

  void image(int index, float x, float y, float w, float h, float radius) override {
    const float n = static_cast<float>(gpubench::IMAGE_SIZE);
    canvas->drawImageRRect(images[static_cast<size_t>(index) % images.size()], Rect {0, 0, n, n},
                           RRect {Rect::MakeXYWH(x, y, w, h), Rounding(radius)}, SamplingOptions::Linear(), nullptr);
  }

  void text(float x, float y, float size, gpubench::Rgba color, const char* utf8) override {
    const int key = static_cast<int>(size * 4.0f + 0.5f);
    auto it = fonts.find(key);
    if (it == fonts.end()) {
      it = fonts.emplace(key, Font(face, size)).first;
    }
    Paint paint;
    paint.color = toColor(color);
    canvas->drawText(paint, it->second, {x, y}, utf8);
  }

  void pushClip(float x, float y, float w, float h, float radius, float dx, float dy) override {
    canvas->save();
    if (radius > 0.0f) {
      canvas->clipRoundedRect(RRect {Rect::MakeXYWH(x, y, w, h), Rounding(radius)});
    } else {
      canvas->clipRect(Rect::MakeXYWH(x, y, w, h));
    }
    canvas->translate(dx, dy);
  }

  void popClip() override { canvas->restore(); }
};

struct Gpu {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  std::unique_ptr<DX12Device> backend;

  auto init() -> bool {
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return false;
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return false;
    backend.reset(DX12Device::Create(device.Get(), queue.Get()));
    return backend != nullptr;
  }

  auto makeTarget(uint32_t w, uint32_t h) -> ComPtr<ID3D12Resource> {
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> res;
    device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&res));
    return res;
  }

  /// The target as tightly packed RGBA8.
  auto readback(ID3D12Resource* tex, uint32_t w, uint32_t h) -> std::vector<uint8_t> {
    D3D12_RESOURCE_DESC rd = tex->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT rows;
    UINT64 row_size, total;
    device->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_size, &total);
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buf;
    device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buf));
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> list;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.pResource = buf.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource = tex;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    queue->Signal(fence.Get(), 1);
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    fence->SetEventOnCompletion(1, ev);
    WaitForSingleObject(ev, INFINITE);
    CloseHandle(ev);
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    uint8_t* mapped = nullptr;
    buf->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
    for (uint32_t y = 0; y < h; y++) {
      const uint8_t* row = mapped + static_cast<size_t>(y) * fp.Footprint.RowPitch;
      uint8_t* o = &out[static_cast<size_t>(y) * w * 4];
      for (uint32_t x = 0; x < w; x++) {
        o[x * 4 + 0] = row[x * 4 + 2];
        o[x * 4 + 1] = row[x * 4 + 1];
        o[x * 4 + 2] = row[x * 4 + 0];
        o[x * 4 + 3] = 255;
      }
    }
    buf->Unmap(0, nullptr);
    return out;
  }
};

/// Runs the Skia benchmark with the same options and collects its results.
auto runSkia(const std::filesystem::path& self, int argc, char** argv, std::string& renderer) -> std::vector<gpubench::Result> {
  std::vector<gpubench::Result> results;
  const std::filesystem::path exe = self.parent_path() / "regfx_skia_gpu_bench.exe";
  std::error_code ec;
  if (!std::filesystem::exists(exe, ec)) {
    std::printf("regfx_skia_gpu_bench.exe is not next to this program (configure with REGFX_SKIA_DIR): regfx only\n");
    return results;
  }
  std::string command = "\"\"" + exe.string() + "\"";
  for (int i = 1; i < argc; i++) {
    if (std::string(argv[i]) == "--backend") {
      i++;
      continue;
    }
    command += " \"" + std::string(argv[i]) + "\"";
  }
  command += "\"";
  FILE* pipe = _popen(command.c_str(), "r");
  if (!pipe) return results;
  char line[512];
  while (std::fgets(line, sizeof(line), pipe)) {
    gpubench::Result r;
    if (gpubench::parseResult(line, renderer, r)) {
      results.push_back(r);
    } else {
      std::printf("  [skia] %s", line);
    }
  }
  _pclose(pipe);
  return results;
}

} // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  gpubench::Options options;
  if (!options.parse(argc, argv)) {
    gpubench::printUsage("regfx_gpu_bench");
    return 1;
  }
  bool with_skia = true;
  for (int i = 1; i < argc; i++) {
    with_skia = with_skia && std::string(argv[i]) != "--no-skia";
  }
  if (!options.out_dir.empty()) {
    std::filesystem::create_directories(options.out_dir);
  }

  Gpu gpu;
  if (!gpu.init()) {
    std::fprintf(stderr, "Direct3D 12 is not available\n");
    return 1;
  }
  std::unique_ptr<Context> context(Context::Create(gpu.backend.get()));
  if (!context->createObjects({nullptr, shaderLoader}, {nullptr, errorCallback})) {
    std::fprintf(stderr, "createObjects failed\n");
    return 1;
  }
  gpu.backend->getGraphicsQueue()->waitIdle();
  FtLibrary ft;
  FontManager fonts(&ft, gpu.backend.get());
  context->setFontManager(&fonts);

  RegfxPainter painter;
  const std::vector<uint8_t> face_data = loadFile(R"(C:\Windows\Fonts\segoeui.ttf)");
  if (face_data.empty()) {
    std::fprintf(stderr, "C:\\Windows\\Fonts\\segoeui.ttf not found\n");
    return 1;
  }
  painter.face = fonts.loadTypeface(face_data);
  for (int i = 0; i < gpubench::IMAGE_COUNT; i++) {
    const std::vector<uint8_t> px = gpubench::makeImagePixels(i);
    painter.images.push_back(Image::MakeRaster(ImageInfo::Make(gpubench::IMAGE_SIZE, gpubench::IMAGE_SIZE, ColorType::RGBA8888), px.data(), 0, {}));
  }

  const uint32_t W = static_cast<uint32_t>(options.width), H = static_cast<uint32_t>(options.height);
  auto target = gpu.makeTarget(W, H);
  regfx::Arc<Texture> surface = gpu.backend->wrapFramebuffer(target.Get());
  auto cmd = gpu.backend->createCommandBuffer();
  auto fence = gpu.backend->createFence();

  std::printf("regfx on Direct3D 12, %ux%u", W, H);
  if (options.fps > 0.0) {
    std::printf(", %.0f frames per second for %.1f s per scene\n", options.fps, options.seconds);
  } else {
    std::printf(", frames not paced, %.1f s per scene\n", options.seconds);
  }
  if (gpubench::GpuBusy::read() < 0.0) {
    std::printf("the GPU Engine performance counter is not available: no GPU times\n");
  }

  std::vector<gpubench::Result> regfx_results;
  Canvas canvas;
  painter.canvas = &canvas;
  for (const gpubench::Scene& scene : gpubench::scenes()) {
    if (!options.only.empty() && options.only != scene.name) continue;
    auto frame = [&](int index) -> double {
      const auto t0 = std::chrono::steady_clock::now();
      canvas.setContext(context.get());
      canvas.setSurface(surface);
      scene.draw(painter, index, options.scale());
      cmd->reset();
      cmd->begin();
      canvas.encodeCommands(cmd.get());
      cmd->end();
      const auto t1 = std::chrono::steady_clock::now();
      gpu.backend->getGraphicsQueue()->submit(cmd.get(), fence.get());
      fence->wait();
      fence->reset();
      canvas.reset();
      context->resetTransientsBuffers();
      context->processEvents();
      return std::chrono::duration<double, std::milli>(t1 - t0).count();
    };
    const gpubench::Result r = gpubench::measure(options, scene.name, frame);
    regfx_results.push_back(r);
    std::printf("  regfx %-8s GPU %7.4f ms/frame, CPU %6.3f ms/frame   (%s)\n", scene.name, r.gpu_ms, r.cpu_ms, scene.what);
    if (!options.out_dir.empty()) {
      frame(40);
      gpu.backend->getGraphicsQueue()->waitIdle();
      const std::vector<uint8_t> rgba = gpu.readback(target.Get(), W, H);
      svgscene::writePng((std::filesystem::path(options.out_dir) / (std::string(scene.name) + "_regfx.png")).string(), W, H, rgba.data());
    }
  }
  gpu.backend->getGraphicsQueue()->waitIdle();

  std::vector<gpubench::Result> skia_results;
  std::string skia_name = "skia";
  if (with_skia) {
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    skia_results = runSkia(self, argc, argv, skia_name);
  }

  // GPU busy share at the paced rate: what a utilization graph would show for the renderer
  // alone, at this GPU's clocks.
  const double rate = options.fps > 0.0 ? options.fps : 0.0;
  std::printf("\n%-8s | %-21s | %-21s | %s\n", "", "GPU ms/frame", "CPU ms/frame", rate > 0.0 ? "GPU busy at this rate" : "");
  std::printf("%-8s | %8s %8s %4s | %8s %8s %4s | %8s %8s\n", "scene", "regfx", "skia", "x", "regfx", "skia", "x", rate > 0.0 ? "regfx" : "", rate > 0.0 ? "skia" : "");
  double gpu_ratio_log = 0.0, cpu_ratio_log = 0.0;
  int compared = 0;
  for (const gpubench::Result& r : regfx_results) {
    const gpubench::Result* s = nullptr;
    for (const gpubench::Result& candidate : skia_results) {
      if (candidate.scene == r.scene) {
        s = &candidate;
      }
    }
    std::printf("%-8s | %8.4f ", r.scene.c_str(), r.gpu_ms);
    if (s) {
      std::printf("%8.4f %4.1f | %8.3f %8.3f %4.1f", s->gpu_ms, s->gpu_ms / std::max(r.gpu_ms, 1e-6), r.cpu_ms, s->cpu_ms, s->cpu_ms / std::max(r.cpu_ms, 1e-6));
      if (r.gpu_ms > 0.0 && s->gpu_ms > 0.0) {
        gpu_ratio_log += std::log(s->gpu_ms / r.gpu_ms);
        cpu_ratio_log += std::log(s->cpu_ms / std::max(r.cpu_ms, 1e-6));
        compared++;
      }
    } else {
      std::printf("%8s %4s | %8.3f %8s %4s", "-", "-", r.cpu_ms, "-", "-");
    }
    if (rate > 0.0) {
      std::printf(" | %7.2f%% ", r.gpu_ms * rate * 0.1);
      if (s) {
        std::printf("%7.2f%%", s->gpu_ms * rate * 0.1);
      }
    }
    std::printf("\n");
  }
  if (compared > 0) {
    std::printf("geometric mean: %s takes %.2fx the GPU time and %.2fx the CPU time of regfx\n", skia_name.c_str(),
                std::exp(gpu_ratio_log / compared), std::exp(cpu_ratio_log / compared));
  }
  return 0;
}
