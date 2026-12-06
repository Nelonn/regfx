// The atlas (src/atlas.hpp) on a device that keeps its textures in memory: what ends up in a
// page after entries were added, uploaded as rects, evicted, put into the room of larger ones
// and thrown away with the whole atlas has to be, for every entry that is still valid, its own
// pixels with a transparent border around them - whatever was in the texture before.

#include "support/check.hpp"

#include <atlas.hpp>

#include <cstdlib>
#include <vector>

using namespace regfx;

namespace {

struct MemTexture final : Texture {
  TextureDesc desc;
  std::vector<uint8_t> pixels;

  explicit MemTexture(TextureDesc d) : desc(std::move(d)) {
    // Not cleared: an atlas page is whatever the allocation held.
    pixels.assign(static_cast<size_t>(desc.size.width) * desc.size.height * bytesPerPixel(desc.pixel_format), 0xCD);
  }
  auto getDesc() const -> const TextureDesc& override { return desc; }
};

struct MemBuffer final : Buffer {
  std::vector<uint8_t> bytes;

  explicit MemBuffer(size_t size) : bytes(size, 0xEE) {}
  void copyHostBuffer(size_t offset, ByteView data) override { std::memcpy(bytes.data() + offset, data.data(), data.size()); }
};

struct MemDevice final : Device {
  BackendType backend;
  size_t row_alignment;
  size_t textures_made = 0;

  MemDevice(BackendType backend_in, size_t row_alignment_in) : backend(backend_in), row_alignment(row_alignment_in) {}

  auto getBackendType() -> BackendType override { return backend; }
  auto getDeviceName() -> std::string override { return "memory"; }
  auto getMemoryInfo() -> MemoryInfo override { return {256, row_alignment}; }
  auto getGraphicsQueue() -> Queue* override { return nullptr; }
  auto createRenderProgram(RenderProgramDesc, ErrorCallback) -> Arc<Program> override { return nullptr; }
  auto createComputeProgram(ComputeProgramDesc, ErrorCallback) -> Arc<Program> override { return nullptr; }
  auto createRenderPipeline(RenderPipelineDesc) -> Arc<Pipeline> override { return nullptr; }
  auto createComputePipeline(ComputePipelineDesc) -> Arc<Pipeline> override { return nullptr; }
  auto createTexture(TextureDesc desc) -> Arc<Texture> override {
    textures_made++;
    return std::make_shared<MemTexture>(std::move(desc));
  }
  auto createSampler(SamplerDesc) -> Arc<Sampler> override { return nullptr; }
  auto createBuffer(BufferDesc desc) -> Arc<Buffer> override { return std::make_shared<MemBuffer>(desc.size); }
  auto createFence() -> Arc<Fence> override { return nullptr; }
  auto createCommandBuffer() -> Arc<CommandBuffer> override { return nullptr; }
  void waitForAllFences(std::span<Fence*>, uint64_t) override {}
};

/// Copies as a backend does: rows pitched to the row alignment on D3D12, tight elsewhere, and
/// (D3D12) a source that starts at a multiple of 512.
struct MemBlit final : BlitPassEncoder {
  MemDevice& device;
  size_t copies = 0;
  size_t bad_placements = 0;

  explicit MemBlit(MemDevice& device_in) : device(device_in) {}

  void generateMipmap(const Arc<Texture>&) override {}
  void copyBufferToTextureLevel(BufferView, const Arc<Texture>&, uint32_t, Size) override {}
  void copyTexture(const Arc<Texture>&, const Arc<Texture>&) override {}

  void copyBufferToTexture(BufferView src, const Arc<Texture>& dst, uint32_t dst_x, uint32_t dst_y, Size size) override {
    auto* buffer = static_cast<MemBuffer*>(src.buffer.get());
    auto* texture = static_cast<MemTexture*>(dst.get());
    const size_t bpp = bytesPerPixel(texture->desc.pixel_format);
    const size_t row = size.width * bpp;
    const bool dx12 = device.backend == BackendType::DirectX12;
    const size_t pitch = dx12 ? (row + device.row_alignment - 1) / device.row_alignment * device.row_alignment : row;
    copies++;
    if (dst_x + size.width > texture->desc.size.width || dst_y + size.height > texture->desc.size.height ||
        src.range.offset + (size.height - 1) * pitch + row > buffer->bytes.size() || (dx12 && src.range.offset % 512 != 0)) {
      bad_placements++;
      return;
    }
    for (uint32_t y = 0; y < size.height; y++) {
      std::memcpy(texture->pixels.data() + (static_cast<size_t>(dst_y + y) * texture->desc.size.width + dst_x) * bpp,
                  buffer->bytes.data() + src.range.offset + y * pitch, row);
    }
  }
};

struct Entry {
  uint32_t w = 0, h = 0;
  std::vector<uint8_t> pixels; // tightly packed, never 0
  UV uv;
  uint8_t page = 0;
  uint32_t slot = 0, generation = 0;
  uint64_t id = 0;
};

struct Harness {
  MemDevice device;
  Atlas atlas;
  MemBlit blit;
  std::vector<Entry> entries;
  uint64_t frame = 1;
  uint64_t next_id = 1;
  uint32_t seed = 12345;
  size_t stage_calls = 0;
  /// Buffers handed out by the stage, at an offset that is not 0, to catch a copy that
  /// forgets where its piece starts.
  std::vector<Arc<Buffer>> staged;

  Harness(BackendType backend, size_t row_alignment, PixelFormat format)
      : device(backend, row_alignment), atlas(&device, format, "test"), blit(device) {}

  auto random(uint32_t n) -> uint32_t {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % n;
  }

  auto add(uint32_t w, uint32_t h) -> bool {
    Entry e;
    e.w = w;
    e.h = h;
    e.id = next_id++;
    const size_t bpp = atlas.pixelSize();
    // Padded source rows, as FreeType's bitmaps are.
    const uint32_t pitch = static_cast<uint32_t>(w * bpp + 3);
    std::vector<uint8_t> source(static_cast<size_t>(pitch) * h, 0x77);
    e.pixels.resize(static_cast<size_t>(w) * h * bpp);
    for (uint32_t y = 0; y < h; y++) {
      for (size_t x = 0; x < w * bpp; x++) {
        const auto v = static_cast<uint8_t>(1 + (e.id * 31 + y * 7 + x * 3) % 255);
        source[static_cast<size_t>(y) * pitch + x] = v;
        e.pixels[static_cast<size_t>(y) * w * bpp + x] = v;
      }
    }
    const auto added = atlas.addEntry({source.data(), w, h, pitch}, e.id, frame);
    if (!added) return false;
    e.uv = added->uv;
    e.page = added->page;
    e.slot = added->slot;
    e.generation = added->generation;
    entries.push_back(std::move(e));
    return true;
  }

  void upload() {
    atlas.uploadDirty(&blit, [&](std::span<const uint8_t> bytes) -> BufferView {
      stage_calls++;
      constexpr size_t OFFSET = 1024;
      auto buffer = std::make_shared<MemBuffer>(OFFSET + bytes.size());
      buffer->copyHostBuffer(OFFSET, bytes);
      staged.push_back(buffer);
      return BufferView {buffer, Range {OFFSET, bytes.size()}};
    });
    CHECK(!atlas.hasPending());
    CHECK(blit.bad_placements == 0);
  }

  auto valid(const Entry& e) const -> bool { return atlas.isEntryValid(e.slot, e.generation, e.id); }

  auto countValid() const -> size_t {
    size_t n = 0;
    for (const Entry& e : entries) {
      n += valid(e);
    }
    return n;
  }

  /// Every valid entry reads back as its own pixels inside a transparent border.
  void verify(const char* what) {
    size_t wrong = 0, checked = 0;
    const size_t bpp = atlas.pixelSize();
    for (const Entry& e : entries) {
      if (!valid(e)) continue;
      checked++;
      const Arc<Texture> page = atlas.getPage(e.page);
      if (!page) {
        wrong++;
        continue;
      }
      const auto* texture = static_cast<const MemTexture*>(page.get());
      const uint32_t pw = texture->desc.size.width, ph = texture->desc.size.height;
      const auto x0 = static_cast<uint32_t>(std::lround(e.uv.min.x * static_cast<float>(pw)));
      const auto y0 = static_cast<uint32_t>(std::lround(e.uv.min.y * static_cast<float>(ph)));
      const auto x1 = static_cast<uint32_t>(std::lround(e.uv.max.x * static_cast<float>(pw)));
      const auto y1 = static_cast<uint32_t>(std::lround(e.uv.max.y * static_cast<float>(ph)));
      if (x1 - x0 != e.w || y1 - y0 != e.h || x0 == 0 || y0 == 0 || x1 >= pw || y1 >= ph) {
        wrong++;
        continue;
      }
      bool ok = true;
      for (uint32_t y = y0 - 1; y <= y1 && ok; y++) {
        for (uint32_t x = x0 - 1; x <= x1 && ok; x++) {
          const bool inside = x >= x0 && x < x1 && y >= y0 && y < y1;
          for (size_t c = 0; c < bpp && ok; c++) {
            const uint8_t got = texture->pixels[(static_cast<size_t>(y) * pw + x) * bpp + c];
            const uint8_t want = inside ? e.pixels[(static_cast<size_t>(y - y0) * e.w + (x - x0)) * bpp + c] : 0;
            ok = got == want;
          }
        }
      }
      wrong += !ok;
    }
    CHECK_MSG(wrong == 0, "%s: %zu of %zu valid entries do not read back", what, wrong, checked);
    // No two valid entries share a slot.
    std::vector<uint32_t> slots;
    for (const Entry& e : entries) {
      if (valid(e)) {
        slots.push_back(e.slot);
      }
    }
    std::sort(slots.begin(), slots.end());
    CHECK_MSG(std::adjacent_find(slots.begin(), slots.end()) == slots.end(), "%s: two valid entries in one slot", what);
  }
};

void run(const char* name, BackendType backend, size_t row_alignment, PixelFormat format) {
  std::printf("%s\n", name);
  Harness h(backend, row_alignment, format);
  const uint32_t first_rows = Atlas::FIRST_PAGE_BYTES / (Atlas::ATLAS_WIDTH * h.atlas.pixelSize());

  // Nothing is allocated before the first entry.
  CHECK(h.atlas.getPageCount() == 0 && h.atlas.textureBytes() == 0);
  CHECK(h.atlas.packNodeCount() == 0);

  // A few small entries (the text of a panel): one small page, not a full one.
  for (int i = 0; i < 40; i++) {
    CHECK(h.add(4 + h.random(12), 4 + h.random(12)));
  }
  h.upload();
  CHECK(h.atlas.getPageCount() == 1);
  CHECK(h.atlas.textureBytes() == Atlas::SMALL_PAGE_BYTES[0]);
  CHECK(h.atlas.packNodeCount() < Atlas::ATLAS_WIDTH);
  h.verify("small page");

  // More than the small pages take: a page of each next level is added, nothing gives up its
  // room, and what was added before stays where it is.
  for (int i = 0; h.atlas.level() < Atlas::FULL_LEVEL; i++) {
    CHECK(h.add(8 + h.random(40), 8 + h.random(40)));
    if (i % 64 == 63) {
      h.upload();
    }
  }
  h.upload();
  CHECK(h.atlas.getPageCount() == 3);
  CHECK(h.countValid() == h.entries.size());
  h.verify("grown by levels");

  // Between recordings the atlas that has outgrown its small pages starts over with one page
  // of the level it reached: its entries are made again when they are next asked for.
  {
    const uint32_t epoch = h.atlas.epoch();
    h.frame += 130;
    for (const Entry& e : h.entries) {
      h.atlas.touchEntry(e.slot, h.frame);
    }
    CHECK(h.atlas.trim(h.frame));
    CHECK(h.atlas.epoch() == epoch + 1);
    CHECK(h.atlas.getPageCount() == 0 && h.countValid() == 0);
    CHECK(h.atlas.level() == Atlas::FULL_LEVEL);
  }

  // Entries of mixed sizes: several chunks of staging in one upload.
  const size_t stage_calls = h.stage_calls, copies = h.blit.copies;
  for (int i = 0; i < 400; i++) {
    CHECK(h.add(1 + h.random(60), 1 + h.random(60)));
  }
  h.upload();
  CHECK(h.atlas.getPageCount() == 1);
  CHECK(h.atlas.textureBytes() == Atlas::FIRST_PAGE_BYTES);
  CHECK(h.stage_calls > stage_calls + 1);
  CHECK(h.blit.copies == copies + 400);
  h.verify("mixed sizes");

  // Entries as tall as half the first page until it cannot hold more: the old ones (earlier
  // frames) give up their room, and the page count stays.
  const uint32_t big = std::min(first_rows / 2 - 2, 120u);
  size_t added = 0;
  for (int i = 0; i < 400; i++) {
    if (i % 20 == 0) {
      h.upload();
      h.frame++;
    }
    added += h.add(big, big);
  }
  h.upload();
  CHECK(added == 400);
  CHECK_MSG(h.countValid() < h.entries.size(), "nothing was evicted");
  h.verify("eviction");
  const size_t pages_full = h.atlas.getPageCount();

  // Small entries, more than the rest of the page takes: they go into the room of large ones
  // that are evicted for them, each inside a border of its own.
  h.frame++;
  const size_t large_before = h.countValid();
  size_t reused = 0;
  for (int i = 0; i < 40000 && reused < 200; i++) {
    const size_t slots_before = h.atlas.slotCount();
    CHECK(h.add(3 + h.random(8), 3 + h.random(8)));
    reused += h.atlas.slotCount() == slots_before; // no new slot: an old one was given away
    if (i % 500 == 499) {
      h.upload();
    }
  }
  h.upload();
  CHECK_MSG(reused == 200, "small entries never took the room of large ones (%zu)", reused);
  CHECK(h.countValid() > large_before);
  CHECK(h.atlas.getPageCount() == pages_full);
  h.verify("small in the room of large");

  // An entry no slot has room for, all others in use this frame: a new page, twice as tall.
  h.frame++;
  for (const Entry& e : h.entries) {
    if (h.valid(e)) {
      h.atlas.touchEntry(e.slot, h.frame);
    }
  }
  const size_t before_tall = h.atlas.getPageCount();
  CHECK(h.add(900, first_rows + 40));
  h.upload();
  CHECK(h.atlas.getPageCount() == before_tall + 1);
  h.verify("tall entry");

  // The generation of a slot names one entry for good.
  {
    const Entry& last = h.entries.back();
    CHECK(h.atlas.isEntryValid(last.slot, last.generation, last.id));
    CHECK(!h.atlas.isEntryValid(last.slot, last.generation + 1, last.id));
    CHECK(!h.atlas.isEntryValid(last.slot, last.generation, last.id + 1));
  }

  // Most of it stale, more than one page: the atlas starts over. Nothing is valid any more,
  // and what is added afterwards goes to a first page again.
  const uint32_t epoch = h.atlas.epoch();
  h.frame += Atlas::STALE_FRAMES + 200;
  CHECK(h.atlas.trim(h.frame));
  CHECK(h.atlas.takeRetired().size() > 1);
  CHECK(h.atlas.epoch() == epoch + 1);
  CHECK(h.atlas.getPageCount() == 0 && h.atlas.textureBytes() == 0);
  CHECK(h.countValid() == 0);
  CHECK(h.atlas.level() == 0);
  for (int i = 0; i < 100; i++) {
    CHECK(h.add(1 + h.random(20), 1 + h.random(20)));
  }
  h.upload();
  CHECK(h.atlas.getPageCount() == 1);
  CHECK(h.atlas.textureBytes() == Atlas::SMALL_PAGE_BYTES[0]);
  CHECK(h.countValid() == 100);
  h.verify("after starting over");

  // One page, still in use: it stays.
  h.frame += 300;
  for (const Entry& e : h.entries) {
    if (h.valid(e)) {
      h.atlas.touchEntry(e.slot, h.frame);
    }
  }
  CHECK(!h.atlas.trim(h.frame));
  CHECK(h.atlas.getPageCount() == 1 && h.countValid() == 100);

  // Not asked for in a long time: gone.
  h.frame += Atlas::STALE_FRAMES + 200;
  h.atlas.trim(h.frame);
  CHECK(h.atlas.getPageCount() == 0 && h.countValid() == 0);
}

} // namespace

int main() {
  run("R8, tight rows", BackendType::Vulkan, 1, PixelFormat::R8Unorm);
  run("R8, rows pitched to 256 and pieces placed at 512 (D3D12)", BackendType::DirectX12, 256, PixelFormat::R8Unorm);
  run("RGBA8, tight rows", BackendType::OpenGL, 16, PixelFormat::R8G8B8A8Unorm);
  run("RGBA8, rows pitched to 256 and pieces placed at 512 (D3D12)", BackendType::DirectX12, 256, PixelFormat::R8G8B8A8Unorm);
  return regfx_test::finish();
}
