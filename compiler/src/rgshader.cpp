#include "rgshader.hpp"

#include <array>
#include <cstring>
#include <iostream>
#include <sstream>
#include <format>
#include <exec.hpp>
#include <tmp.hpp>
#include <shader_bundle_generated.h>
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
    case ShaderType::VERTEX: return regfx::shader::ShaderStage_Vertex;
    case ShaderType::FRAGMENT: return regfx::shader::ShaderStage_Fragment;
    case ShaderType::COMPUTE: return regfx::shader::ShaderStage_Compute;
    default: return regfx::shader::ShaderStage_Vertex;
  }
}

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

struct ShaderReflection {
  flatbuffers::Offset<flatbuffers::String> entrypoint;
  flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::UniformDescription>>> uniforms;
  flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::UniformTexture>>> textures;
  flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::StorageBufferDescription>>> storage_buffers;
  flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::VertexInputAttribute>>> attributes;
  uint32_t geometry_stride = 0;
  uint32_t instance_stride = 0;
  std::array<uint32_t, 3> local_size = {0, 0, 0};
};

auto CreateBundleStage(
    flatbuffers::FlatBufferBuilder& builder,
    ShaderType type,
    const ShaderReflection& refl,
    std::span<const uint8_t> shader) -> flatbuffers::Offset<regfx::shader::BundleStage> {
  auto shader_offset = builder.CreateVector(shader.data(), shader.size());

  regfx::shader::BundleStageBuilder stage_builder(builder);
  stage_builder.add_stage(ToBundleShaderStage(type));
  stage_builder.add_entrypoint(refl.entrypoint);
  if (refl.uniforms.o) {
    stage_builder.add_uniforms(refl.uniforms);
  }
  if (refl.textures.o) {
    stage_builder.add_textures(refl.textures);
  }
  if (refl.storage_buffers.o) {
    stage_builder.add_storage_buffers(refl.storage_buffers);
  }
  if (refl.attributes.o) {
    stage_builder.add_attributes(refl.attributes);
  }
  stage_builder.add_geometry_stride(refl.geometry_stride);
  stage_builder.add_instance_stride(refl.instance_stride);
  stage_builder.add_shader(shader_offset);
  stage_builder.add_local_size_x(refl.local_size[0]);
  stage_builder.add_local_size_y(refl.local_size[1]);
  stage_builder.add_local_size_z(refl.local_size[2]);
  return stage_builder.Finish();
}

auto GetShaderReflection(const std::vector<uint32_t>& spv, flatbuffers::FlatBufferBuilder& builder, uint8_t instance_loc) -> ShaderReflection {
  spirv_cross::Compiler compiler(spv);
  auto resources = compiler.get_shader_resources();

  auto entrypoint = builder.CreateString(compiler.get_entry_points_and_stages()[0].name);

  std::vector<flatbuffers::Offset<regfx::shader::UniformDescription>> uniform_offsets;
  for (const auto& resource : resources.uniform_buffers) {
    auto set = compiler.get_decoration(resource.id, spv::DecorationDescriptorSet);
    auto binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
    auto size = compiler.get_declared_struct_size(compiler.get_type(resource.base_type_id));

    auto name_offset = builder.CreateString(ToBackendResourceName(resource.name));
    regfx::shader::UniformDescriptionBuilder uniform_builder(builder);
    uniform_builder.add_name(name_offset);
    uniform_builder.add_location(set);
    uniform_builder.add_binding(binding);
    uniform_builder.add_size(static_cast<uint32_t>(size));
    uniform_offsets.push_back(uniform_builder.Finish());
  }

  std::vector<flatbuffers::Offset<regfx::shader::StorageBufferDescription>> storage_buffer_offsets;
  for (const auto& resource : resources.storage_buffers) {
    auto set = compiler.get_decoration(resource.id, spv::DecorationDescriptorSet);
    auto binding = compiler.get_decoration(resource.id, spv::DecorationBinding);
    auto size = compiler.get_declared_struct_size(compiler.get_type(resource.base_type_id));

    auto name_offset = builder.CreateString(ToBackendResourceName(resource.name));
    regfx::shader::StorageBufferDescriptionBuilder storage_builder(builder);
    storage_builder.add_name(name_offset);
    storage_builder.add_location(set);
    storage_builder.add_binding(binding);
    storage_builder.add_size(static_cast<uint32_t>(size));
    storage_buffer_offsets.push_back(storage_builder.Finish());
  }

  std::vector<flatbuffers::Offset<regfx::shader::UniformTexture>> texture_offsets;
  for (const auto& resource : resources.sampled_images) {
    auto set = compiler.get_decoration(resource.id, spv::DecorationDescriptorSet);
    auto binding = compiler.get_decoration(resource.id, spv::DecorationBinding);

    auto name_offset = builder.CreateString(ToBackendResourceName(resource.name));
    regfx::shader::UniformTextureBuilder texture_builder(builder);
    texture_builder.add_name(name_offset);
    texture_builder.add_set(set);
    texture_builder.add_binding(binding);
    texture_offsets.push_back(texture_builder.Finish());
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

  std::vector<flatbuffers::Offset<regfx::shader::VertexInputAttribute>> attribute_offsets;
  for (const auto& resource : sorted_inputs) {
    auto location = compiler.get_decoration(resource.id, spv::DecorationLocation);
    auto type = compiler.get_type(resource.base_type_id);

    regfx::shader::InputFormat format = regfx::shader::InputFormat_Float;
    uint32_t attribute_size = 0;

    if (type.basetype == spirv_cross::SPIRType::Float) {
      switch (type.vecsize) {
        case 1: format = regfx::shader::InputFormat_Float; attribute_size = 4; break;
        case 2: format = regfx::shader::InputFormat_Float2; attribute_size = 8; break;
        case 3: format = regfx::shader::InputFormat_Float3; attribute_size = 12; break;
        case 4: format = regfx::shader::InputFormat_Float4; attribute_size = 16; break;
        default: throw std::runtime_error("unsupported vertex input vector size");
      }
    } else if (type.basetype == spirv_cross::SPIRType::Int) {
      switch (type.vecsize) {
        case 1: format = regfx::shader::InputFormat_Int; attribute_size = 4; break;
        case 2: format = regfx::shader::InputFormat_Int2; attribute_size = 8; break;
        case 3: format = regfx::shader::InputFormat_Int3; attribute_size = 12; break;
        case 4: format = regfx::shader::InputFormat_Int4; attribute_size = 16; break;
        default: throw std::runtime_error("unsupported vertex input vector size");
      }
    } else if (type.basetype == spirv_cross::SPIRType::UInt) {
      switch (type.vecsize) {
        case 1: format = regfx::shader::InputFormat_UInt; attribute_size = 4; break;
        case 2: format = regfx::shader::InputFormat_UInt2; attribute_size = 8; break;
        case 3: format = regfx::shader::InputFormat_UInt3; attribute_size = 12; break;
        case 4: format = regfx::shader::InputFormat_UInt4; attribute_size = 16; break;
        default: throw std::runtime_error("unsupported vertex input vector size");
      }
    }

    bool is_instance = instancing_enabled && (location >= instance_loc);
    regfx::shader::VertexBinding binding = is_instance ? regfx::shader::VertexBinding_Instance : regfx::shader::VertexBinding_Geometry;
    uint32_t& current_offset = is_instance ? instance_offset : geometry_offset;

    regfx::shader::VertexInputAttributeBuilder attribute_builder(builder);
    attribute_builder.add_location(location);
    attribute_builder.add_format(format);
    attribute_builder.add_offset(current_offset);
    attribute_builder.add_normalized(false);
    attribute_builder.add_binding(binding);
    attribute_offsets.push_back(attribute_builder.Finish());

    current_offset += attribute_size;
  }

  auto uniforms_vector = uniform_offsets.empty()
      ? flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::UniformDescription>>>()
      : builder.CreateVector(uniform_offsets);

  auto textures_vector = texture_offsets.empty()
      ? flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::UniformTexture>>>()
      : builder.CreateVector(texture_offsets);

  auto storage_buffers_vector = storage_buffer_offsets.empty()
      ? flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::StorageBufferDescription>>>()
      : builder.CreateVector(storage_buffer_offsets);

  auto attributes_vector = attribute_offsets.empty()
      ? flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<regfx::shader::VertexInputAttribute>>>()
      : builder.CreateVector(attribute_offsets);

  // Metal does not have the size of a work group in the shader: the dispatch is told it.
  std::array<uint32_t, 3> local_size = {0, 0, 0};
  if (compiler.get_execution_model() == spv::ExecutionModelGLCompute) {
    for (uint32_t axis = 0; axis < 3; axis++) {
      // (std::max): windows.h has a macro of that name.
      local_size[axis] = (std::max)(compiler.get_execution_mode_argument(spv::ExecutionModeLocalSize, axis), 1u);
    }
  }

  return {entrypoint, uniforms_vector, textures_vector, storage_buffers_vector, attributes_vector, geometry_offset, instance_offset, local_size};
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

template<class T>
static auto CopyVectorOfTables(flatbuffers::FlatBufferBuilder& builder, const flatbuffers::Vector<flatbuffers::Offset<T>>* items, auto&& copy)
    -> flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<T>>> {
  if (!items) return {};
  std::vector<flatbuffers::Offset<T>> offsets;
  for (const T* item : *items) {
    offsets.push_back(copy(item));
  }
  return builder.CreateVector(offsets);
}

static auto CopyString(flatbuffers::FlatBufferBuilder& builder, const flatbuffers::String* str) -> flatbuffers::Offset<flatbuffers::String> {
  return str ? builder.CreateString(str->c_str(), str->size()) : flatbuffers::Offset<flatbuffers::String>();
}

static auto CopyStage(flatbuffers::FlatBufferBuilder& builder, const regfx::shader::BundleStage* stage)
    -> flatbuffers::Offset<regfx::shader::BundleStage> {
  using namespace regfx::shader;
  if (!stage) return {};
  auto entrypoint = CopyString(builder, stage->entrypoint());
  auto uniforms = CopyVectorOfTables(builder, stage->uniforms(), [&](const UniformDescription* u) {
    return CreateUniformDescription(builder, CopyString(builder, u->name()), u->location(), u->binding(), u->size());
  });
  auto textures = CopyVectorOfTables(builder, stage->textures(), [&](const UniformTexture* t) {
    return CreateUniformTexture(builder, CopyString(builder, t->name()), t->set(), t->binding());
  });
  auto storage_buffers = CopyVectorOfTables(builder, stage->storage_buffers(), [&](const StorageBufferDescription* b) {
    return CreateStorageBufferDescription(builder, CopyString(builder, b->name()), b->location(), b->binding(), b->size());
  });
  auto attributes = CopyVectorOfTables(builder, stage->attributes(), [&](const VertexInputAttribute* a) {
    return CreateVertexInputAttribute(builder, a->location(), a->format(), a->offset(), a->normalized(), a->binding());
  });
  auto shader = stage->shader() ? builder.CreateVector(stage->shader()->data(), stage->shader()->size()) : flatbuffers::Offset<flatbuffers::Vector<uint8_t>>();
  return CreateBundleStage(builder, stage->stage(), entrypoint, uniforms, textures, storage_buffers, stage->geometry_stride(), stage->instance_stride(),
                           attributes, shader, stage->local_size_x(), stage->local_size_y(), stage->local_size_z());
}

auto MergeBundles(std::span<const uint8_t> bundle, std::span<const uint8_t> previous) -> std::vector<uint8_t> {
  using namespace regfx::shader;
  const auto verify = [](std::span<const uint8_t> bytes) {
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    return !bytes.empty() && verifier.VerifyBuffer<BundleStages>("RGFX");
  };
  if (!verify(bundle)) throw std::runtime_error("MergeBundles: the new bundle is not a valid rgsh file");
  if (!verify(previous)) return {bundle.begin(), bundle.end()};
  const auto* a = flatbuffers::GetRoot<BundleStages>(bundle.data());
  const auto* b = flatbuffers::GetRoot<BundleStages>(previous.data());
  flatbuffers::FlatBufferBuilder builder;
  const auto pick = [&](const BundleStage* mine, const BundleStage* theirs) { return CopyStage(builder, mine ? mine : theirs); };
  auto opengl = pick(a->opengl(), b->opengl());
  auto opengl_es3 = pick(a->opengl_es3(), b->opengl_es3());
  auto d3d12 = pick(a->d3d12(), b->d3d12());
  auto metal_mac = pick(a->metal_mac(), b->metal_mac());
  auto metal_ios = pick(a->metal_ios(), b->metal_ios());
  auto metal_ios_sim = pick(a->metal_ios_sim(), b->metal_ios_sim());
  auto vulkan = pick(a->vulkan(), b->vulkan());
  auto webgpu = pick(a->webgpu(), b->webgpu());
  builder.Finish(CreateBundleStages(builder, opengl, opengl_es3, d3d12, metal_mac, metal_ios, metal_ios_sim, vulkan, webgpu), "RGFX");
  auto span = builder.GetBufferSpan();
  return {span.begin(), span.end()};
}

auto ExtractBundle(std::span<const uint8_t> bundle, const Targets& targets) -> std::vector<uint8_t> {
  using namespace regfx::shader;
  flatbuffers::Verifier verifier(bundle.data(), bundle.size());
  if (bundle.empty() || !verifier.VerifyBuffer<BundleStages>("RGFX")) {
    throw std::runtime_error("ExtractBundle: not a valid rgsh file");
  }
  const auto* stages = flatbuffers::GetRoot<BundleStages>(bundle.data());
  flatbuffers::FlatBufferBuilder builder;
  const auto keep = [&](bool selected, const BundleStage* stage) {
    return selected ? CopyStage(builder, stage) : flatbuffers::Offset<BundleStage>();
  };
  auto opengl = keep(targets.gl, stages->opengl());
  auto opengl_es3 = keep(targets.gles, stages->opengl_es3());
  auto d3d12 = keep(targets.d3d12, stages->d3d12());
  auto metal_mac = keep(targets.metal, stages->metal_mac());
  auto metal_ios = keep(targets.metal, stages->metal_ios());
  auto metal_ios_sim = keep(targets.metal, stages->metal_ios_sim());
  auto vulkan = keep(targets.vulkan, stages->vulkan());
  auto webgpu = keep(targets.webgpu, stages->webgpu());
  builder.Finish(CreateBundleStages(builder, opengl, opengl_es3, d3d12, metal_mac, metal_ios, metal_ios_sim, vulkan, webgpu), "RGFX");
  auto span = builder.GetBufferSpan();
  return {span.begin(), span.end()};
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

  flatbuffers::FlatBufferBuilder builder;

  flatbuffers::Offset<regfx::shader::BundleStage> opengl;
  flatbuffers::Offset<regfx::shader::BundleStage> opengl_es3;
  flatbuffers::Offset<regfx::shader::BundleStage> d3d12;
  flatbuffers::Offset<regfx::shader::BundleStage> metal_mac;
  flatbuffers::Offset<regfx::shader::BundleStage> metal_ios;
  flatbuffers::Offset<regfx::shader::BundleStage> metal_ios_sim;
  flatbuffers::Offset<regfx::shader::BundleStage> vulkan;
  flatbuffers::Offset<regfx::shader::BundleStage> webgpu;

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
    auto refl = GetShaderReflection(spv, builder, options.instance_loc);
    compiler.set_common_options({
        .version = type == ShaderType::COMPUTE ? 430u : 330u,
        .enable_420pack_extension = false,
        .emit_push_constant_as_uniform_buffer = true,
        .enable_storage_image_qualifier_deduction = false,
        .force_zero_initialized_variables = true,
    });
    std::string glsl_code = compiler.compile();
    opengl = CreateBundleStage(builder, type, refl, ToBytes(glsl_code));
  }
  if (targets.gles) {
    std::vector<uint32_t> spv = CompileToSPIRV(source, type, true, true, OPENGL_ES_DEFINITIONS, options.include_dirs, filepath);
    if (spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V for OpenGL ES target");
    }
    spirv_cross::CompilerGLSL compiler(spv);
    RenameGLSLStageInterface(compiler, type);
    auto refl = GetShaderReflection(spv, builder, options.instance_loc);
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
    opengl_es3 = CreateBundleStage(builder, type, refl, ToBytes(glsl_code));
  }
  if (targets.vulkan) {
    std::vector<uint32_t> spv = CompileToSPIRV(source, type, false, false, VULKAN_DEFINITIONS, options.include_dirs, filepath);
    if (spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V for Vulkan target");
    }
    auto refl = GetShaderReflection(spv, builder, options.instance_loc);
    std::span spv_bytes(reinterpret_cast<const uint8_t*>(spv.data()), spv.size() * sizeof(uint32_t));
    vulkan = CreateBundleStage(builder, type, refl, spv_bytes);
  }
  if (targets.d3d12) {
    std::vector<uint32_t> refl_spv = CompileToSPIRV(source, type, false, false, DIRECTX_DEFINITIONS, options.include_dirs, filepath);
    if (refl_spv.empty()) {
      throw std::runtime_error("Failed to compile SPIR-V reflection data for DirectX target");
    }
    auto refl = GetShaderReflection(refl_spv, builder, options.instance_loc);
    auto dxil = CompileToDX(source, type, filepath, options.include_dirs);
    d3d12 = CreateBundleStage(builder, type, refl, dxil);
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
      auto refl = GetShaderReflection(spv, builder, options.instance_loc);
      std::string wgsl = CompileToWGSL(SplitCombinedImageSamplers(std::move(spv), filepath), filepath, basename, naga);
      if (options.dump_wgsl) {
        std::cout << "--- WGSL (" << filepath << ") ---\n" << wgsl << "\n--- END WGSL ---\n" << std::endl;
      }
      webgpu = CreateBundleStage(builder, type, refl, ToBytes(wgsl));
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
    auto refl = GetShaderReflection(spv, builder, options.instance_loc);

    std::string metal_entrypoint;
    auto metallib = CompileToMetal(parser.get_parsed_ir(), type, filepath, basename, targets.metal_target, metal_entrypoint, options.dump_msl);
    if (!metal_entrypoint.empty()) {
      refl.entrypoint = builder.CreateString(metal_entrypoint);
    }
    metal_mac = CreateBundleStage(builder, type, refl, metallib);
  }
#endif

  regfx::shader::BundleStagesBuilder stages_builder(builder);
  stages_builder.add_opengl(opengl);
  stages_builder.add_opengl_es3(opengl_es3);
  stages_builder.add_d3d12(d3d12);
  stages_builder.add_metal_mac(metal_mac);
  stages_builder.add_metal_ios(metal_ios);
  stages_builder.add_metal_ios_sim(metal_ios_sim);
  stages_builder.add_vulkan(vulkan);
  stages_builder.add_webgpu(webgpu);
  builder.Finish(stages_builder.Finish(), "RGFX");
  auto bytes_view = builder.GetBufferSpan();
  std::vector<uint8_t> bytes(bytes_view.begin(), bytes_view.end());

  return bytes;
}

}
