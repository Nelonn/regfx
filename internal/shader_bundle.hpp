#pragma once

// The rgsh file: the compiled stages of one shader, one per backend, and what the backends need
// to know of it (bindings, vertex inputs). Written by rgshader, read by regfx.
//
// Every number is little-endian; a string or a byte array is a u32 length and its bytes.
//
//   file      = "RGSH" u32:version u32:stage_count stage*
//   stage     = u8:target u32:payload_size payload
//   payload   = u8:shader_stage str:entrypoint
//               u32:geometry_stride u32:instance_stride u32:local_size_x u32:local_size_y u32:local_size_z
//               u32:count uniform*  u32:count texture*  u32:count storage_buffer*  u32:count attribute*
//               bytes:code
//   uniform, texture, storage_buffer = str:name u32:set u32:binding u32:size (0 for a texture)
//   attribute = u32:location u8:format u32:offset u8:normalized u8:binding
//
// A reader skips the stages of targets it does not know (by payload_size), so new targets can
// be added without a new version.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace regfx::shader {

inline constexpr std::array<uint8_t, 4> BUNDLE_MAGIC = {'R', 'G', 'S', 'H'};
inline constexpr uint32_t BUNDLE_VERSION = 1;

enum class ShaderStage : uint8_t {
  Vertex,
  Fragment,
  Compute,
};

/// The index of a stage in a Bundle.
enum class Target : uint8_t {
  OpenGL,
  OpenGLES3,
  D3D12,
  MetalMac,
  MetalIOS,
  MetalIOSSimulator,
  Vulkan,
  /// WGSL source text. Its textures sit at the binding of the combined image sampler of the
  /// other targets, their samplers at that binding + 32 (WEBGPU_SAMPLER_BINDING_OFFSET).
  WebGPU,
};
inline constexpr size_t TARGET_COUNT = 8;

enum class InputFormat : uint8_t {
  Float, Float2, Float3, Float4,
  Int,   Int2,   Int3,   Int4,
  UInt,  UInt2,  UInt3,  UInt4,
};
inline constexpr size_t INPUT_FORMAT_COUNT = 12;

enum class VertexBinding : uint8_t {
  Geometry,
  Instance,
};

/// A uniform buffer, a combined image sampler or a storage buffer.
struct Resource {
  std::string_view name;
  uint32_t set = 0;
  uint32_t binding = 0;
  uint32_t size = 0; // of the block; 0 for a texture
};

struct VertexAttribute {
  uint32_t location = 0;
  InputFormat format = InputFormat::Float;
  uint32_t offset = 0;
  bool normalized = false;
  VertexBinding binding = VertexBinding::Geometry;
};

/// Its strings and code are views: into the file it was read from, or into whatever the writer
/// keeps alive until writeBundle returns.
struct Stage {
  ShaderStage stage = ShaderStage::Vertex;
  std::string_view entrypoint; // "main" for OpenGL
  uint32_t geometry_stride = 0;
  uint32_t instance_stride = 0;
  std::array<uint32_t, 3> local_size = {0, 0, 0}; // compute only
  std::vector<Resource> uniforms;
  std::vector<Resource> textures;
  std::vector<Resource> storage_buffers;
  std::vector<VertexAttribute> attributes;
  std::span<const uint8_t> code;
};

using Bundle = std::array<std::optional<Stage>, TARGET_COUNT>;

inline auto stageOf(Bundle& bundle, Target target) -> std::optional<Stage>& { return bundle[static_cast<size_t>(target)]; }
inline auto stageOf(const Bundle& bundle, Target target) -> const std::optional<Stage>& { return bundle[static_cast<size_t>(target)]; }

namespace detail {

class Writer {
public:
  void u8(uint8_t v) { out.push_back(v); }
  void u32(uint32_t v) {
    for (int i = 0; i < 4; i++) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  void bytes(std::span<const uint8_t> v) {
    u32(static_cast<uint32_t>(v.size()));
    out.insert(out.end(), v.begin(), v.end());
  }
  void str(std::string_view v) { bytes({reinterpret_cast<const uint8_t*>(v.data()), v.size()}); }
  void patchU32(size_t at, uint32_t v) {
    for (int i = 0; i < 4; i++) out[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }

  std::vector<uint8_t> out;
};

/// Fails (and stays failed) on reading past the end instead of throwing.
class Reader {
public:
  explicit Reader(std::span<const uint8_t> data) : data(data) {}

  auto ok() const -> bool { return !failed; }
  auto atEnd() const -> bool { return pos == data.size(); }

  auto take(size_t n) -> std::span<const uint8_t> {
    if (failed || data.size() - pos < n) {
      failed = true;
      return {};
    }
    auto result = data.subspan(pos, n);
    pos += n;
    return result;
  }
  auto u8() -> uint8_t {
    auto b = take(1);
    return b.empty() ? 0 : b[0];
  }
  auto u32() -> uint32_t {
    auto b = take(4);
    if (b.empty()) return 0;
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
  }
  auto bytes() -> std::span<const uint8_t> { return take(u32()); }
  auto str() -> std::string_view {
    auto b = bytes();
    return {reinterpret_cast<const char*>(b.data()), b.size()};
  }
  /// A count of items at least `min_item_size` bytes each: one the rest of the data cannot hold
  /// fails here, before a vector is sized by it.
  auto count(size_t min_item_size) -> uint32_t {
    const uint32_t n = u32();
    if (failed || n > (data.size() - pos) / min_item_size) {
      failed = true;
      return 0;
    }
    return n;
  }
  void fail() { failed = true; }

private:
  std::span<const uint8_t> data;
  size_t pos = 0;
  bool failed = false;
};

inline void writeResources(Writer& w, const std::vector<Resource>& items) {
  w.u32(static_cast<uint32_t>(items.size()));
  for (const Resource& r : items) {
    w.str(r.name);
    w.u32(r.set);
    w.u32(r.binding);
    w.u32(r.size);
  }
}

inline auto readResources(Reader& r, std::vector<Resource>& items) -> bool {
  const uint32_t n = r.count(16);
  items.resize(n);
  for (Resource& item : items) {
    item.name = r.str();
    item.set = r.u32();
    item.binding = r.u32();
    item.size = r.u32();
  }
  return r.ok();
}

inline auto readStage(std::span<const uint8_t> payload) -> std::optional<Stage> {
  Reader r(payload);
  Stage s;
  const uint8_t stage = r.u8();
  if (stage > static_cast<uint8_t>(ShaderStage::Compute)) return std::nullopt;
  s.stage = static_cast<ShaderStage>(stage);
  s.entrypoint = r.str();
  s.geometry_stride = r.u32();
  s.instance_stride = r.u32();
  for (uint32_t& v : s.local_size) v = r.u32();
  if (!readResources(r, s.uniforms) || !readResources(r, s.textures) || !readResources(r, s.storage_buffers)) return std::nullopt;
  s.attributes.resize(r.count(11));
  for (VertexAttribute& a : s.attributes) {
    a.location = r.u32();
    const uint8_t format = r.u8();
    a.offset = r.u32();
    const uint8_t normalized = r.u8();
    const uint8_t binding = r.u8();
    if (format >= INPUT_FORMAT_COUNT || normalized > 1 || binding > static_cast<uint8_t>(VertexBinding::Instance)) return std::nullopt;
    a.format = static_cast<InputFormat>(format);
    a.normalized = normalized != 0;
    a.binding = static_cast<VertexBinding>(binding);
  }
  s.code = r.bytes();
  if (!r.ok() || !r.atEnd()) return std::nullopt;
  return s;
}

} // namespace detail

inline auto writeBundle(const Bundle& bundle) -> std::vector<uint8_t> {
  detail::Writer w;
  w.out.insert(w.out.end(), BUNDLE_MAGIC.begin(), BUNDLE_MAGIC.end());
  w.u32(BUNDLE_VERSION);
  uint32_t count = 0;
  for (const auto& stage : bundle) count += stage.has_value();
  w.u32(count);
  for (size_t target = 0; target < bundle.size(); target++) {
    const auto& s = bundle[target];
    if (!s) continue;
    w.u8(static_cast<uint8_t>(target));
    const size_t size_at = w.out.size();
    w.u32(0);
    const size_t begin = w.out.size();
    w.u8(static_cast<uint8_t>(s->stage));
    w.str(s->entrypoint);
    w.u32(s->geometry_stride);
    w.u32(s->instance_stride);
    for (uint32_t v : s->local_size) w.u32(v);
    detail::writeResources(w, s->uniforms);
    detail::writeResources(w, s->textures);
    detail::writeResources(w, s->storage_buffers);
    w.u32(static_cast<uint32_t>(s->attributes.size()));
    for (const VertexAttribute& a : s->attributes) {
      w.u32(a.location);
      w.u8(static_cast<uint8_t>(a.format));
      w.u32(a.offset);
      w.u8(a.normalized ? 1 : 0);
      w.u8(static_cast<uint8_t>(a.binding));
    }
    w.bytes(s->code);
    w.patchU32(size_at, static_cast<uint32_t>(w.out.size() - begin));
  }
  return std::move(w.out);
}

/// Nothing when `data` is not a whole, well-formed rgsh file. The stages view `data`.
inline auto readBundle(std::span<const uint8_t> data) -> std::optional<Bundle> {
  detail::Reader r(data);
  const auto magic = r.take(BUNDLE_MAGIC.size());
  if (!r.ok() || std::memcmp(magic.data(), BUNDLE_MAGIC.data(), BUNDLE_MAGIC.size()) != 0) return std::nullopt;
  if (r.u32() != BUNDLE_VERSION) return std::nullopt;
  const uint32_t count = r.count(5);
  Bundle bundle;
  for (uint32_t i = 0; i < count; i++) {
    const uint8_t target = r.u8();
    const auto payload = r.bytes();
    if (!r.ok()) return std::nullopt;
    if (target >= TARGET_COUNT) continue; // a target of a newer writer
    if (bundle[target]) return std::nullopt;
    bundle[target] = detail::readStage(payload);
    if (!bundle[target]) return std::nullopt;
  }
  if (!r.ok() || !r.atEnd()) return std::nullopt;
  return bundle;
}

} // namespace regfx::shader
