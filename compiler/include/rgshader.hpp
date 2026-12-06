#pragma once

#include <cstdint>
#include <string_view>
#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

namespace rgshader {

#if defined(_WIN32)
constexpr bool IS_WINDOWS = true;
#else
constexpr bool IS_WINDOWS = false;
#endif

#if defined(__APPLE__)
constexpr bool IS_APPLE = true;
#else
constexpr bool IS_APPLE = false;
#endif

enum class MetalTarget : uint8_t {
  MACOS,
  IOS,
  IOS_SIMULATOR,
};

struct Targets {
  bool gl = true;
  bool gles = true;
  bool vulkan = true;
  bool d3d12 = IS_WINDOWS;
  bool metal = IS_APPLE;
  /// WGSL, translated from SPIR-V by naga (https://github.com/gfx-rs/wgpu/tree/trunk/naga-cli).
  /// On by default only where a naga executable is found (CompileOptions::naga_path, the
  /// REGFX_NAGA environment variable or PATH); asked for by name, a missing naga is an error.
  bool webgpu = true;
  bool webgpu_explicit = false;
  MetalTarget metal_target = MetalTarget::MACOS;
};

/// In WGSL a texture and its sampler are two bindings. The texture keeps the binding of the
/// combined image sampler of the other targets, the sampler takes this much more.
constexpr uint32_t WEBGPU_SAMPLER_BINDING_OFFSET = 32;

enum class ShaderType : uint8_t {
  VERTEX = 0,
  FRAGMENT = 1,
  COMPUTE = 2,
};

struct CompileOptions {
  Targets targets = {};
  bool allow_opengl_compute = false;
  bool dump_msl = false;
  bool dump_wgsl = false;
  /// The naga executable; empty: $REGFX_NAGA, else `naga` from PATH.
  std::string naga_path = {};
  uint8_t instance_loc = 0; // zero means no instancing
  std::vector<std::string> include_dirs = {};
};

/// The naga executable CompileShader would run, empty if there is none.
auto FindNaga(const CompileOptions& options) -> std::string;

/// `bundle` with every stage that is missing from it taken from `previous` (both rgsh files).
/// Lets a host that cannot build some targets (D3D12 off Windows, Metal off macOS) add or
/// update the others without losing those.
auto MergeBundles(std::span<const uint8_t> bundle, std::span<const uint8_t> previous) -> std::vector<uint8_t>;

/// `bundle` (an rgsh file) with only the stages of the selected targets; Metal keeps all three
/// of its stages. Splits a bundle of every backend into the per-backend files of prebuilt/.
auto ExtractBundle(std::span<const uint8_t> bundle, const Targets& targets) -> std::vector<uint8_t>;

auto CompileShader(
    std::string_view source,
    ShaderType type,
    std::string_view filepath,
    const CompileOptions& options) -> std::vector<uint8_t>;

}
