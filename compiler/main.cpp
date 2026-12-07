#include <filesystem>
#include <fstream>
#include <format>
#include <iostream>
#include <sstream>
#include <rgshader.hpp>
#include <shader_bundle.hpp>

namespace fs = std::filesystem;

auto loadShaderSource(const fs::path& path) -> std::string {
  // Binary mode: text mode shrinks CRLF and leaves trailing NULs in the buffer.
  std::ifstream file(path, std::ios_base::in | std::ios_base::binary | std::ios_base::ate);
  if (!file.is_open()) {
    throw std::runtime_error("Failed to open shader file: " + path.string());
  }
  std::string code;
  code.resize(file.tellg());
  file.seekg(0, std::ios_base::beg);
  file.read(code.data(), code.size());
  return code;
}

auto loadFileBytes(const fs::path& path) -> std::vector<uint8_t> {
  std::ifstream file(path, std::ios_base::binary | std::ios_base::in | std::ios_base::ate);
  if (!file.is_open()) {
    throw std::runtime_error("Failed to open file: " + path.string());
  }
  std::vector<uint8_t> bytes;
  bytes.resize(file.tellg());
  file.seekg(0, std::ios_base::beg);
  file.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
  return bytes;
}

auto splitTargets(const std::vector<std::string>& values) -> std::vector<std::string> {
  std::vector<std::string> result;
  for (const auto& value : values) {
    std::stringstream stream(value);
    std::string item;
    while (std::getline(stream, item, ',')) {
      if (!item.empty()) {
        result.push_back(item);
      }
    }
  }
  return result;
}

void setAllTargets(rgshader::Targets& targets, bool enabled) {
  targets.gl = enabled;
  targets.gles = enabled;
  targets.vulkan = enabled;
  targets.d3d12 = enabled;
  targets.metal = enabled;
  targets.webgpu = enabled;
}

void setTarget(rgshader::Targets& targets, std::string_view name, bool enabled) {
  if (name == "all") {
    setAllTargets(targets, enabled);
  } else if (name == "gl" || name == "opengl") {
    targets.gl = enabled;
  } else if (name == "gles" || name == "opengles" || name == "opengl-es") {
    targets.gles = enabled;
  } else if (name == "vulkan" || name == "vk") {
    targets.vulkan = enabled;
  } else if (name == "d3d12" || name == "dx12" || name == "directx") {
    targets.d3d12 = enabled;
  } else if (name == "metal" || name == "mtl") {
    targets.metal = enabled;
  } else if (name == "webgpu" || name == "wgsl" || name == "wgpu") {
    targets.webgpu = enabled;
    targets.webgpu_explicit = enabled;
  } else {
    throw std::runtime_error(std::format("Unknown shader target: {}", name));
  }
}

auto shaderStageName(regfx::shader::ShaderStage stage) -> std::string_view {
  switch (stage) {
    case regfx::shader::ShaderStage::Vertex: return "Vertex";
    case regfx::shader::ShaderStage::Fragment: return "Fragment";
    case regfx::shader::ShaderStage::Compute: return "Compute";
  }
  return "";
}

auto inputFormatName(regfx::shader::InputFormat format) -> std::string_view {
  static constexpr std::string_view NAMES[] = {"Float", "Float2", "Float3", "Float4", "Int", "Int2", "Int3", "Int4", "UInt", "UInt2", "UInt3", "UInt4"};
  static_assert(std::size(NAMES) == regfx::shader::INPUT_FORMAT_COUNT);
  return NAMES[static_cast<size_t>(format)];
}

void dumpResources(std::string_view title, std::string_view set_name, const std::vector<regfx::shader::Resource>& items, bool with_size) {
  std::cout << "  " << title << " (" << items.size() << "):" << std::endl;
  for (const auto& item : items) {
    std::cout << "    - name: " << item.name << ", " << set_name << ": " << item.set << ", binding: " << item.binding;
    if (with_size) std::cout << ", size: " << item.size;
    std::cout << std::endl;
  }
}

void dumpStage(std::string_view name, const std::optional<regfx::shader::Stage>& stage) {
  std::cout << name << ":" << std::endl;
  if (!stage) {
    std::cout << "  <missing>" << std::endl;
    return;
  }
  std::cout << "  stage: " << shaderStageName(stage->stage) << std::endl;
  std::cout << "  entrypoint: " << stage->entrypoint << std::endl;
  std::cout << "  shader_bytes: " << stage->code.size() << std::endl;
  std::cout << "  geometry_stride: " << stage->geometry_stride << std::endl;
  std::cout << "  instance_stride: " << stage->instance_stride << std::endl;
  if (stage->stage == regfx::shader::ShaderStage::Compute) {
    std::cout << "  local_size: " << stage->local_size[0] << "x" << stage->local_size[1] << "x" << stage->local_size[2] << std::endl;
  }
  dumpResources("uniforms", "set/location", stage->uniforms, true);
  dumpResources("textures", "set", stage->textures, false);
  dumpResources("storage_buffers", "set/location", stage->storage_buffers, true);
  std::cout << "  attributes (" << stage->attributes.size() << "):" << std::endl;
  for (const auto& attr : stage->attributes) {
    std::cout << "    - location: " << attr.location
              << ", format: " << inputFormatName(attr.format)
              << ", offset: " << attr.offset
              << ", normalized: " << (attr.normalized ? "true" : "false")
              << ", binding: " << (attr.binding == regfx::shader::VertexBinding::Instance ? "Instance" : "Geometry") << std::endl;
  }
}

auto dumpShaderBundle(const fs::path& path) -> int {
  using regfx::shader::Target;
  std::vector<uint8_t> bytes = loadFileBytes(path);
  if (bytes.empty()) {
    std::cerr << "Empty shader bundle: " << path.string() << std::endl;
    return 1;
  }
  const std::optional<regfx::shader::Bundle> bundle = regfx::shader::readBundle(bytes);
  if (!bundle) {
    std::cerr << "Invalid rgsh bundle: " << path.string() << std::endl;
    return 1;
  }
  std::cout << "file: " << path.string() << std::endl;
  dumpStage("opengl", regfx::shader::stageOf(*bundle, Target::OpenGL));
  dumpStage("opengl_es3", regfx::shader::stageOf(*bundle, Target::OpenGLES3));
  dumpStage("d3d12", regfx::shader::stageOf(*bundle, Target::D3D12));
  dumpStage("metal_mac", regfx::shader::stageOf(*bundle, Target::MetalMac));
  dumpStage("metal_ios", regfx::shader::stageOf(*bundle, Target::MetalIOS));
  dumpStage("metal_ios_sim", regfx::shader::stageOf(*bundle, Target::MetalIOSSimulator));
  dumpStage("vulkan", regfx::shader::stageOf(*bundle, Target::Vulkan));
  dumpStage("webgpu", regfx::shader::stageOf(*bundle, Target::WebGPU));
  return 0;
}

#include "args.hxx"

auto main(int argc, char** argv) -> int {
  args::ArgumentParser parser("ReGfx shader compiler");
  args::HelpFlag help_arg(parser, "HELP", "Show this help menu.", {'h', "help"});
  args::Group group(parser, "Optionally choose one of:", args::Group::Validators::AtMostOne);
  args::Flag vert_flag(parser, "VERT", "Compile as a vertex shader", {'v', "vert"});
  args::Flag frag_flag(parser, "FRAG", "Compile as a fragment shader", {'f', "frag"});
  args::Flag compute_flag(parser, "COMPUTE", "Compile as a compute shader", {'c', "compute"});
  args::Flag dump_flag(parser, "DUMP", "Read an rgsh file and print its contents", {"dump"});
  args::ValueFlag<std::string> output_arg(parser, "OUTPUT", "Path to output file", {'o', "output"});
  args::ValueFlag<int> instance_loc_arg(parser, "INSTANCE_LOC", "Begin vertex location for instancing", {"instance-loc"});
  args::ValueFlagList<std::string> include_dirs_arg(parser, "INCLUDE_DIR", "Include directories", {'I'});
  args::ValueFlagList<std::string> target_arg(parser, "TARGET", "Only compile selected backend(s): all, gl, gles, vulkan, d3d12, metal, webgpu. Can be repeated or comma-separated.", {"target"});
  args::ValueFlagList<std::string> exclude_target_arg(parser, "TARGET", "Disable backend(s): gl, gles, vulkan, d3d12, metal, webgpu. Can be repeated or comma-separated.", {"exclude-target", "no-target"});
  args::Flag allow_opengl_compute_arg(parser, "ALLOW_OPENGL_COMPUTE", "Allow compute shaders to compile OpenGL/OpenGL ES stages", {"allow-opengl-compute"});
  args::Flag dump_msl_arg(parser, "DUMP_MSL", "Print generated MSL code", {"dump-msl"});
  args::Flag dump_wgsl_arg(parser, "DUMP_WGSL", "Print generated WGSL code", {"dump-wgsl"});
  args::ValueFlag<std::string> naga_arg(parser, "NAGA", "The naga executable for the WebGPU target (default: $REGFX_NAGA, else naga from PATH)", {"naga"});
  args::Flag extract_arg(parser, "EXTRACT", "Read an rgsh file and write only the stages of the --target backend(s) to --output", {"extract"});
  args::Flag merge_arg(parser, "MERGE", "Keep the stages of an existing output file that this run does not compile (D3D12 off Windows, Metal off macOS)", {"merge"});
  args::Positional<std::string> input_arg(parser, "INPUT", "Input file path");

  try {
    parser.ParseCLI(argc, argv);
  } catch (args::Help) {
    std::cout << parser;
    return 0;
  } catch (args::ParseError e) {
    std::cerr << e.what() << std::endl;
    std::cerr << parser;
    return 1;
  } catch (args::ValidationError e) {
    std::cerr << e.what() << std::endl;
    std::cerr << parser;
    return 1;
  }

  std::string_view input_file = args::get(input_arg);
  if (input_file.empty()) {
    std::cout << parser;
    return 1;
  }

  if (dump_flag) {
    try {
      return dumpShaderBundle(fs::absolute(input_file));
    } catch (std::runtime_error& e) {
      std::cerr << e.what() << std::endl;
      return 1;
    }
  }

  std::string output_file = args::get(output_arg);
  if (output_file.empty()) {
    size_t last_dot = input_file.find_last_of('.');
    size_t last_slash = input_file.find_last_of("/\\");

    if (last_dot != std::string::npos &&
        (last_slash == std::string::npos || last_dot > last_slash)) {
      output_file = std::format("{}.rgsh", input_file.substr(0, last_dot));
    } else {
      output_file = std::format("{}.rgsh", input_file);
    }
  }

  rgshader::CompileOptions compile_options;
  compile_options.instance_loc = static_cast<uint8_t>(args::get(instance_loc_arg));
  compile_options.include_dirs = args::get(include_dirs_arg);
  compile_options.allow_opengl_compute = static_cast<bool>(allow_opengl_compute_arg);
  compile_options.dump_msl = static_cast<bool>(dump_msl_arg);
  compile_options.dump_wgsl = static_cast<bool>(dump_wgsl_arg);
  compile_options.naga_path = args::get(naga_arg);

  auto explicit_targets = splitTargets(args::get(target_arg));
  if (!explicit_targets.empty()) {
    setAllTargets(compile_options.targets, false);
    for (const auto& target : explicit_targets) {
      setTarget(compile_options.targets, target, true);
    }
  }
  for (const auto& target : splitTargets(args::get(exclude_target_arg))) {
    setTarget(compile_options.targets, target, false);
  }

  if (extract_arg) {
    if (explicit_targets.empty() || !output_arg) {
      std::cerr << "--extract needs --target and --output" << std::endl;
      return 1;
    }
    try {
      const std::vector<uint8_t> bundle = rgshader::ExtractBundle(loadFileBytes(fs::absolute(input_file)), compile_options.targets);
      fs::path output_path(output_file);
      if (output_path.has_parent_path()) fs::create_directories(output_path.parent_path());
      std::ofstream file(output_path, std::ios_base::out | std::ios_base::binary | std::ios_base::trunc);
      if (!file.is_open()) throw std::runtime_error(std::format("Failed to open file: {}", output_file));
      file.write(reinterpret_cast<const char*>(bundle.data()), static_cast<std::streamsize>(bundle.size()));
      return 0;
    } catch (std::runtime_error& e) {
      std::cerr << e.what() << std::endl;
      return 1;
    }
  }

  fs::path input_path = fs::absolute(input_file);

  rgshader::ShaderType type =
      compute_flag || input_file.ends_with(".comp.hlsl") || input_file.ends_with(".comp") || input_file.ends_with(".cs.hlsl") || input_file.ends_with(".cs")
      ? rgshader::ShaderType::COMPUTE
      : input_file.ends_with(".vert.hlsl") || input_file.ends_with(".vert") || input_file.ends_with(".vs.hlsl") || input_file.ends_with(".vs")
        ? rgshader::ShaderType::VERTEX
        : rgshader::ShaderType::FRAGMENT;
  std::string source = loadShaderSource(input_path);
  std::vector<uint8_t> bundle_binary;
  try {
    bundle_binary = rgshader::CompileShader(source, type, input_path.string(), compile_options);
    if (merge_arg && fs::exists(output_file)) {
      bundle_binary = rgshader::MergeBundles(bundle_binary, loadFileBytes(output_file));
    }
  } catch (std::runtime_error e) {
    std::cerr << e.what() << std::endl;
    return 1;
  }

  if (fs::path output_path(output_file); output_path.has_parent_path()) {
    fs::create_directories(output_path.parent_path());
  }
  std::ofstream file(output_file, std::ios_base::out | std::ios_base::binary | std::ios_base::trunc);
  if (!file.is_open()) {
    throw std::runtime_error(std::format("Failed to open file: {}", output_file));
  }
  file.write(reinterpret_cast<const char*>(bundle_binary.data()), bundle_binary.size());
  file.close();

  return 0;
}
