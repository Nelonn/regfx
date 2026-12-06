#include <array>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <regfx/canvas.hpp>
#include <regfx/context.hpp>
#include <regfx/ftmgr.hpp>
#include <unordered_map>
#include <vector>
#include <memory>
#include <SDL3/SDL.h>

#if defined(REGFX_EXAMPLE_RENDERDOC)
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "renderdoc_app.h"
#endif

#include "shaders.hpp"
#include "graphics_context.hpp"
#include "zoom.hpp"
#include "svg_demo.hpp"
#include "typography_demo.hpp"
#include "effects_demo.hpp"
#if defined(REGFX_VIDEO)
#include "video_demo.hpp"
#endif

#include "sprite.cpp"

#if defined(REGFX_EXAMPLE_RENDERDOC)
RENDERDOC_API_1_1_2* rdoc_api = nullptr;
#endif

#if defined(REGFX_EXAMPLE_IMGUI)
#include <imgui_impl_sdl3.h>
#include <imgui_impl_regfx.h>
#include <imgui.h>
#endif

using namespace regfx;

void regfx_error_callback(void* context, std::string_view str) {
  std::cerr << "regfx error: " << str << std::endl;
}

auto regfx_shader_loader(void* context, std::string_view res_name, uint8_t* buffer) -> size_t {
  static const std::unordered_map file_map_unordered(shaders::file_map.begin(), shaders::file_map.end());
  auto it = file_map_unordered.find(res_name);
  if (it == file_map_unordered.end()) {
    return 0;
  }
  size_t size = it->second.size;
  if (!buffer) return size;
  memcpy(buffer, it->second.data, size);
  return size;
}

auto loadFile(std::string_view file_name) -> std::vector<uint8_t> {
  std::filesystem::path font_path(file_name);
  if (std::filesystem::exists(font_path)) {
    std::ifstream file(font_path, std::ios::binary | std::ios::ate);
    if (file) {
      auto size = file.tellg();
      file.seekg(0, std::ios::beg);
      std::vector<uint8_t> buffer(size);
      file.read(reinterpret_cast<char*>(buffer.data()), size);
      file.close();
      return std::move(buffer);
    }
  }
  return {};
}

static constexpr std::string_view GRAPHICS_NAMES[] = {
    "Graphics: OpenGL",
    "Graphics: OpenGL ES",
    "Graphics: DirectX12",
    "Graphics: Metal",
    "Graphics: Vulkan",
};

static ZoomState ZOOM_STATE;

template <class F>
struct Defer {
  F f;
  explicit Defer(F&& f) : f(std::forward<F>(f)) {}
  ~Defer() { f(); }
};

template <class F>
auto defer(F&& f) -> Defer<F> {
  return Defer<F>(std::forward<F>(f));
}

#define CONCAT_IMPL(x, y) x##y
#define CONCAT(x, y) CONCAT_IMPL(x, y)
#define DEFER(code) auto CONCAT(_defer_, __LINE__) = defer([&](){ code; })

auto main(int argc, char** argv) -> int {
#if defined(__APPLE__)
  ScopedAutoreleasePool pool;
#endif

#if defined(REGFX_EXAMPLE_RENDERDOC)
#if defined(_WIN32)
  if (HMODULE mod = GetModuleHandleA("renderdoc.dll")) {
    pRENDERDOC_GetAPI RENDERDOC_GetAPI = (pRENDERDOC_GetAPI)GetProcAddress(mod, "RENDERDOC_GetAPI");
    int ret = RENDERDOC_GetAPI(eRENDERDOC_API_Version_1_1_2, (void**)&rdoc_api);
    if (ret != 1) {
      rdoc_api = nullptr;
    }
  }
#else
  if (void* mod = dlopen("librenderdoc.so", RTLD_NOW | RTLD_NOLOAD)) {
    pRENDERDOC_GetAPI RENDERDOC_GetAPI = (pRENDERDOC_GetAPI)dlsym(mod, "RENDERDOC_GetAPI");
    int ret = RENDERDOC_GetAPI(eRENDERDOC_API_Version_1_1_2, (void**)&rdoc_api);
    if (ret != 1) {
      rdoc_api = nullptr;
    }
  }
#endif
#endif

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    SDL_Log("SDL_Init: %s\n", SDL_GetError());
    return 1;
  }

  DEFER(SDL_Quit());

  GraphicsAPI graphics = GraphicsAPI::OpenGL;
  SvgDemo svg_demo;
  std::string svg_file;
  bool video_mode = false;
  bool text_demo = true;
  bool effects_demo_enabled = true;
  GraphicsOptions graphics_options;
  for (int i = 1; i < argc; i++) {
    std::string_view arg(argv[i]);
    if (arg == "--gles") {
      graphics = GraphicsAPI::OpenGLES;
    } else if (arg == "--d3d12") {
      graphics = GraphicsAPI::D3D12;
    } else if (arg == "--metal") {
      graphics = GraphicsAPI::Metal;
    } else if (arg == "--vulkan") {
      graphics = GraphicsAPI::Vulkan;
    } else if (arg == "--svg") {
      if (++i == argc) { std::cerr << "--svg requires a file path\n"; return 1; }
      svg_file = argv[i];
    }
    else if (arg == "--video") {
      video_mode = true;
    } else if (arg == "--no-text-demo") {
      text_demo = false;
    } else if (arg == "--no-effects-demo") {
      effects_demo_enabled = false;
    } else if (arg == "--gpuvalidation") {
      graphics_options.validation = true;
    } else if (arg == "--gpuav") {
      graphics_options.validation = true;
      graphics_options.gpu_validation = true;
    }
  }
  if (graphics_options.validation && graphics != GraphicsAPI::D3D12) {
    std::cerr << "--gpuvalidation / --gpuav only work with --d3d12 so far\n";
  }

  if (!svg_file.empty() && !svg_demo.load(svg_file)) return 1;

  GraphicsContext::ApplyAttributes(graphics);

  SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (graphics == GraphicsAPI::OpenGL || graphics == GraphicsAPI::OpenGLES) {
    flags |= SDL_WINDOW_OPENGL;
  }
  if (graphics == GraphicsAPI::Vulkan) {
    flags |= SDL_WINDOW_VULKAN;
  }
  if (graphics == GraphicsAPI::Metal) {
    flags |= SDL_WINDOW_METAL;
  }

  SDL_Window* window = SDL_CreateWindow("REGFX+SDL3 Example", 1400, 860, flags);
  if (!window) return 1;
  DEFER(SDL_DestroyWindow(window));
  SDL_ShowWindow(window);

  auto ctx = GraphicsContext::Create(graphics, graphics_options);
  if (!ctx) {
    fprintf(stderr, "Failed to create GraphicsContext\n");
    return 1;
  }
  auto* rg_device = ctx->getDevice();
  auto swap_chain = ctx->createSwapChain(window);

  fprintf(stdout, "%s\n", rg_device->getDeviceName().c_str());

  std::unique_ptr<Context> rg_context(Context::Create(rg_device));
  if (!rg_context->createObjects({nullptr, regfx_shader_loader}, {nullptr, regfx_error_callback})) {
    return 1;
  }
  rg_device->getGraphicsQueue()->waitIdle();

#if defined(REGFX_VIDEO)
  std::unique_ptr<VideoDemo> video_demo;
  if (video_mode) {
    video_demo = VideoDemo::Create(rg_context.get(), {nullptr, regfx_shader_loader}, {nullptr, regfx_error_callback});
    if (!video_demo) {
      std::cerr << "Failed to create video demo" << std::endl;
      return 1;
    }
    rg_device->getGraphicsQueue()->waitIdle();
  }
#else
  (void)video_mode;
#endif

  std::unique_ptr<FtLibrary> ft_library = std::make_unique<FtLibrary>();
  std::unique_ptr<FontManager> font_mgr = std::make_unique<FontManager>(ft_library.get(), rg_device);
  rg_context->setFontManager(font_mgr.get());
  std::unique_ptr<TypographyDemo> typography_demo;
  if (text_demo) {
    typography_demo = std::make_unique<TypographyDemo>(font_mgr.get());
  }
  std::unique_ptr<EffectsDemo> effects_demo;
  if (effects_demo_enabled) {
    effects_demo = std::make_unique<EffectsDemo>();
  }

#if defined(REGFX_EXAMPLE_IMGUI)
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO(); (void)io;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  io.IniFilename = nullptr;

  ImGui::StyleColorsDark();

  ImGui_ImplSDL3_InitForOther(window);
  ImGui_ImplRegfx_Init(rg_context.get(), {nullptr, regfx_shader_loader}, {nullptr, regfx_error_callback});

  bool show_demo_window = false;
#endif

  Arc<Drawable> drawable;
  {
    std::vector<uint8_t> buffer = loadFile(REGFX_EXAMPLE_ASSET_DIR "/test_drawable.svg");
    if (!buffer.empty()) {
      drawable = rg_context->createSvg(std::string_view(reinterpret_cast<const char*>(buffer.data()), buffer.size()));
    }
  }

  Arc<Typeface> font_face;

  constexpr static std::string_view STANDARD_FONT =
#if defined(_WIN32)
    R"(C:\Windows\Fonts\Arial.ttf)";
#elif (defined(__APPLE__) && TARGET_OS_MAC)
    R"(/System/Library/Fonts/SFNS.ttf)";
#elif defined(__linux__)
    R"(/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf)";
#else
    {};
#endif
  if (!STANDARD_FONT.empty()) {
    std::vector<uint8_t> buffer = loadFile(STANDARD_FONT);
    if (!buffer.empty()) {
      font_face = font_mgr->loadTypeface(buffer);
    }
  }

  Color bg_color {0, 0, 0, 1};

  TextureDesc sprite_desc;
  sprite_desc.pixel_format = PixelFormat::R8G8B8A8Unorm;
  sprite_desc.size.width = 8;
  sprite_desc.size.height = 8;
  auto sprite_tex = rg_context->createTexture(sprite_desc, sprite::sprite_rgba_data);
  auto sprite_picture = rg_context->createPicture(sprite_tex);

  FontMode font_mode = FontMode::Grayscale;
  //FontMode font_mode = FontMode::Subpixel;

  struct FrameData {
    Arc<CommandBuffer> buffer;
    Arc<Fence> fence;
    Arc<Texture> surface_texture;
  };

  uint8_t frame_index = 0;
  std::array<FrameData, 2> frames_data;
  frames_data[0].buffer = rg_device->createCommandBuffer();
  frames_data[0].fence = rg_device->createFence();
  frames_data[1].buffer = rg_device->createCommandBuffer();
  frames_data[1].fence = rg_device->createFence();

  int mouse_x = 0;
  int mouse_y = 0;
  bool should_quit = false;
#if defined(REGFX_EXAMPLE_RENDERDOC)
  bool capture_this_frame = false;
#endif
  while (!should_quit) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
#if defined(REGFX_EXAMPLE_IMGUI)
      ImGui_ImplSDL3_ProcessEvent(&event);
#endif
      switch (event.type) {
#if defined(REGFX_EXAMPLE_RENDERDOC)
        case SDL_EVENT_KEY_DOWN:
          if (event.key.key == SDLK_F11) {
            capture_this_frame = true;
          }
          break;
#endif
        case SDL_EVENT_DROP_FILE:
          if (event.drop.data && svg_demo.load(event.drop.data)) {
            ZOOM_STATE = {};
          }
          break;
        case SDL_EVENT_WINDOW_RESIZED:
          if (event.window.windowID == SDL_GetWindowID(window)) {
            swap_chain->resize(event.window.data1, event.window.data2);
          }
          break;
        case SDL_EVENT_MOUSE_MOTION:
          if (event.motion.state & SDL_BUTTON_MMASK) {
            ZOOM_STATE.translate_x += event.motion.xrel;
            ZOOM_STATE.target_translate_x += event.motion.xrel;
            ZOOM_STATE.translate_y += event.motion.yrel;
            ZOOM_STATE.target_translate_y += event.motion.yrel;
          }
          mouse_x = event.motion.x; mouse_y = event.motion.y;
          break;
        case SDL_EVENT_MOUSE_WHEEL: {
#if defined(REGFX_EXAMPLE_IMGUI)
          if (io.WantCaptureMouse) {
            break;
          }
#endif
          int ww, wh; SDL_GetWindowSizeInPixels(window, &ww, &wh);
          float ds = SDL_GetWindowDisplayScale(window);
          ZOOM_STATE.zoom(static_cast<float>(mouse_x), static_cast<float>(mouse_y), event.wheel.y, ww / ds, wh / ds);
        } break;
        case SDL_EVENT_QUIT: should_quit = true; break;
      }
    }

    rg_context->processEvents();

#if defined(REGFX_EXAMPLE_RENDERDOC)
    if (capture_this_frame && rdoc_api) {
      rdoc_api->StartFrameCapture(nullptr, nullptr);
    }
#endif

    frame_index = (frame_index + 1) % 2;
    auto& frame_data = frames_data[frame_index];
    frame_data.fence->wait(UINT64_MAX);
    frame_data.fence->reset();
    frame_data.surface_texture.reset();

#if defined(REGFX_EXAMPLE_IMGUI)
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    if (show_demo_window) {
      ImGui::ShowDemoWindow(&show_demo_window);
    }

    ImGui::Begin("Hello, world!");
    ImGui::Text("This is some useful text.");
    ImGui::Checkbox("Demo Window", &show_demo_window);
    ImGui::Text("Application average %.3f ms/frame (%.1f FPS)", 1000.0f / io.Framerate, io.Framerate);
    ImGui::End();

    ImGui::Render();
#endif

    Canvas canvas;
    canvas.setContext(rg_context.get());

    int display_w, display_h;
    SDL_GetWindowSizeInPixels(window, &display_w, &display_h);

    ZOOM_STATE.update(SDL_GetTicks() / 1000.0);

#if defined(__APPLE__)
    ScopedAutoreleasePool loop_pool;
#endif

    SwapChainAcquireResult acquire_result;
    if (!swap_chain->acquire(frame_index, acquire_result)) {
#if defined(__APPLE__)
#endif
      continue;
    }
    auto surface_texture = acquire_result.surface_texture;

    frame_data.buffer->reset();
    frame_data.buffer->begin();

#if defined(REGFX_EXAMPLE_IMGUI)
    ImGui_ImplRegfx_Update(ImGui::GetDrawData(), frame_data.buffer.get(), frame_data.fence.get());
#endif

    canvas.setSurface(surface_texture);

    float display_scale = SDL_GetWindowDisplayScale(window);
    canvas.scale(display_scale, display_scale);

    // Actual drawing
    if (svg_demo.active()) {
      canvas.clearColor(Color8(255, 255, 255));
      canvas.translate(ZOOM_STATE.translate_x, ZOOM_STATE.translate_y);
      canvas.scale(ZOOM_STATE.current_scale, ZOOM_STATE.current_scale);
      svg_demo.draw(canvas, display_w / display_scale, display_h / display_scale);
    } else {
      canvas.clearColor(bg_color);

      Paint paint;

      uint32_t canvas_state = canvas.save();
      paint.color = Color8(56, 55, 54);
      canvas.drawRect(paint, Rect::MakeXYWH(0, 0, (display_w / display_scale), 8 + 12 + 8));
      canvas.translate(8, 8);
      paint.color = Color8(255, 95, 87);
      canvas.drawCircle(paint, Point(6, 6), 6);
      paint.color = Color8(254, 188, 46);
      canvas.drawCircle(paint, Point(6 + 6 + 8 + 6, 6), 6);
      paint.color = Color8(40, 200, 64);
      canvas.drawCircle(paint, Point(6 + 6 + 8 + 6 + 6 + 8 + 6, 6), 6);
      canvas.restore(canvas_state);

      uint32_t pre_scissor = canvas.save();
      canvas.clipRoundedRect(RRect{Rect::MakeXYWH(30, 30, (display_w / display_scale) - 60, (display_h / display_scale) - 60), Rounding(40)});

      canvas.translate(ZOOM_STATE.translate_x, ZOOM_STATE.translate_y);
      canvas.scale(ZOOM_STATE.current_scale, ZOOM_STATE.current_scale);

      canvas.translate(200, 200);
      paint = {};
      paint.color_source.fill = Gradient {
        .end = {160, 90},
        .stop_count = 2,
        .colors = {
          Color8(56, 56, 228),
          Color8(142, 142, 252),
        },
      };
      canvas.drawRect(paint, Rect::MakeXYWH(0, 0, 160, 90));

      float time_sin = sinf((SDL_GetTicks() / 1000.0) * 2);
      paint = {};
      paint.color = Color8(229, 56, 56);
      paint.style = PaintStyle::Stroke;
      paint.stroke.width = std::abs(time_sin) * 20;
      canvas.drawRoundedRect(paint, {Rect::MakeXYWH(160 + std::abs(time_sin) * 40, 0, 160, 90), {time_sin * (90 / 2)}});

      Paint sprite_paint;
      sprite_paint.color_source.fill = TextureFill {
        .picture = sprite_picture,
        .sampling = FilterMode::Nearest,
      };
      canvas.drawRoundedRect(sprite_paint, {Rect::MakeXYWH(0, 110, 64, 64), {8}});

      paint = {};
      paint.color_source.fill = Gradient {
        .radial = true,
        .start = {25, 25},
        .end = {0, 0},
        .stop_count = 2,
        .colors = {
          Color8(56, 56, 228),
          Color8(142, 142, 252),
        },
      };
      canvas.drawCircle(paint, Point(120, 140), 25);

      if (drawable) {
        drawable->draw(canvas, Point(170, 140), Color8(255, 255, 255));
      }

      paint = {};
      paint.color = ColorHex("#FFFFFF");
      std::string_view test_text = "Test Text";
      Font font(font_face, 14);
      font.mode = font_mode;
      canvas.drawText(paint, font, {10, 10 + 10}, test_text);

      canvas.restore(pre_scissor);

      if (typography_demo) {
        const float logical_w = display_w / display_scale;
        const float column = std::min(560.0f, logical_w * 0.45f);
        typography_demo->draw(canvas, {logical_w - column - 50.0f, 50.0f}, column, SDL_GetTicks() / 1000.0f,
                              {mouse_x / display_scale, mouse_y / display_scale});
      }

      if (font_face) {
        paint = {};
        paint.color = ColorHex("#0ecc21");
        std::string_view graphics_name = GRAPHICS_NAMES[static_cast<uint8_t>(graphics)];
        Font font2(font_face, 18);
        font2.mode = font_mode;
        canvas.drawText(paint, font2, {8, 28 + 24}, graphics_name);
      }

      if (effects_demo) {
        Font demo_font(font_face, 14);
        demo_font.mode = font_mode;
        effects_demo->draw(canvas, {mouse_x / display_scale, mouse_y / display_scale}, SDL_GetTicks() / 1000.0f, demo_font);
      }
    }

    canvas.encodeCommands(frame_data.buffer.get());

#if defined(REGFX_VIDEO)
    if (video_demo && !svg_demo.active()) {
      video_demo->render(frame_data.buffer.get(), surface_texture, SDL_GetTicks() / 1000.0f);
    }
#endif

#if defined(REGFX_EXAMPLE_IMGUI)
    RenderPassDesc desc;
    desc.color_attachment.texture = surface_texture;
    desc.color_attachment.load_op = LoadOp::Load;
    auto* imgui_pass = frame_data.buffer->beginRenderPass(desc);
    ImGui_ImplRegfx_RenderDrawData(ImGui::GetDrawData(), imgui_pass, surface_texture->getDesc().pixel_format);
    frame_data.buffer->endRenderPass(imgui_pass);
#endif

    frame_data.buffer->end();
    rg_device->getGraphicsQueue()->submit(frame_data.buffer.get(), frame_data.fence.get());

    canvas.reset();

    rg_context->resetTransientsBuffers();
    swap_chain->present(true);
    frame_data.surface_texture = std::move(surface_texture);

#if defined(REGFX_EXAMPLE_RENDERDOC)
    if (capture_this_frame && rdoc_api) {
      rdoc_api->EndFrameCapture(nullptr, nullptr);
      capture_this_frame = false;
    }
#endif


  }

#if defined(REGFX_EXAMPLE_IMGUI)
  ImGui_ImplRegfx_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
#endif

#if defined(REGFX_VIDEO)
  rg_device->getGraphicsQueue()->waitIdle();
  video_demo.reset();
#endif
  rg_context.reset();
  ctx.reset();



  return 0;
}
