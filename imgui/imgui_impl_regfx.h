#pragma once

#include "imgui.h"

#include <regfx/backend.hpp>

namespace regfx {

class Context;
class RenderPassEncoder;
struct Resources;
struct ErrorCallback;

/// False when the ImGui shaders (imgui.vert.rgsh, imgui.frag.rgsh) cannot be loaded from
/// `resources`; the backend is then not installed.
///
/// A texture of the application is passed to ImGui as a pointer to its Arc:
/// `ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(&arc_texture)), size)`.
/// The Arc has to stay alive and in place until the frame is rendered.
IMGUI_IMPL_API bool ImGui_ImplRegfx_Init(Context* context, Resources resources, ErrorCallback error_callback);

IMGUI_IMPL_API void ImGui_ImplRegfx_Shutdown();

IMGUI_IMPL_API void ImGui_ImplRegfx_Update(ImDrawData* draw_data, CommandBuffer* cmd, Fence* fence);

/// Records `draw_data` into `render_pass`, whose target has `format`. Its vertices, indices
/// and uniforms go to the transient memory of the context: Context::resetTransientsBuffers()
/// is to be called once the frame is submitted, as with a Canvas.
IMGUI_IMPL_API void ImGui_ImplRegfx_RenderDrawData(ImDrawData* draw_data, RenderPassEncoder* render_pass, PixelFormat format);

} // namespace regfx
