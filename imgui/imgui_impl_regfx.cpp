#include "imgui_impl_regfx.h"

#include <regfx/context.hpp>
#include <algorithm>
#include <vector>

namespace regfx {

struct VertexData {
  ImVec2 aPos;
  ImVec2 aUV;
  ImVec4 aColor;
};

struct UniformData {
  ImVec2 uScale;
  ImVec2 uTranslate;
};

struct ImGui_ImplRegfx_Data {
  Context* context;
  Arc<Program> program = {};
  Arc<Sampler> sampler = {};
  std::vector<VertexData> vertex_data; // the vertices of a draw list, as the shader takes them

  explicit ImGui_ImplRegfx_Data(Context* context_in) : context(context_in) {}
};

static ImGui_ImplRegfx_Data* ImGui_ImplRegfx_GetBackendData() {
  return ImGui::GetCurrentContext() ? static_cast<ImGui_ImplRegfx_Data*>(
                   ImGui::GetIO().BackendRendererUserData) : nullptr;
}

static void ImGui_ImplRegfx_DestroyTexture(ImTextureData* tex) {
  if (auto* rg_texture = static_cast<Arc<Texture>*>(tex->BackendUserData)) {
    delete rg_texture;
  }
  tex->SetTexID(ImTextureID_Invalid);
  tex->SetStatus(ImTextureStatus_Destroyed);
  tex->BackendUserData = nullptr;
}

void ImGui_ImplRegfx_UpdateTexture(ImTextureData* tex, CommandBuffer* cmd, Fence* fence) {
  auto* bd = ImGui_ImplRegfx_GetBackendData();
  if (!bd) return;

  if (tex->Status == ImTextureStatus_WantCreate) {
    IM_ASSERT(tex->TexID == ImTextureID_Invalid && tex->BackendUserData == nullptr);
    IM_ASSERT(tex->Format == ImTextureFormat_RGBA32);

    TextureDesc desc;
    desc.size.width = tex->Width;
    desc.size.height = tex->Height;
    desc.pixel_format = PixelFormat::R8G8B8A8Unorm;
    desc.label = "ImGui Texture";

    Arc<Texture> rg_texture = bd->context->getDevice()->createTexture(std::move(desc));
    if (!rg_texture) {
      tex->SetStatus(ImTextureStatus_Destroyed);
      return;
    }

    tex->SetTexID(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(rg_texture.get())));
    tex->BackendUserData = new Arc<Texture>(rg_texture);

    bd->context->uploadTextureRegion(rg_texture.get(), 0, 0, Size { static_cast<uint32_t>(tex->Width), static_cast<uint32_t>(tex->Height) }, ByteView(static_cast<const uint8_t*>(tex->GetPixels()), tex->GetSizeInBytes()), tex->GetPitch(), cmd, fence);
    tex->SetStatus(ImTextureStatus_OK);
  }

  if (tex->Status == ImTextureStatus_WantUpdates) {
    auto* rg_texture = static_cast<Arc<Texture>*>(tex->BackendUserData);
    const uint8_t* base_ptr = static_cast<const uint8_t*>(tex->GetPixels());
    size_t total_size = tex->GetSizeInBytes();

    for (const ImTextureRect& r : tex->Updates) {
      const uint8_t* pixels_ptr = static_cast<const uint8_t*>(tex->GetPixelsAt(r.x, r.y));
      size_t offset = pixels_ptr - base_ptr;
      size_t remaining_size = total_size - offset;

      bd->context->uploadTextureRegion(
          rg_texture->get(),
          r.x, r.y,
          {r.w, r.h},
          ByteView(pixels_ptr, remaining_size),
          tex->GetPitch(),
          cmd, fence
      );
    }
    tex->SetStatus(ImTextureStatus_OK);
  }

  if (tex->Status == ImTextureStatus_WantDestroy) {
    ImGui_ImplRegfx_DestroyTexture(tex);
  }
}

bool ImGui_ImplRegfx_Init(Context* context, Resources resources, ErrorCallback error_callback) {
  if (!context) return false;

  ImGuiIO& io = ImGui::GetIO();
  IM_ASSERT(io.BackendRendererUserData == nullptr && "Already initialized a renderer backend!");

  auto* bd = new ImGui_ImplRegfx_Data(context);
  io.BackendRendererName = "imgui_impl_regfx";
  io.BackendRendererUserData = reinterpret_cast<void*>(bd);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  // Draw commands may start anywhere in the vertices of their list (ImDrawCmd::VtxOffset):
  // a list is not split at 64K vertices for the 16-bit indices.
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

  bd->program = context->createRenderProgram(resources, error_callback, "imgui.vert.rgsh", "imgui.frag.rgsh", "ImGui Shader");
  bd->sampler = context->getSampler(FilterMode::Linear);
  if (!bd->program || !bd->sampler) {
    // The reason went to error_callback (imgui.*.rgsh missing from the resources, most likely).
    io.BackendRendererName = nullptr;
    io.BackendRendererUserData = nullptr;
    io.BackendFlags &= ~(ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset);
    delete bd;
    return false;
  }

  return true;
}

void ImGui_ImplRegfx_Shutdown() {
  auto* bd = ImGui_ImplRegfx_GetBackendData();
  IM_ASSERT(bd != nullptr && "No renderer backend to shutdown, or already shutdown?");
  if (!bd) return;

  ImGuiIO& io = ImGui::GetIO();
  ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();

  io.BackendRendererName = nullptr;
  io.BackendRendererUserData = nullptr;
  io.BackendFlags &= ~(ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset);
  platform_io.ClearRendererHandlers();

  for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
    if (tex->RefCount == 1) {
      ImGui_ImplRegfx_DestroyTexture(tex);
    }
  }

  delete bd;
}

void ImGui_ImplRegfx_Update(ImDrawData* draw_data, CommandBuffer* cmd, Fence* fence) {
  if (draw_data->Textures != nullptr) {
    for (ImTextureData* tex : *draw_data->Textures) {
      if (tex->Status != ImTextureStatus_OK) {
        ImGui_ImplRegfx_UpdateTexture(tex, cmd, fence);
      }
    }
  }
}

/// The vertices and indices of a frame go to the frame's transient memory of the context. A
/// buffer of the backend's own, written again every frame, would be written while the GPU
/// may still be drawing the frame before from it: when the counts change, that frame reads
/// the new bytes at the old offsets and draws garbage for a frame. (On a swapchain that makes
/// the CPU wait for the previous frame before it acquires the next image that never shows.)
void ImGui_ImplRegfx_RenderDrawData(ImDrawData* draw_data, RenderPassEncoder* render_pass, PixelFormat format) {
  auto* bd = ImGui_ImplRegfx_GetBackendData();
  IM_ASSERT(bd != nullptr && "Did you call ImGui_ImplRegfx_Init()?");

  if (!bd || !render_pass || draw_data->CmdListsCount == 0 || draw_data->TotalVtxCount == 0 || draw_data->TotalIdxCount == 0) return;

  const ImVec2 fb_scale = draw_data->FramebufferScale;
  const ImVec2 fb_size(draw_data->DisplaySize.x * fb_scale.x, draw_data->DisplaySize.y * fb_scale.y);
  if (fb_size.x <= 0.0f || fb_size.y <= 0.0f) return;

  Context* context = bd->context;
  TransientBuffer& vertex_memory = context->getTransientVertexBuffer();
  TransientBuffer& index_memory = context->getTransientIndexBuffer();

  ColorAttachmentDesc color_desc;
  color_desc.pixel_format = format;
  color_desc.blending_enabled = true;
  color_desc.src_color_blend_factor = BlendFactor::SrcAlpha;
  color_desc.dst_color_blend_factor = BlendFactor::OneMinusSrcAlpha;
  color_desc.color_blend_op = BlendOp::Add;
  color_desc.src_alpha_blend_factor = BlendFactor::One;
  color_desc.dst_alpha_blend_factor = BlendFactor::OneMinusSrcAlpha;
  color_desc.alpha_blend_op = BlendOp::Add;

  const Arc<Pipeline> pipeline = context->getPipelineCache().getPipeline(RenderPipelineDesc {
      .program = bd->program,
      .color_desc = color_desc,
      .primitive_mode = PrimitiveMode::Triangle,
  });
  // DisplayPos is the top left of the display (not 0 with multiple viewports).
  UniformData uniform_data;
  uniform_data.uScale = ImVec2(2.0f / draw_data->DisplaySize.x, -2.0f / draw_data->DisplaySize.y);
  uniform_data.uTranslate = ImVec2(-1.0f - draw_data->DisplayPos.x * uniform_data.uScale.x,
                                   1.0f - draw_data->DisplayPos.y * uniform_data.uScale.y);
  const BufferView uniform = context->getTransientUniformBuffer().emplaceUniform(uniform_data);

  // What every command shares: set once, and again after a callback that asks for it.
  auto setup_render_state = [&] {
    render_pass->setPipeline(pipeline);
    Viewport viewport;
    viewport.x = 0;
    viewport.y = 0;
    viewport.width = fb_size.x;
    viewport.height = fb_size.y;
    render_pass->setViewport(viewport);
    render_pass->bindUniform(0, uniform);
    render_pass->setIndexType(sizeof(ImDrawIdx) == 2 ? IndexType::UInt16 : IndexType::UInt32);
  };
  setup_render_state();

  const ImVec2 clip_off = draw_data->DisplayPos;
  auto& vtx_data = bd->vertex_data;

  for (const ImDrawList* draw_list : draw_data->CmdLists) {
    if (draw_list->VtxBuffer.Size == 0 || draw_list->IdxBuffer.Size == 0) continue;

    vtx_data.clear();
    vtx_data.reserve(static_cast<size_t>(draw_list->VtxBuffer.Size));
    for (const ImDrawVert& v : draw_list->VtxBuffer) {
      const ImVec4 color = ImGui::ColorConvertU32ToFloat4(v.col);
      vtx_data.push_back({{v.pos.x, v.pos.y}, {v.uv.x, v.uv.y}, {color.x, color.y, color.z, color.w}});
    }
    const BufferView vertices = vertex_memory.emplace(
        ByteView(reinterpret_cast<const uint8_t*>(vtx_data.data()), vtx_data.size() * sizeof(VertexData)));
    const BufferView indices = index_memory.emplace(
        ByteView(reinterpret_cast<const uint8_t*>(draw_list->IdxBuffer.Data), static_cast<size_t>(draw_list->IdxBuffer.size_in_bytes())));
    // (No memory for them: the list is not drawn.)
    if (!vertices.buffer || !indices.buffer) continue;

    for (const ImDrawCmd& cmd : draw_list->CmdBuffer) {
      if (cmd.UserCallback) {
        // (A marker, not a function.)
        if (cmd.UserCallback == ImDrawCallback_ResetRenderState) {
          setup_render_state();
        } else {
          cmd.UserCallback(draw_list, &cmd);
        }
        continue;
      }

      // The clip rectangle in framebuffer pixels, inside the framebuffer.
      const float clip_min_x = std::max((cmd.ClipRect.x - clip_off.x) * fb_scale.x, 0.0f);
      const float clip_min_y = std::max((cmd.ClipRect.y - clip_off.y) * fb_scale.y, 0.0f);
      const float clip_max_x = std::min((cmd.ClipRect.z - clip_off.x) * fb_scale.x, fb_size.x);
      const float clip_max_y = std::min((cmd.ClipRect.w - clip_off.y) * fb_scale.y, fb_size.y);
      if (clip_max_x <= clip_min_x || clip_max_y <= clip_min_y || cmd.ElemCount == 0) continue;

      Scissor scissor;
      scissor.x = static_cast<uint16_t>(clip_min_x);
      scissor.y = static_cast<uint16_t>(clip_min_y);
      scissor.width = static_cast<uint16_t>(clip_max_x - clip_min_x);
      scissor.height = static_cast<uint16_t>(clip_max_y - clip_min_y);
      render_pass->setScissor(scissor);

      if (cmd.GetTexID()) {
        // A texture of ImGui's own keeps its Arc in BackendUserData; one of the application
        // (ImGui::Image) is an ImTextureID that points to an Arc<Texture>.
        const ImTextureData* tex_data = cmd.TexRef._TexData;
        const auto* texture = tex_data ? static_cast<const Arc<Texture>*>(tex_data->BackendUserData)
                                       : reinterpret_cast<const Arc<Texture>*>(static_cast<intptr_t>(cmd.TexRef._TexID));
        if (!texture || !*texture) continue;
        render_pass->bindTexture(1, *texture);
        render_pass->bindSampler(1, bd->sampler);
      }

      BufferView vertex_view = vertices;
      vertex_view.range.offset += static_cast<size_t>(cmd.VtxOffset) * sizeof(VertexData);
      vertex_view.range.length -= static_cast<size_t>(cmd.VtxOffset) * sizeof(VertexData);
      render_pass->setVertexBuffer(std::move(vertex_view));

      BufferView index_view = indices;
      index_view.range.offset += static_cast<size_t>(cmd.IdxOffset) * sizeof(ImDrawIdx);
      index_view.range.length = static_cast<size_t>(cmd.ElemCount) * sizeof(ImDrawIdx);
      render_pass->setIndexBuffer(std::move(index_view));
      render_pass->setElementCount(cmd.ElemCount);

      render_pass->draw();
    }
  }
}

} // namespace regfx
