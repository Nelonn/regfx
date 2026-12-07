// The rgsh format (internal/shader_bundle.hpp): what is written reads back the same, anything
// short of a whole file is refused, a stage of an unknown target is skipped, and every file of
// prebuilt/ reads with a stage of the stage its name says.

#include "support/check.hpp"

#include <shader_bundle.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace regfx::shader;

namespace {

auto sampleStage() -> Stage {
  static const uint8_t CODE[] = {1, 2, 3, 4, 5, 0, 255};
  Stage s;
  s.stage = ShaderStage::Vertex;
  s.entrypoint = "main";
  s.geometry_stride = 24;
  s.instance_stride = 16;
  s.uniforms = {{"Uniforms", 0, 2, 64}};
  s.textures = {{"tex", 1, 0, 0}, {"mask", 1, 1, 0}};
  s.storage_buffers = {{"Data", 0, 5, 128}};
  s.attributes = {{0, InputFormat::Float2, 0, false, VertexBinding::Geometry},
                  {1, InputFormat::UInt4, 8, true, VertexBinding::Instance}};
  s.code = CODE;
  return s;
}

auto sameResources(const std::vector<Resource>& a, const std::vector<Resource>& b) -> bool {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++) {
    if (a[i].name != b[i].name || a[i].set != b[i].set || a[i].binding != b[i].binding || a[i].size != b[i].size) return false;
  }
  return true;
}

auto sameStage(const Stage& a, const Stage& b) -> bool {
  if (a.attributes.size() != b.attributes.size()) return false;
  for (size_t i = 0; i < a.attributes.size(); i++) {
    const auto& x = a.attributes[i];
    const auto& y = b.attributes[i];
    if (x.location != y.location || x.format != y.format || x.offset != y.offset || x.normalized != y.normalized || x.binding != y.binding) {
      return false;
    }
  }
  return a.stage == b.stage && a.entrypoint == b.entrypoint && a.geometry_stride == b.geometry_stride &&
         a.instance_stride == b.instance_stride && a.local_size == b.local_size && sameResources(a.uniforms, b.uniforms) &&
         sameResources(a.textures, b.textures) && sameResources(a.storage_buffers, b.storage_buffers) &&
         std::equal(a.code.begin(), a.code.end(), b.code.begin(), b.code.end());
}

void testRoundTrip() {
  Bundle bundle;
  stageOf(bundle, Target::Vulkan) = sampleStage();
  Stage compute;
  compute.stage = ShaderStage::Compute;
  compute.entrypoint = "cs_main";
  compute.local_size = {8, 8, 1};
  stageOf(bundle, Target::WebGPU) = compute;

  const std::vector<uint8_t> bytes = writeBundle(bundle);
  const std::optional<Bundle> back = readBundle(bytes);
  CHECK(back.has_value());
  if (!back) return;
  for (size_t t = 0; t < TARGET_COUNT; t++) {
    CHECK_MSG(bundle[t].has_value() == (*back)[t].has_value(), "target %zu", t);
    if (bundle[t] && (*back)[t]) CHECK_MSG(sameStage(*bundle[t], *(*back)[t]), "target %zu", t);
  }

  // Every prefix, and the file with a byte more, is refused.
  for (size_t cut = 0; cut < bytes.size(); cut++) {
    CHECK_MSG(!readBundle(std::span(bytes).first(cut)), "prefix of %zu bytes", cut);
  }
  std::vector<uint8_t> longer = bytes;
  longer.push_back(0);
  CHECK(!readBundle(longer));

  std::vector<uint8_t> bad_magic = bytes;
  bad_magic[0] = 'X';
  CHECK(!readBundle(bad_magic));
  std::vector<uint8_t> bad_version = bytes;
  bad_version[4] = 99;
  CHECK(!readBundle(bad_version));
}

void testCorruptCounts() {
  Bundle bundle;
  stageOf(bundle, Target::OpenGL) = sampleStage();
  const std::vector<uint8_t> bytes = writeBundle(bundle);
  // A huge count anywhere must fail, not allocate: flip every byte to 0xFF in turn.
  for (size_t i = 0; i < bytes.size(); i++) {
    std::vector<uint8_t> copy = bytes;
    copy[i] = 0xFF;
    (void)readBundle(copy); // only must not crash; some bytes (the code) stay valid
  }
  CHECK(true);
}

void testUnknownTargetSkipped() {
  Bundle bundle;
  stageOf(bundle, Target::OpenGL) = sampleStage();
  std::vector<uint8_t> bytes = writeBundle(bundle);
  // Append a stage of target 200 with a 3-byte payload, and count it.
  bytes.insert(bytes.end(), {200, 3, 0, 0, 0, 9, 9, 9});
  bytes[8] += 1;
  const std::optional<Bundle> back = readBundle(bytes);
  CHECK(back.has_value());
  if (back) CHECK(stageOf(*back, Target::OpenGL).has_value());
}

void testPrebuilt(const std::filesystem::path& dir) {
  int files = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
    if (entry.path().extension() != ".rgsh") continue;
    files++;
    std::ifstream file(entry.path(), std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const std::optional<Bundle> bundle = readBundle(bytes);
    const std::string name = entry.path().string();
    CHECK_MSG(bundle.has_value(), "%s does not read", name.c_str());
    if (!bundle) continue;
    const std::string stem = entry.path().stem().string(); // "path.vert"
    const ShaderStage expected = stem.ends_with(".vert") ? ShaderStage::Vertex
                                 : stem.ends_with(".frag") ? ShaderStage::Fragment
                                                           : ShaderStage::Compute;
    int stages = 0;
    for (const auto& stage : *bundle) {
      if (!stage) continue;
      stages++;
      CHECK_MSG(stage->stage == expected, "%s: stage of another kind", name.c_str());
      CHECK_MSG(!stage->code.empty() && !stage->entrypoint.empty(), "%s: no code or entrypoint", name.c_str());
    }
    CHECK_MSG(stages > 0, "%s: no stage", name.c_str());
  }
  CHECK_MSG(files > 0, "no rgsh file under %s", dir.string().c_str());
}

} // namespace

int main(int argc, char** argv) {
  testRoundTrip();
  testCorruptCounts();
  testUnknownTargetSkipped();
  if (argc > 1) testPrebuilt(argv[1]);
  return regfx_test::finish();
}
