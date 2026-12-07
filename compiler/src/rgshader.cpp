#include "rgshader.hpp"

#include <array>
#include <cstring>
#include <iostream>
#include <sstream>
#include <format>
#include <exec.hpp>
#include <tmp.hpp>
#include <shader_bundle.hpp>
#include <spirv-tools/optimizer.hpp>
#if defined(_WIN32)
#include <Windows.h>
#else
#include <dxc/WinAdapter.h>
#endif
#include <dxc/dxcapi.h>
#if defined(_WIN32)
#include <wrl/client.h>
#endif
#include <spirv_parser.hpp>
#include <spirv_glsl.hpp>
#include <spirv_hlsl.hpp>
#include <spirv_msl.hpp>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>

namespace rgshader {

constexpr std::array<std::string_view, 1> VULKAN_DEFINITIONS = {"REGFX_VULKAN=1"};
constexpr std::array<std::string_view, 1> DIRECTX_DEFINITIONS = {"REGFX_DIRECTX=1"};
constexpr std::array<std::string_view, 1> METAL_DEFINITIONS = {"REGFX_METAL=1"};
constexpr std::array<std::string_view, 1> OPENGL_DEFINITIONS = {"REGFX_OPENGL=1"};
constexpr std::array<std::string_view, 1> OPENGL_ES_DEFINITIONS = {"REGFX_OPENGL_ES=1"};
constexpr std::array<std::string_view, 1> WEBGPU_DEFINITIONS = {"REGFX_WEBGPU=1"};

#if defined(_WIN32)
template <typename T>
using ComPtr = Microsoft::WRL::ComPtr<T>;
template <typename T>
auto Raw(const ComPtr<T>& ptr) -> T* { return ptr.Get(); }
#else
template <typename T>
using ComPtr = CComPtr<T>;
template <typename T>
auto Raw(const ComPtr<T>& ptr) -> T* { return ptr.p; }
#endif

auto ToWide(std::string_view value) -> std::wstring {
  return std::wstring(value.begin(), value.end());
}

auto GetShaderProfile(ShaderType type) -> std::wstring {
  switch (type) {
    case ShaderType::VERTEX: return L"vs_6_0";
    case ShaderType::FRAGMENT: return L"ps_6_0";
    case ShaderType::COMPUTE: return L"cs_6_0";
    default: return L"vs_6_0";
  }
}

auto BlobToBytes(IDxcBlob* blob) -> std::vector<uint8_t> {
  const auto* data = static_cast<const uint8_t*>(blob->GetBufferPointer());
  return {data, data + blob->GetBufferSize()};
}

auto CompileHLSL(
    std::string_view source,
    ShaderType shader_type,
    bool spirv,
    bool generate_debug_info,
    std::span<const std::string_view> definitions,
    const std::vector<std::string>& include_dirs,
    std::string_view filepath) -> std::vector<uint8_t> {
  ComPtr<IDxcUtils> utils;
  ComPtr<IDxcCompiler3> compiler;
  ComPtr<IDxcIncludeHandler> include_handler;
  HRESULT hr = DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&utils));
  if (FAILED(hr)) {
    throw std::runtime_error("Failed to create DXC utils");
  }
  hr = DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler));
  if (FAILED(hr)) {
    throw std::runtime_error("Failed to create DXC compiler");
  }
  hr = utils->CreateDefaultIncludeHandler(&include_handler);
  if (FAILED(hr)) {
    throw std::runtime_error("Failed to create DXC include handler");
  }

  DxcBuffer source_buffer = {};
  source_buffer.Ptr = source.data();
  source_buffer.Size = source.size();
  source_buffer.Encoding = DXC_CP_UTF8;

  std::vector<std::wstring> arg_storage;
  arg_storage.emplace_back(ToWide(filepath));
  arg_storage.emplace_back(L"-E");
  arg_storage.emplace_back(L"main");
  arg_storage.emplace_back(L"-T");
  arg_storage.emplace_back(GetShaderProfile(shader_type));
  for (std::string_view definition : definitions) {
    arg_storage.emplace_back(L"-D");
    arg_storage.emplace_back(ToWide(definition));
  }
  arg_storage.emplace_back(L"-Wno-ignored-attributes");
  if (generate_debug_info) {
    arg_storage.emplace_back(L"-Od");
    arg_storage.emplace_back(L"-Zi");
    arg_storage.emplace_back(L"-Qembed_debug");
  } else {
    arg_storage.emplace_back(L"-O3");
  }
  for (const auto& include_dir : include_dirs) {
    arg_storage.emplace_back(L"-I");
    arg_storage.emplace_back(ToWide(include_dir));
  }
  if (spirv) {
    arg_storage.emplace_back(L"-spirv");
    arg_storage.emplace_back(L"-fvk-use-dx-layout");
    if (generate_debug_info) {
      arg_storage.emplace_back(L"-fspv-preserve-interface");
    }
  }

  std::vector<LPCWSTR> args;
  args.reserve(arg_storage.size());
  for (const auto& arg : arg_storage) {
    args.push_back(arg.c_str());
  }

  ComPtr<IDxcResult> result;
  hr = compiler->Compile(&source_buffer, args.data(), static_cast<uint32_t>(args.size()), Raw(include_handler), IID_PPV_ARGS(&result));
  if (FAILED(hr)) {
    throw std::runtime_error(std::format("DXC failed to start: {}", filepath));
  }

  ComPtr<IDxcBlobUtf8> errors;
  result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);

  HRESULT status = S_OK;
  result->GetStatus(&status);
  if (FAILED(status)) {
    std::string error_text;
    if (errors && errors->GetStringLength() > 0) {
      error_text.assign(errors->GetStringPointer(), errors->GetStringLength());
    }
    throw std::runtime_error(std::format("{}: HLSL compilation failed:\n{}", filepath, error_text));
  }
  if (errors && errors->GetStringLength() > 0) {
    std::cout << errors->GetStringPointer();
  }

  ComPtr<IDxcBlob> object;
  result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
  if (!object) {
    throw std::runtime_error(std::format("DXC did not produce shader output: {}", filepath));
  }
  return BlobToBytes(Raw(object));
}

auto CompileToSPIRV(
    std::string_view source,
    ShaderType shader_type,
    bool opengl_target,
    bool generate_debug_info,
    std::span<const std::string_view> definitions,
    const std::vector<std::string>& include_dirs,
    std::string_view filepath,
    bool size_passes = true) -> std::vector<uint32_t> {
  std::vector<uint8_t> spv_bytes = CompileHLSL(source, shader_type, true, generate_debug_info, definitions, include_dirs, filepath);
  if (spv_bytes.size() % sizeof(uint32_t) != 0) {
    throw std::runtime_error(std::format("DXC emitted invalid SPIR-V bytecode: {}", filepath));
  }
  std::vector<uint32_t> spv_code(spv_bytes.size() / sizeof(uint32_t));
  std::memcpy(spv_code.data(), spv_bytes.data(), spv_bytes.size());

  spvtools::ValidatorOptions val_opts;
  val_opts.SetSkipBlockLayout(true);
  val_opts.SetRelaxLogicalPointer(true);
  val_opts.SetBeforeHlslLegalization(true);
  val_opts.SetFriendlyNames(false);

  spvtools::OptimizerOptions opt_options;
  opt_options.set_preserve_bindings(true);
  opt_options.set_validator_options(val_opts);
  opt_options.set_run_validator(true);

  spvtools::Optimizer optimizer(opengl_target ? SPV_ENV_UNIVERSAL_1_0 : SPV_ENV_VULKAN_1_0);

  std::ostringstream oss;
  optimizer.SetMessageConsumer([&oss](spv_message_level_t, const char*, const spv_position_t&, const char* message) {
    oss << message << "\n";
  });

  optimizer.RegisterLegalizationPasses();
  if (!generate_debug_info) {
    optimizer.RegisterPerformancePasses();
    if (size_passes) optimizer.RegisterSizePasses(true);
  }

  if (!optimizer.Run(spv_code.data(), spv_code.size(), &spv_code, opt_options)) {
    // (A bare `throw` with no exception in flight is std::terminate.)
    throw std::runtime_error("SPIR-V optimization failed:\n" + oss.str());
  }

  return spv_code;
}

auto ToBytes(std::string_view str) -> std::span<const uint8_t> { return {reinterpret_cast<const uint8_t*>(str.data()), str.size()}; }

auto ToBundleShaderStage(ShaderType shader_type) -> regfx::shader::ShaderStage {
  switch (shader_type) {
    case ShaderType::VERTEX: return regfx::shader::ShaderStage::Vertex;
    case ShaderType::FRAGMENT: return regfx::shader::ShaderStage::Fragment;
    case ShaderType::COMPUTE: return regfx::shader::ShaderStage::Compute;
    default: return regfx::shader::ShaderStage::Vertex;
  }
}

/// Keeps the strings and code a regfx::shader::Stage views until the bundle is written.
class Arena {
public:
  auto keep(std::string str) -> std::string_view { return strings.emplace_back(std::move(str)); }
  auto keep(std::span<const uint8_t> bytes) -> std::span<const uint8_t> {
    const std::string& str = strings.emplace_back(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return {reinterpret_cast<const uint8_t*>(str.data()), str.size()};
  }

private:
  std::deque<std::string> strings; // (a deque does not move its elements as it grows)
};

void RenameGLSLStageInterface(spirv_cross::CompilerGLSL& compiler, ShaderType shader_type) {
  auto resources = compiler.get_shader_resources();
  auto rename_by_location = [&compiler](const auto& resources) {
    for (const auto& resource : resources) {
      if (!compiler.has_decoration(resource.id, spv::DecorationLocation)) continue;
      uint32_t location = compiler.get_decoration(resource.id, spv::DecorationLocation);
      compiler.set_name(resource.id, std::format("TEXCOORD{}", location));
    }
  };

  if (shader_type == ShaderType::VERTEX) {
    rename_by_location(resources.stage_outputs);
  } else if (shader_type == ShaderType::FRAGMENT) {
    rename_by_location(resources.stage_inputs);
  }
}

/// A fragment output with a dual-source index (`[[vk::index(1)]]`) is core in desktop GLSL 3.30
/// but an extension in OpenGL ES, which has to be asked for by name.
void RequireDualSourceExtension(spirv_cross::CompilerGLSL& compiler, ShaderType shader_type) {
  if (shader_type != ShaderType::FRAGMENT) return;
  for (const auto& output : compiler.get_shader_resources().stage_outputs) {
    if (compiler.has_decoration(output.id, spv::DecorationIndex) && compiler.get_decoration(output.id, spv::DecorationIndex) != 0) {
      compiler.require_extension("GL_EXT_blend_func_extended");
      return;
    }
  }
}

void RenameMSLResourceBindings(spirv_cross::CompilerMSL& compiler) {
  auto resources = compiler.get_shader_resources();
  auto rename_bindings = [&compiler](const auto& resources, spv::ExecutionModel stage) {
    for (const auto& resource : resources) {
      if (!compiler.has_decoration(resource.id, spv::DecorationBinding)) continue;
      uint32_t binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
      uint32_t set = compiler.has_decoration(resource.id, spv::DecorationDescriptorSet) 
                     ? compiler.get_decoration(resource.id, spv::DecorationDescriptorSet) : 0;
      
      spirv_cross::MSLResourceBinding msl_binding;
      msl_binding.stage = stage;
      msl_binding.desc_set = set;
      msl_binding.binding = binding;
      msl_binding.msl_buffer = binding;
      msl_binding.msl_texture = binding;
      msl_binding.msl_sampler = binding;
      compiler.add_msl_resource_binding(msl_binding);
    }
  };

  auto entries = compiler.get_entry_points_and_stages();
  if (entries.empty()) return;
  spv::ExecutionModel stage = entries[0].execution_model;

  rename_bindings(resources.uniform_buffers, stage);
  rename_bindings(resources.storage_buffers, stage);
  rename_bindings(resources.sampled_images, stage);
  rename_bindings(resources.separate_images, stage);
  rename_bindings(resources.separate_samplers, stage);
  rename_bindings(resources.storage_images, stage);
}

auto ToBackendResourceName(std::string name) -> std::string {
  std::replace(name.begin(), name.end(), '.', '_');
  return name;
}

auto CompileToDX(std::string_view source, ShaderType type, std::string_view filepath, const std::vector<std::string>& include_dirs) -> std::vector<uint8_t> {
  return CompileHLSL(source, type, false, false, DIRECTX_DEFINITIONS, include_dirs, filepath);
}

auto CompileToMetal(
    const spirv_cross::ParsedIR& ir,
    ShaderType type,
    std::string_view filepath,
    std::string_view basename,
    MetalTarget target,
    std::string& entrypoint,
    bool dump_msl) -> std::vector<uint8_t> {
  std::string_view xc_sdk;
  switch (target) {
    case MetalTarget::MACOS:
      xc_sdk = "macosx";
      break;
    case MetalTarget::IOS:
      xc_sdk = "iphoneos";
      break;
    case MetalTarget::IOS_SIMULATOR:
      xc_sdk = "iphonesimulator";
      break;
  }

  spirv_cross::CompilerMSL compiler(ir);
  spirv_cross::CompilerMSL::Options msl_options;
  msl_options.platform = target == MetalTarget::MACOS ? spirv_cross::CompilerMSL::Options::macOS : spirv_cross::CompilerMSL::Options::iOS;
  msl_options.enable_decoration_binding = true;
  compiler.set_msl_options(msl_options);

  RenameMSLResourceBindings(compiler);

  std::string metal = compiler.compile();
  auto entries = compiler.get_entry_points_and_stages();
  if (!entries.empty()) {
    entrypoint = compiler.get_cleansed_entry_point_name(entries[0].name, entries[0].execution_model);
  }

  if (dump_msl) {
    std::cout << "--- MSL (" << filepath << ") ---\n" << metal << "\n--- END MSL ---\n" << std::endl;
  }

  TempFile metal_file(std::format("{}.metal", basename));
  TempFile air_file(std::format("{}.air", basename));
  TempFile metallib_file(std::format("{}.metallib", basename));
  metal_file.getOutputStream(std::ios::trunc | std::ios::out) << metal;

  std::array<std::string, 10> compile_args = {
      "-sdk", std::string(xc_sdk), "metal", "-Wno-unused-variable", "-O3", "-ffast-math", "-c", metal_file.string(), "-o", air_file.string(),
  };
  auto compile_result = exec::exec("xcrun", compile_args);
  if (compile_result.exit_code != 0) {
    std::string error_output;
    for (const auto& entry : compile_result.output) {
      error_output += entry.content;
    }
    throw std::runtime_error(std::format("Failed to compile Metal shader: {}\n{}", filepath, error_output));
  }

  std::array<std::string, 6> archive_args = {
      "-sdk", std::string(xc_sdk), "metallib", air_file.string(), "-o", metallib_file.string()
  };
  auto archive_result = exec::exec("xcrun", archive_args);
  if (archive_result.exit_code != 0) {
    std::string error_output;
    for (const auto& entry : archive_result.output) {
      error_output += entry.content;
    }
    throw std::runtime_error(std::format("Failed to create metallib: {}\n{}", filepath, error_output));
  }

  auto is = metallib_file.getInputStream(std::ios::ate | std::ios::in);
  std::vector<uint8_t> bytes(is.tellg());
  is.seekg(0, std::ios::beg);
  is.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
  return bytes;
}

/// A stage without its code.
using ShaderReflection = regfx::shader::Stage;

auto CreateBundleStage(Arena& arena, ShaderType type, ShaderReflection refl, std::span<const uint8_t> shader) -> regfx::shader::Stage {
  refl.stage = ToBundleShaderStage(type);
  refl.code = arena.keep(shader);
  return refl;
}

auto GetShaderReflection(const std::vector<uint32_t>& spv, Arena& arena, uint8_t instance_loc) -> ShaderReflection {
  using regfx::shader::InputFormat;
  spirv_cross::Compiler compiler(spv);
  auto resources = compiler.get_shader_resources();

  ShaderReflection refl;
  refl.entrypoint = arena.keep(compiler.get_entry_points_and_stages()[0].name);

  for (const auto& resource : resources.uniform_buffers) {
    auto set = compiler.get_decoration(resource.id, spv::DecorationDescriptorSet);
    auto binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
    auto size = compiler.get_declared_struct_size(compiler.get_type(resource.base_type_id));
    refl.uniforms.push_back({arena.keep(ToBackendResourceName(resource.name)), set, binding, static_cast<uint32_t>(size)});
  }

  for (const auto& resource : resources.storage_buffers) {
    auto set = compiler.get_decoration(resource.id, spv::DecorationDescriptorSet);
    auto binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
    auto size = compiler.get_declared_struct_size(compiler.get_type(resource.base_type_id));
    refl.storage_buffers.push_back({arena.keep(ToBackendResourceName(resource.name)), set, binding, static_cast<uint32_t>(size)});
  }

  for (const auto& resource : resources.sampled_images) {
    auto set = compiler.get_decoration(resource.id, spv::DecorationDescriptorSet);
    auto binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
    refl.textures.push_back({arena.keep(ToBackendResourceName(resource.name)), set, binding, 0});
  }

  std::vector sorted_inputs(resources.stage_inputs.begin(), resources.stage_inputs.end());
  std::sort(sorted_inputs.begin(), sorted_inputs.end(),
    [&compiler](const auto& a, const auto& b) {
      return compiler.get_decoration(a.id, spv::DecorationLocation) <
             compiler.get_decoration(b.id, spv::DecorationLocation);
  });

  uint32_t geometry_offset = 0;
  uint32_t instance_offset = 0;
  bool instancing_enabled = (instance_loc > 0);

  for (const auto& resource : sorted_inputs) {
    auto location = compiler.get_decoration(resource.id, spv::DecorationLocation);
    auto type = compiler.get_type(resource.base_type_id);

    InputFormat format = InputFormat::Float;
    uint32_t attribute_size = 0;

    if (type.basetype == spirv_cross::SPIRType::Float) {
      switch (type.vecsize) {
        case 1: format = InputFormat::Float; attribute_size = 4; break;
        case 2: format = InputFormat::Float2; attribute_size = 8; break;
        case 3: format = InputFormat::Float3; attribute_size = 12; break;
        case 4: format = InputFormat::Float4; attribute_size = 16; break;
        default: throw std::runtime_error("unsupported vertex input vector size");
      }
    } else if (type.basetype == spirv_cross::SPIRType::Int) {
      switch (type.vecsize) {
        case 1: format = InputFormat::Int; attribute_size = 4; break;
        case 2: format = InputFormat::Int2; attribute_size = 8; break;
        case 3: format = InputFormat::Int3; attribute_size = 12; break;
        case 4: format = InputFormat::Int4; attribute_size = 16; break;
        default: throw std::runtime_error("unsupported vertex input vector size");
      }
    } else if (type.basetype == spirv_cross::SPIRType::UInt) {
      switch (type.vecsize) {
        case 1: format = InputFormat::UInt; attribute_size = 4; break;
        case 2: format = InputFormat::UInt2; attribute_size = 8; break;
        case 3: format = InputFormat::UInt3; attribute_size = 12; break;
        case 4: format = InputFormat::UInt4; attribute_size = 16; break;
        default: throw std::runtime_error("unsupported vertex input vector size");
      }
    }

    bool is_instance = instancing_enabled && (location >= instance_loc);
    regfx::shader::VertexBinding binding = is_instance ? regfx::shader::VertexBinding::Instance : regfx::shader::VertexBinding::Geometry;
    uint32_t& current_offset = is_instance ? instance_offset : geometry_offset;

    refl.attributes.push_back({location, format, current_offset, false, binding});

    current_offset += attribute_size;
  }

  // Metal does not have the size of a work group in the shader: the dispatch is told it.
  if (compiler.get_execution_model() == spv::ExecutionModelGLCompute) {
    for (uint32_t axis = 0; axis < 3; axis++) {
      // (std::max): windows.h has a macro of that name.
      refl.local_size[axis] = (std::max)(compiler.get_execution_mode_argument(spv::ExecutionModeLocalSize, axis), 1u);
    }
  }

  refl.geometry_stride = geometry_offset;
  refl.instance_stride = instance_offset;
  return refl;
}


// --- WebGPU -----------------------------------------------------------------------------------

auto FindNaga(const CompileOptions& options) -> std::string {
  namespace fs = std::filesystem;
  if (!options.naga_path.empty()) return options.naga_path;
  if (const char* env = std::getenv("REGFX_NAGA"); env && *env) return env;
  const std::string exe = IS_WINDOWS ? "naga.exe" : "naga";
  std::vector<fs::path> dirs;
  if (const char* path = std::getenv("PATH")) {
    std::string_view rest = path;
    const char separator = IS_WINDOWS ? ';' : ':';
    while (!rest.empty()) {
      const size_t end = rest.find(separator);
      const std::string_view dir = rest.substr(0, end);
      if (!dir.empty()) dirs.emplace_back(std::string(dir));
      if (end == std::string_view::npos) break;
      rest.remove_prefix(end + 1);
    }
  }
  // Where `cargo install naga-cli` puts it, if PATH has not been told.
  if (const char* cargo_home = std::getenv("CARGO_HOME"); cargo_home && *cargo_home) {
    dirs.emplace_back(fs::path(cargo_home) / "bin");
  }
  if (const char* home = std::getenv(IS_WINDOWS ? "USERPROFILE" : "HOME"); home && *home) {
    dirs.emplace_back(fs::path(home) / ".cargo" / "bin");
  }
  for (const fs::path& dir : dirs) {
    std::error_code ec;
    const fs::path candidate = dir / exe;
    if (fs::is_regular_file(candidate, ec)) return candidate.string();
  }
  return {};
}

/// WGSL has no combined image samplers: each one becomes a texture at its binding and a
/// sampler at the binding + WEBGPU_SAMPLER_BINDING_OFFSET.
auto SplitCombinedImageSamplers(std::vector<uint32_t> spv, std::string_view filepath) -> std::vector<uint32_t> {
  spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_0);
  std::ostringstream oss;
  optimizer.SetMessageConsumer([&oss](spv_message_level_t, const char*, const spv_position_t&, const char* message) {
    oss << message << "\n";
  });
  optimizer.RegisterPass(spvtools::CreateSplitCombinedImageSamplerPass());
  if (!optimizer.Run(spv.data(), spv.size(), &spv)) {
    throw std::runtime_error(std::format("{}: splitting combined image samplers failed:\n{}", filepath, oss.str()));
  }

  constexpr uint32_t OP_TYPE_SAMPLER = 26;
  constexpr uint32_t OP_TYPE_ARRAY = 28;
  constexpr uint32_t OP_TYPE_RUNTIME_ARRAY = 29;
  constexpr uint32_t OP_TYPE_POINTER = 32;
  constexpr uint32_t OP_VARIABLE = 59;
  constexpr uint32_t OP_DECORATE = 71;
  constexpr uint32_t DECORATION_BINDING = 33;

  const auto forEach = [&spv](auto&& visit) {
    for (size_t i = 5; i < spv.size();) {
      const uint32_t count = spv[i] >> 16;
      if (count == 0 || i + count > spv.size()) break;
      visit(spv[i] & 0xFFFF, i, count);
      i += count;
    }
  };
  std::vector<bool> sampler_types(spv.size() > 3 ? spv[3] : 0, false);
  std::vector<bool> sampler_pointers(sampler_types.size(), false);
  std::vector<bool> sampler_variables(sampler_types.size(), false);
  const auto mark = [](std::vector<bool>& set, uint32_t id) {
    if (id < set.size()) set[id] = true;
  };
  const auto has = [](const std::vector<bool>& set, uint32_t id) { return id < set.size() && set[id]; };
  forEach([&](uint32_t op, size_t i, uint32_t count) {
    if (op == OP_TYPE_SAMPLER && count >= 2) {
      mark(sampler_types, spv[i + 1]);
    } else if ((op == OP_TYPE_ARRAY || op == OP_TYPE_RUNTIME_ARRAY) && count >= 3 && has(sampler_types, spv[i + 2])) {
      mark(sampler_types, spv[i + 1]);
    } else if (op == OP_TYPE_POINTER && count >= 4 && has(sampler_types, spv[i + 3])) {
      mark(sampler_pointers, spv[i + 1]);
    } else if (op == OP_VARIABLE && count >= 4 && has(sampler_pointers, spv[i + 1])) {
      mark(sampler_variables, spv[i + 2]);
    }
  });
  forEach([&](uint32_t op, size_t i, uint32_t count) {
    if (op == OP_DECORATE && count >= 4 && spv[i + 2] == DECORATION_BINDING && has(sampler_variables, spv[i + 1])) {
      spv[i + 3] += WEBGPU_SAMPLER_BINDING_OFFSET;
    }
  });
  return spv;
}

/// Derivatives (textureSample, dpdx) under control flow that varies between invocations are
/// an error in WGSL unless the module says otherwise. HLSL, and every other target, has them.
constexpr std::string_view WGSL_PREAMBLE = "diagnostic(off, derivative_uniformity);\n";

auto CompileToWGSL(const std::vector<uint32_t>& spv, std::string_view filepath, std::string_view basename, const std::string& naga) -> std::string {
  const std::string unique = std::format("{}.{}", basename, static_cast<const void*>(&spv));
  TempFile spv_file(std::format("{}.spv", unique));
  TempFile wgsl_file(std::format("{}.wgsl", unique));
  spv_file.getOutputStream(std::ios::trunc | std::ios::out | std::ios::binary)
      .write(reinterpret_cast<const char*>(spv.data()), static_cast<std::streamsize>(spv.size() * sizeof(uint32_t)));

  // The SPIR-V comes from HLSL and so has the clip space of Direct3D, which WebGPU shares:
  // naga is not to flip it as it would for SPIR-V written for Vulkan.
  std::array<std::string, 3> args = {"--keep-coordinate-space", spv_file.string(), wgsl_file.string()};
  auto result = exec::exec(naga, args);
  if (result.exit_code != 0) {
    std::string error_output;
    for (const auto& entry : result.output) {
      error_output += entry.content;
    }
    throw std::runtime_error(std::format("{}: naga failed to translate SPIR-V to WGSL:\n{}", filepath, error_output));
  }
  auto is = wgsl_file.getInputStream(std::ios::in | std::ios::binary);
  std::string wgsl((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
  if (wgsl.empty()) {
    throw std::runtime_error(std::format("{}: naga wrote no WGSL", filepath));
  }
  // Directives come before everything else, `enable` among them.
  size_t insert_at = 0;
  while (wgsl.compare(insert_at, 7, "enable ") == 0) {
    const size_t end = wgsl.find('\n', insert_at);
    if (end == std::string::npos) break;
    insert_at = end + 1;
  }
  wgsl.insert(insert_at, WGSL_PREAMBLE);
  return wgsl;
}

// --- Merging bundles --------------------------------------------------------------------------

auto MergeBundles(std::span<const uint8_t> bundle, std::span<const uint8_t> previous) -> std::vector<uint8_t> {
  std::optional<regfx::shader::Bundle> mine = regfx::shader::readBundle(bundle);
  if (!mine) throw std::runtime_error("MergeBundles: the new bundle is not a valid rgsh file");
  const std::optional<regfx::shader::Bundle> theirs = regfx::shader::readBundle(previous);
  if (!theirs) return {bundle.begin(), bundle.end()};
  for (size_t target = 0; target < regfx::shader::TARGET_COUNT; target++) {
    if (!(*mine)[target]) (*mine)[target] = (*theirs)[target];
  }
  return regfx::shader::writeBundle(*mine);
}

auto ExtractBundle(std::span<const uint8_t> bundle, const Targets& targets) -> std::vector<uint8_t> {
  using regfx::shader::Target;
  std::optional<regfx::shader::Bundle> stages = regfx::shader::readBundle(bundle);
  if (!stages) throw std::runtime_error("ExtractBundle: not a valid rgsh file");
  const auto keep = [&](bool selected, Target target) {
    if (!selected) regfx::shader::stageOf(*stages, target).reset();
  };
  keep(targets.gl, Target::OpenGL);
  keep(targets.gles, Target::OpenGLES3);
  keep(targets.d3d12, Target::D3D12);
  keep(targets.metal, Target::MetalMac);
  keep(targets.metal, Target::MetalIOS);
  keep(targets.metal, Target::MetalIOSSimulator);
  keep(targets.vulkan, Target::Vulkan);
  keep(targets.webgpu, Target::WebGPU);
  return regfx::shader::writeBundle(*stages);
}

auto CompileShader(
    std::string_view source,
    ShaderType type,
    std::string_view filepath,
    const CompileOptions& options) -> std::vector<uint8_t> {
  std::string_view basename = filepath;
  auto last_slash = filepath.find_last_of("/\\");
  if (last_slash != std::string_view::npos) {
    basename = filepath.substr(last_slash + 1);
  }
  auto last_dot = basename.find_last_of('.');
  if (last_dot != std::string_view::npos) {
    basename = basename.substr(0, last_dot);
  }

  using regfx::shader::Target;
  Arena arena;
  regfx::shader::Bundle bundle;
  const auto stage = [&bundle](Target target) -> std::optional<regfx::shader::Stage>& { return regfx::shader::stageOf(bundle, target); };

  Targets targets = options.targets;
  if (type == ShaderType::COMPUTE && !options.allow_opengl_compute) {
    targets.gl = false;
    targets.gles = false;
  }
  if (targets.gl) {
    std::vector<uint32_t> spv = CompileToSPIRV(source, type, true, true, OPENGL_DEFINITIONS, options.include_dirs, filepath);
    if (spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V for OpenGL target");
    }
    spirv_cross::CompilerGLSL compiler(spv);
    RenameGLSLStageInterface(compiler, type);
    auto refl = GetShaderReflection(spv, arena, options.instance_loc);
    compiler.set_common_options({
        .version = type == ShaderType::COMPUTE ? 430u : 330u,
        .enable_420pack_extension = false,
        .emit_push_constant_as_uniform_buffer = true,
        .enable_storage_image_qualifier_deduction = false,
        .force_zero_initialized_variables = true,
    });
    std::string glsl_code = compiler.compile();
    stage(Target::OpenGL) = CreateBundleStage(arena, type, refl, ToBytes(glsl_code));
  }
  if (targets.gles) {
    std::vector<uint32_t> spv = CompileToSPIRV(source, type, true, true, OPENGL_ES_DEFINITIONS, options.include_dirs, filepath);
    if (spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V for OpenGL ES target");
    }
    spirv_cross::CompilerGLSL compiler(spv);
    RenameGLSLStageInterface(compiler, type);
    auto refl = GetShaderReflection(spv, arena, options.instance_loc);
    compiler.set_common_options({
        .version = type == ShaderType::COMPUTE ? 310u : 300u,
        .es = true,
        .enable_420pack_extension = false,
        .emit_push_constant_as_uniform_buffer = true,
        .enable_storage_image_qualifier_deduction = false,
        .force_zero_initialized_variables = true,
    });
    RequireDualSourceExtension(compiler, type);
    std::string glsl_code = compiler.compile();
    stage(Target::OpenGLES3) = CreateBundleStage(arena, type, refl, ToBytes(glsl_code));
  }
  if (targets.vulkan) {
    std::vector<uint32_t> spv = CompileToSPIRV(source, type, false, false, VULKAN_DEFINITIONS, options.include_dirs, filepath);
    if (spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V for Vulkan target");
    }
    auto refl = GetShaderReflection(spv, arena, options.instance_loc);
    std::span spv_bytes(reinterpret_cast<const uint8_t*>(spv.data()), spv.size() * sizeof(uint32_t));
    stage(Target::Vulkan) = CreateBundleStage(arena, type, refl, spv_bytes);
  }
  if (targets.d3d12) {
    std::vector<uint32_t> refl_spv = CompileToSPIRV(source, type, false, false, DIRECTX_DEFINITIONS, options.include_dirs, filepath);
    if (refl_spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V reflection data for DirectX target");
    }
    auto refl = GetShaderReflection(refl_spv, arena, options.instance_loc);
    auto dxil = CompileToDX(source, type, filepath, options.include_dirs);
    stage(Target::D3D12) = CreateBundleStage(arena, type, refl, dxil);
  }
  if (targets.webgpu) {
    const std::string naga = FindNaga(options);
    if (naga.empty()) {
      if (targets.webgpu_explicit) {
        throw std::runtime_error("The WebGPU target needs naga (cargo install naga-cli), which was not found: give it with --naga or REGFX_NAGA");
      }
      std::cerr << "warning: " << filepath << ": naga not found, no WebGPU stage (cargo install naga-cli)" << std::endl;
    } else {
      std::vector<uint32_t> spv = CompileToSPIRV(source, type, false, false, WEBGPU_DEFINITIONS, options.include_dirs, filepath,
                                                  // The size passes take unused members out of a
                                                  // struct and leave a gap at their offset, which
                                                  // naga's WGSL drops: what follows would move.
                                                  false);
      if (spv.empty()) {
        throw std::runtime_error("Failed to compile SPIR-V for WebGPU target");
      }
      // Reflected before the split: a texture is listed once, at the binding of the pair.
      auto refl = GetShaderReflection(spv, arena, options.instance_loc);
      std::string wgsl = CompileToWGSL(SplitCombinedImageSamplers(std::move(spv), filepath), filepath, basename, naga);
      if (options.dump_wgsl) {
        std::cout << "--- WGSL (" << filepath << ") ---\n" << wgsl << "\n--- END WGSL ---\n" << std::endl;
      }
      stage(Target::WebGPU) = CreateBundleStage(arena, type, refl, ToBytes(wgsl));
    }
  }
#if defined(__APPLE__)
  if (targets.metal) {
    std::vector<uint32_t> spv = CompileToSPIRV(source, type, false, false, METAL_DEFINITIONS, options.include_dirs, filepath);
    if (spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V for Metal target");
    }
    spirv_cross::Parser parser(spv);
    parser.parse();
    auto refl = GetShaderReflection(spv, arena, options.instance_loc);

    std::string metal_entrypoint;
    auto metallib = CompileToMetal(parser.get_parsed_ir(), type, filepath, basename, targets.metal_target, metal_entrypoint, options.dump_msl);
    if (!metal_entrypoint.empty()) {
      refl.entrypoint = arena.keep(std::move(metal_entrypoint));
    }
    stage(Target::MetalMac) = CreateBundleStage(arena, type, refl, metallib);
  }
#endif

  return regfx::shader::writeBundle(bundle);
}

}
