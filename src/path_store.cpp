#include "trace.hpp"
#include "path_store.hpp"
#include "context_internal.hpp"
#include "path_internal.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <xmmintrin.h>
#else
#define _mm_prefetch(p, hint) ((void) (p))
#define _MM_HINT_T0 0
#endif

namespace regfx {

namespace {

constexpr uint32_t PAGE_WIDTH = path::SEG_TEX_WIDTH;
constexpr uint32_t PAGE_MIN_ROWS = 16;    // 65k points, 256 KB
constexpr uint32_t PAGE_MAX_ROWS = 4096;  // 16.8M points, 64 MB
constexpr size_t TEXEL_BYTES = 2 * sizeof(uint32_t); // two points
constexpr size_t ROW_BYTES = static_cast<size_t>(PAGE_WIDTH) * TEXEL_BYTES;
/// Room a new page has over what is drawn from it. The slack is what a frame's changes are
/// written to before the rows of what they replace are found free.
constexpr double PAGE_SLACK = 1.5;
/// ... and when the page before it did not last this many frames.
constexpr double PAGE_SLACK_BUSY = 2.0;
constexpr uint64_t PAGE_BUSY_FRAMES = 30;
/// A page that stays more than twice the size a new one would get is replaced after this
/// many frames.
constexpr uint32_t PAGE_SHRINK_FRAMES = 300;
/// Frames without use after which things are let go (see PathStore::maintain).
constexpr uint64_t STAGING_IDLE_FRAMES = 8;
constexpr uint64_t SCRATCH_IDLE_FRAMES = 30;
constexpr uint32_t LIST_IDLE_FRAMES = 120;
constexpr uint64_t STORE_IDLE_FRAMES = 600;
/// Only paths larger than this many tiles (2048 x 2048 px) are cut down to the visible region;
/// a smaller mesh covers the whole path and does not depend on the clip.
constexpr double CLIP_THRESHOLD_TILES = 128.0 * 128.0;
/// How far ahead record() looks for the draw that matches when the next one does not.
constexpr size_t RESYNC_WINDOW = 8;
/// Draws tiled at least this often count as changing all the time (PathDraw::heat).
constexpr uint8_t HOT = 2;

std::atomic<uint32_t> g_next_store_id {1};

auto msSince(std::chrono::steady_clock::time_point t0) -> double {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

/// Rows of a page for `texels` texels in use.
auto pageRows(uint64_t texels, double slack) -> uint32_t {
  const uint64_t rows = static_cast<uint64_t>(static_cast<double>(texels) * slack) / PAGE_WIDTH + 2;
  return static_cast<uint32_t>(std::clamp<uint64_t>((rows + 15) & ~uint64_t {15}, PAGE_MIN_ROWS, PAGE_MAX_ROWS));
}

auto sameStroke(const PathDraw& d, const PathFrame& frame, const Stroke* stroke) -> bool {
  if (!stroke) return d.stroke_width < 0.0f;
  if (d.stroke_width != std::max(stroke->width, 0.0f) || d.cap != static_cast<uint8_t>(stroke->cap) ||
      d.join != static_cast<uint8_t>(stroke->join) || d.miter_limit != stroke->miter_limit) {
    return false;
  }
  const uint8_t n = std::min<uint8_t>(stroke->dash.count, Dash::MAX_INTERVALS);
  if (d.dash_count != n) return false;
  if (n == 0) return true;
  const Dash& dash = frame.dashes[d.dash_index];
  return dash.phase == stroke->dash.phase && std::equal(dash.intervals, dash.intervals + n, stroke->dash.intervals);
}

void setStroke(PathDraw& d, PathFrame& frame, const Stroke* stroke) {
  d.dash_count = 0;
  if (!stroke) {
    d.stroke_width = -1.0f;
    return;
  }
  d.stroke_width = std::max(stroke->width, 0.0f);
  d.miter_limit = stroke->miter_limit;
  d.cap = static_cast<uint8_t>(stroke->cap);
  d.join = static_cast<uint8_t>(stroke->join);
  d.dash_count = std::min<uint8_t>(stroke->dash.count, Dash::MAX_INTERVALS);
  if (d.dash_count) {
    d.dash_index = static_cast<uint32_t>(frame.dashes.size());
    frame.dashes.push_back(stroke->dash);
  }
}

auto strokeOf(const PathDraw& d, const PathFrame& frame) -> Stroke {
  Stroke s;
  s.width = d.stroke_width;
  s.miter_limit = d.miter_limit;
  s.cap = static_cast<Cap>(d.cap);
  s.join = static_cast<Join>(d.join);
  if (d.dash_count) {
    s.dash = frame.dashes[d.dash_index];
  }
  return s;
}

/// Device bounds, culling and the clip dependence of a draw whose matrix, clip and local
/// bounds are set.
void locate(PathDraw& d) {
  d.flags &= static_cast<uint8_t>(~(PathDraw::CULLED | PathDraw::CLIP_DEPENDENT));
  const float tx = d.m[4], ty = d.m[5];
  if (!std::isfinite(tx) || !std::isfinite(ty) || std::abs(tx) > 1e7f || std::abs(ty) > 1e7f) {
    d.flags |= PathDraw::CULLED;
    return;
  }
  const float floor_x = std::floor(tx), floor_y = std::floor(ty);
  d.dx = static_cast<int32_t>(floor_x);
  d.dy = static_cast<int32_t>(floor_y);
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  const float lx[2] = {d.local[0], d.local[2]}, ly[2] = {d.local[1], d.local[3]};
  for (int i = 0; i < 4; i++) {
    const float px = lx[i & 1], py = ly[i >> 1];
    const float x = d.m[0] * px + d.m[2] * py + tx, y = d.m[1] * px + d.m[3] * py + ty;
    x0 = std::min(x0, x);
    y0 = std::min(y0, y);
    x1 = std::max(x1, x);
    y1 = std::max(y1, y);
  }
  if (!(x1 >= x0) || !(y1 >= y0)) {
    d.flags |= PathDraw::CULLED;
    return;
  }
  float outset = 1.0f;
  if (d.stroke_width >= 0.0f) {
    const float scale = std::sqrt(d.m[0] * d.m[0] + d.m[1] * d.m[1] + d.m[2] * d.m[2] + d.m[3] * d.m[3]);
    const float reach = d.join == static_cast<uint8_t>(Join::Miter) ? std::max(d.miter_limit, 1.42f) : 1.42f;
    outset += d.stroke_width * 0.5f * reach * scale + 1.0f;
  }
  d.dev[0] = x0 - outset;
  d.dev[1] = y0 - outset;
  d.dev[2] = x1 + outset;
  d.dev[3] = y1 + outset;
  const float cl = static_cast<float>(d.clip[0]), ct = static_cast<float>(d.clip[1]);
  const float cr = static_cast<float>(d.clip[2]), cb = static_cast<float>(d.clip[3]);
  if (d.dev[2] <= cl || d.dev[3] <= ct || d.dev[0] >= cr || d.dev[1] >= cb) {
    d.flags |= PathDraw::CULLED;
    return;
  }
  const bool inside = d.dev[0] >= cl && d.dev[1] >= ct && d.dev[2] <= cr && d.dev[3] <= cb;
  const double tiles = (static_cast<double>(d.dev[2]) - d.dev[0]) * (static_cast<double>(d.dev[3]) - d.dev[1]) /
                       (pathr::TILE * pathr::TILE);
  if (!inside && tiles > CLIP_THRESHOLD_TILES) {
    d.flags |= PathDraw::CLIP_DEPENDENT;
  }
}

/// Whether the mesh of the draw is one any draw of the same path with the same key can use
/// (and so may be found through the path).
auto shareable(const PathDraw& d) -> bool {
  return d.dash_count == 0 && !(d.flags & PathDraw::CLIP_DEPENDENT);
}

auto keyOf(const PathDraw& d) -> PathMeshKey {
  PathMeshKey key;
  key.a = d.m[0];
  key.b = d.m[1];
  key.c = d.m[2];
  key.d = d.m[3];
  key.frac_x = d.m[4] - static_cast<float>(d.dx);
  key.frac_y = d.m[5] - static_cast<float>(d.dy);
  if (d.stroke_width >= 0.0f) {
    key.stroke_width = d.stroke_width;
    key.miter_limit = d.join == static_cast<uint8_t>(Join::Miter) ? d.miter_limit : 0.0f;
    key.cap = d.cap;
    key.join = d.join;
  } else {
    key.fill_rule = static_cast<uint8_t>(d.path.getFillRule());
  }
  return key;
}

/// path::Instance size word of a mesh tile (see shaders/path.vert.hlsl).
auto quadSize(const pathr::Tile& t) -> int32_t {
  if (t.seg_count == 0) return t.w | (pathr::TILE << 16);
  return (t.w & 0xFF) | ((t.w >> 8) << 16) | ((t.x & (pathr::TILE - 1)) << 21) | ((t.y & (pathr::TILE - 1)) << 26);
}

/// Tile instances of one draw, written to `out`, which has room for one instance per tile of
/// the mesh. Tiles that are not visible leave zero-sized instances behind.
void emitInstances(const PathDraw& d, path::Instance* out) {
  const PathMesh& pm = *d.mesh.get();
  const pathr::Tile* tiles = pm.tiles();
  const uint32_t tile_count = pm.tile_count;
  const int32_t cl = d.clip[0], ct = d.clip[1], cr = d.clip[2], cb = d.clip[3];
  const int32_t ox = d.dx + pm.origin_x, oy = d.dy + pm.origin_y;
  const uint32_t rule_bit = pm.even_odd ? path::EVEN_ODD_BIT : 0u;
  const uint32_t first_texel = pm.page_offset;
  const vec4 color {d.color[0], d.color[1], d.color[2], d.color[3]};
  if (ox >= cl && oy >= ct && ox + pm.grid_w * pathr::TILE <= cr && oy + pm.grid_h * pathr::TILE <= cb) {
    // Entirely visible (the common case): no per-tile tests.
    for (uint32_t i = 0; i < tile_count; i++) {
      const pathr::Tile& t = tiles[i];
      *out++ = {{ox + t.x, oy + t.y, quadSize(t), t.backdrop}, {first_texel + t.seg_offset, t.seg_count | rule_bit}, color};
    }
    return;
  }
  for (uint32_t i = 0; i < tile_count; i++) {
    const pathr::Tile& t = tiles[i];
    const int32_t y = oy + t.y;
    int32_t x = ox + t.x;
    int32_t x1 = x + (t.seg_count ? (t.w & 0xFF) : t.w);
    if (y >= cb || y + pathr::TILE <= ct || x >= cr || x1 <= cl) {
      *out++ = path::Instance {};
      continue;
    }
    int32_t size = quadSize(t);
    if (t.seg_count == 0) {
      // A solid run needs no tile-relative coordinates: cut it to what is visible.
      x = std::max(x, cl);
      x1 = std::min(x1, cr);
      size = (x1 - x) | (pathr::TILE << 16);
    }
    *out++ = {{x, y, size, t.backdrop}, {first_texel + t.seg_offset, t.seg_count | rule_bit}, color};
  }
}

} // namespace

auto PathMesh::create(uint32_t tile_capacity) -> PathMesh* {
  void* memory = std::malloc(sizeof(PathMesh) + static_cast<size_t>(tile_capacity) * sizeof(pathr::Tile));
  if (!memory) return nullptr;
  PathMesh* mesh = new (memory) PathMesh();
  mesh->tile_capacity = tile_capacity;
  return mesh;
}

// ---------------------------------------------------------------------------------------------
// Workers
// ---------------------------------------------------------------------------------------------

PathWorkers::PathWorkers() {
  // The caller is one of the workers; leave a core for whatever else the application runs.
  const unsigned hw = std::thread::hardware_concurrency();
  size_t helpers = hw > 2 ? std::min<size_t>(hw - 2, 15) : 0;
  // REGFX_PATH_THREADS=<n>: total number of threads tiling may use (1 = only the caller).
  if (const char* env = std::getenv("REGFX_PATH_THREADS")) {
    const long wanted = std::strtol(env, nullptr, 10);
    if (wanted >= 1) {
      helpers = std::min<size_t>(static_cast<size_t>(wanted) - 1, 63);
    }
  }
  for (size_t i = 0; i < helpers; i++) {
    threads.emplace_back([this, i] { loop(i + 1); });
  }
}

PathWorkers::~PathWorkers() {
  {
    std::lock_guard<std::mutex> lock(mutex);
    stop = true;
  }
  wake.notify_all();
  for (std::thread& t : threads) {
    t.join();
  }
}

void PathWorkers::work(size_t worker) {
  for (;;) {
    const size_t n = total.load(std::memory_order_acquire);
    // Small enough that one expensive item does not hold up its neighbours, large enough that
    // the shared counter is not contended.
    const size_t chunk = std::clamp<size_t>(n / (count() * 16), 1, 64);
    const size_t begin = next.fetch_add(chunk, std::memory_order_relaxed);
    if (begin >= n) return;
    const size_t end = std::min(begin + chunk, n);
    const auto* fn = job.load(std::memory_order_acquire);
    for (size_t i = begin; i < end; i++) {
      (*fn)(i, worker);
    }
  }
}

void PathWorkers::loop(size_t worker) {
  uint64_t seen = 0;
  std::unique_lock<std::mutex> lock(mutex);
  for (;;) {
    wake.wait(lock, [&] { return stop || round != seen; });
    if (stop) return;
    seen = round;
    active++;
    lock.unlock();
    work(worker);
    lock.lock();
    if (--active == 0) {
      done.notify_all();
    }
  }
}

void PathWorkers::run(size_t n, const std::function<void(size_t, size_t)>& fn) {
  if (n == 0) return;
  if (threads.empty() || n < 16) {
    for (size_t i = 0; i < n; i++) {
      fn(i, 0);
    }
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    job.store(&fn, std::memory_order_release);
    next.store(0, std::memory_order_relaxed);
    total.store(n, std::memory_order_release);
    round++;
  }
  wake.notify_all();
  work(0);
  // Helpers that woke up late find nothing left; wait for the ones that are still inside.
  std::unique_lock<std::mutex> lock(mutex);
  done.wait(lock, [&] { return active == 0; });
  // No helper may start this round after we return (`fn` dies with the caller's frame).
  total.store(0, std::memory_order_release);
}

// ---------------------------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------------------------

PathStore::PathStore() : id(g_next_store_id.fetch_add(1, std::memory_order_relaxed)) {}

auto PathStore::record(PathFrame& frame, const Path& path, const Matrix2D& matrix, const Stroke* stroke, const float color[4],
                       const int32_t clip[4], uint32_t& out_index, float out_dev[4]) -> bool {
  RG_TRACE_SCOPE("regfx::PathStore::record");
  const PathData* data = path.getData();
  const auto matches = [&](const PathDraw& d) { return d.path.getData() == data; };

  // The entry of last frame's draw at this position, if this is the same path.
  PathDraw* entry = nullptr;
  if (frame.aligned) {
    if (frame.count < frame.draws.size() && matches(frame.draws[frame.count])) {
      entry = &frame.draws[frame.count];
    } else {
      // A draw was added or removed: look a little ahead, and from here on append.
      const size_t end = std::min(frame.draws.size(), frame.count + 1 + RESYNC_WINDOW);
      for (size_t j = frame.count + 1; j < end; j++) {
        if (!matches(frame.draws[j])) continue;
        frame.old.assign(std::make_move_iterator(frame.draws.begin() + static_cast<ptrdiff_t>(frame.count)),
                         std::make_move_iterator(frame.draws.end()));
        frame.draws.resize(frame.count);
        frame.old_cursor = j - frame.count;
        frame.aligned = false;
        frame.exact = false;
        break;
      }
    }
  }
  if (!frame.aligned) {
    PathDraw* found = nullptr;
    const size_t end = std::min(frame.old.size(), frame.old_cursor + 1 + RESYNC_WINDOW);
    for (size_t j = frame.old_cursor; j < end; j++) {
      if (matches(frame.old[j])) {
        found = &frame.old[j];
        frame.old_cursor = j + 1;
        break;
      }
    }
    frame.draws.emplace_back();
    entry = &frame.draws.back();
    if (found) {
      *entry = std::move(*found);
    } else {
      entry->path = Path(); // marks "no previous draw" below
    }
  } else if (!entry) {
    if (frame.count == frame.draws.size()) {
      frame.draws.emplace_back();
    }
    entry = &frame.draws[frame.count];
    *entry = PathDraw {};
  }
  out_index = static_cast<uint32_t>(frame.count++);
  PathDraw& d = *entry;

  const bool same_clip = d.clip[0] == clip[0] && d.clip[1] == clip[1] && d.clip[2] == clip[2] && d.clip[3] == clip[3];
  const bool same_color = d.color[0] == color[0] && d.color[1] == color[1] && d.color[2] == color[2] && d.color[3] == color[3];
  const bool known = d.path.getData() == data && data != nullptr && d.path.getFillRule() == path.getFillRule() &&
                     sameStroke(d, frame, stroke);
  const bool same_linear = known && d.m[0] == matrix.a && d.m[1] == matrix.b && d.m[2] == matrix.c && d.m[3] == matrix.d;

  // 1. Identical to last frame: nothing to do, nothing written.
  if (same_linear && d.m[4] == matrix.tx && d.m[5] == matrix.ty && same_clip && same_color && !(d.flags & PathDraw::BUILD)) {
    stats.exact++;
    if (d.flags & PathDraw::CULLED) return false;
    std::memcpy(out_dev, d.dev, sizeof(d.dev));
    return true;
  }
  frame.exact = false;
  for (int i = 0; i < 4; i++) {
    d.color[i] = color[i];
    d.clip[i] = clip[i];
  }

  // 2. Moved by whole pixels (or only the color / clip changed): the mesh still fits.
  if (same_linear && !(d.flags & (PathDraw::STALE | PathDraw::CLIP_DEPENDENT | PathDraw::BUILD)) && d.mesh) {
    const float fx = matrix.tx - std::floor(matrix.tx), fy = matrix.ty - std::floor(matrix.ty);
    if (fx == d.m[4] - static_cast<float>(d.dx) && fy == d.m[5] - static_cast<float>(d.dy)) {
      d.m[4] = matrix.tx;
      d.m[5] = matrix.ty;
      locate(d);
      if (!(d.flags & PathDraw::CLIP_DEPENDENT)) {
        stats.moved++;
        if (d.flags & PathDraw::CULLED) return false;
        std::memcpy(out_dev, d.dev, sizeof(d.dev));
        return true;
      }
    }
  }

  // 3. A new draw, or one that has to be tiled again.
  if (!known) {
    // New at this position: this is the only case that looks at the path itself.
    d.path = path;
    d.mesh.reset();
    d.tile_count = 0;
    d.epoch = 0;
    d.heat = 0;
    if (path.isEmpty()) {
      d.flags = PathDraw::CULLED | PathDraw::STALE;
      return false;
    }
    const Rect bounds = path.getBounds();
    d.local[0] = bounds.min_x;
    d.local[1] = bounds.min_y;
    d.local[2] = bounds.max_x;
    d.local[3] = bounds.max_y;
    setStroke(d, frame, stroke);
    d.flags = 0;
  }
  d.m[0] = matrix.a;
  d.m[1] = matrix.b;
  d.m[2] = matrix.c;
  d.m[3] = matrix.d;
  d.m[4] = matrix.tx;
  d.m[5] = matrix.ty;
  locate(d);
  if (d.flags & PathDraw::CULLED) {
    // Not worth tiling while it is invisible; remember that the mesh is out of date.
    d.flags |= PathDraw::STALE;
    d.flags &= static_cast<uint8_t>(~PathDraw::BUILD);
    return false;
  }
  if (!known && shareable(d)) {
    // The path may have been drawn this way before, at another position in the frame or by
    // another canvas: it remembers its last mesh. That is only of use while this store's page
    // still has its points. (A mesh of another store is never looked into past `owner`, which
    // does not change while anyone else can hold the mesh: see build().)
    PathMesh* slot = static_cast<PathMesh*>(data->getMesh());
    if (slot && resident(slot) && slot->key == keyOf(d)) {
      d.tile_count = slot->tile_count;
      d.epoch = page.epoch;
      d.mesh = PathMeshRef::adopt(slot);
      std::memcpy(out_dev, d.dev, sizeof(d.dev));
      return true;
    }
    PathCache::release(slot);
  }
  // (A BUILD flag left over from a frame that was recorded but never encoded is harmless: the
  // list is what resolve() goes by, and it starts empty every frame.)
  frame.build_list.push_back(out_index);
  d.flags |= PathDraw::BUILD;
  d.flags &= static_cast<uint8_t>(~PathDraw::STALE);
  if (d.heat < 255) {
    d.heat++;
  }
  std::memcpy(out_dev, d.dev, sizeof(d.dev));
  return true;
}

// ---------------------------------------------------------------------------------------------
// Tiling
// ---------------------------------------------------------------------------------------------

auto PathStore::getWorkers() -> PathWorkers& {
  if (!workers) {
    workers = std::make_unique<PathWorkers>();
  }
  if (scratch_builders.size() < workers->count()) {
    scratch_builders.resize(workers->count());
  }
  return *workers;
}

void PathStore::build(PathFrame& frame, PathDraw& d, Scratch& scratch, size_t worker) {
  RG_TRACE_SCOPE("regfx::PathStore::build");
  const Stroke stroke = strokeOf(d, frame);
  pathr::BuildParams params;
  params.matrix = Matrix2D(d.m[0], d.m[1], d.m[2], d.m[3], d.m[4] - static_cast<float>(d.dx), d.m[5] - static_cast<float>(d.dy));
  params.stroke = d.stroke_width >= 0.0f ? &stroke : nullptr;
  params.fill_rule = d.path.getFillRule();
  // A mesh that depends on the clip is tiled again whenever the clip or the position
  // changes, so the clip it was cut to is always the draw's.
  params.has_clip = (d.flags & PathDraw::CLIP_DEPENDENT) != 0;
  params.clip_l = d.clip[0] - d.dx;
  params.clip_t = d.clip[1] - d.dy;
  params.clip_r = d.clip[2] - d.dx;
  params.clip_b = d.clip[3] - d.dy;
  scratch.builder.build(d.path, params, scratch.mesh);
  const pathr::Mesh& src = scratch.mesh;
  const uint32_t tile_count = static_cast<uint32_t>(src.tiles.size());

  d.flags &= static_cast<uint8_t>(~PathDraw::BUILD);
  d.epoch = 0;
  d.tile_count = 0;

  // Tile into the mesh this draw already has when nothing else uses it: an animated path
  // then keeps its storage from frame to frame. The path's slot may hold it too; it is taken
  // out first, so that from here on nobody can get hold of a mesh that is being rewritten
  // (whoever got it before still has a reference, and then it is left alone).
  const PathData* data = d.path.getData();
  PathMesh* mesh = d.mesh.get();
  if (mesh) {
    data->clearMesh(mesh);
    const bool fits = mesh->tile_capacity >= tile_count && mesh->tile_capacity <= tile_count * 4 + 8;
    if (!fits || mesh->refs.load(std::memory_order_acquire) != 1) {
      d.mesh.reset();
      mesh = nullptr;
    }
  }
  if (!mesh) {
    // A little room: the number of tiles of a path that moves changes all the time.
    mesh = PathMesh::create(tile_count <= 1 ? tile_count : tile_count + tile_count / 4);
    if (!mesh) return;
    d.mesh = PathMeshRef::adopt(mesh);
  }

  // The pieces go to this worker's scratch as points and from there to the page, later in
  // the same resolve(); the mesh only keeps the tiles, pointing into its range of texels.
  const size_t room = (scratch.used + src.segments.size()) * 2;
  if (scratch.points.size() < room) {
    scratch.points.resize(room + room / 8);
  }
  uint32_t* points = scratch.points.data() + scratch.used * 2;
  uint32_t texel_count = 0;
  pathr::Tile* tiles = mesh->tiles();
  for (uint32_t i = 0; i < tile_count; i++) {
    pathr::Tile t = src.tiles[i];
    if (t.seg_count) {
      const uint32_t n = pathr::packPieces(src.segments.data() + t.seg_offset, t.seg_count, points + static_cast<size_t>(texel_count) * 2);
      t.seg_offset = texel_count;
      t.seg_count = n;
      texel_count += n;
    }
    tiles[i] = t;
  }
  mesh->owner = id;
  mesh->page_epoch = 0;
  mesh->page_offset = 0;
  mesh->texel_count = texel_count;
  mesh->built_serial = serial;
  mesh->pending = static_cast<uint32_t>(scratch.used);
  mesh->pending_worker = static_cast<uint16_t>(worker);
  mesh->even_odd = src.even_odd;
  mesh->origin_x = src.origin_x;
  mesh->origin_y = src.origin_y;
  mesh->grid_w = src.grid_w;
  mesh->grid_h = src.grid_h;
  mesh->tile_count = tile_count;
  mesh->key = keyOf(d);
  scratch.used += texel_count;
  d.tile_count = tile_count;
  if (shareable(d)) {
    data->setMesh(mesh);
  }
}

void PathStore::buildAll(PathFrame& frame, std::span<const uint32_t> list) {
  RG_TRACE_SCOPE("regfx::PathStore::buildAll");
  if (list.empty()) return;
  const auto t0 = std::chrono::steady_clock::now();
  const size_t build_count = list.size();
  getWorkers().run(build_count, [&](size_t i, size_t worker) {
    // Tiling a small path is mostly waiting for memory: its data and its mesh are separate
    // blocks that nothing has touched since last frame. Ask for the ones a few items ahead
    // now (first the objects, then what they point to).
    if (i + 8 < build_count) {
      const PathDraw& ahead = frame.draws[list[i + 8]];
      _mm_prefetch(reinterpret_cast<const char*>(ahead.path.getData()), _MM_HINT_T0);
      _mm_prefetch(reinterpret_cast<const char*>(ahead.mesh.get()), _MM_HINT_T0);
    }
    if (i + 4 < build_count) {
      const PathDraw& ahead = frame.draws[list[i + 4]];
      if (const PathData* data = ahead.path.getData()) {
        _mm_prefetch(reinterpret_cast<const char*>(data->verbs.data()), _MM_HINT_T0);
        _mm_prefetch(reinterpret_cast<const char*>(data->points.data()), _MM_HINT_T0);
        _mm_prefetch(reinterpret_cast<const char*>(data->points.data()) + 64, _MM_HINT_T0);
      }
      if (const PathMesh* mesh = ahead.mesh.get()) {
        _mm_prefetch(reinterpret_cast<const char*>(mesh) + 64, _MM_HINT_T0);
      }
    }
    build(frame, frame.draws[list[i]], scratch_builders[worker], worker);
  });
  stats.builds += build_count;
  stats.build_ms += msSince(t0);
}

// ---------------------------------------------------------------------------------------------
// The page
// ---------------------------------------------------------------------------------------------

void PathStore::ensurePoints(PathFrame& frame) {
  extra_builds.clear();
  const size_t n = frame.count;
  for (size_t i = 0; i < n; i++) {
    PathDraw& d = frame.draws[i];
    if (d.flags & PathDraw::CULLED) continue;
    if (d.epoch == page.epoch && page.epoch != 0) continue;
    if (const PathMesh* mesh = d.mesh.get()) {
      if (resident(mesh)) {
        d.epoch = page.epoch;
        continue;
      }
      if (mesh->owner == id && mesh->built_serial == serial) continue; // its points are in the scratch
    }
    extra_builds.push_back(static_cast<uint32_t>(i));
  }
  buildAll(frame, extra_builds);
}

void PathStore::unplace(PathFrame& frame) {
  for (uint32_t i : placed) {
    PathDraw& d = frame.draws[i];
    d.epoch = 0;
    // (A draw that was only stamped because its mesh was in the page has no UPLOAD flag.)
    if (d.flags & PathDraw::UPLOAD) {
      d.mesh->page_epoch = 0;
    }
    d.flags &= static_cast<uint8_t>(~PathDraw::UPLOAD);
  }
  placed.clear();
  visited.clear();
  upload.spans.clear();
  upload.rows = 0;
}

auto PathStore::place(PathFrame& frame, bool partial) -> bool {
  RG_TRACE_SCOPE("regfx::PathStore::place");
  placed.clear();
  visited.clear();
  upload.spans.clear();
  upload.rows = 0;

  // Next fit through the free runs. Whole rows are what is free: the rows a run is entered
  // into are uploaded as they are, so nothing that is still drawn may share them.
  size_t run = 0;
  uint64_t pos = 0, end = 0;
  bool open = false;
  const auto take = [&](uint32_t count, uint32_t& offset) -> bool {
    for (;;) {
      if (!open) {
        if (run >= page.free_runs.size()) return false;
        const Run& r = page.free_runs[run];
        pos = static_cast<uint64_t>(r.row0) * PAGE_WIDTH;
        end = static_cast<uint64_t>(r.row1) * PAGE_WIDTH;
        visited.push_back({r.row0, r.row0});
        open = true;
      }
      if (pos + count <= end) {
        offset = static_cast<uint32_t>(pos);
        pos += count;
        visited.back().row1 = static_cast<uint32_t>((pos + PAGE_WIDTH - 1) / PAGE_WIDTH);
        return true;
      }
      run++;
      open = false;
    }
  };

  // In an empty page the draws that are tiled again all the time go behind the ones that
  // stay: their rows then come free as a whole, frame after frame, and the rest never has to
  // make room.
  const bool empty = page.free_runs.size() == 1 && page.free_runs[0].row0 == 0 && page.free_runs[0].row1 == page.rows;
  const size_t n = frame.count;
  for (int pass = 0; pass < (empty ? 2 : 1); pass++) {
    for (size_t i = 0; i < n; i++) {
      PathDraw& d = frame.draws[i];
      if ((d.flags & PathDraw::CULLED) || !d.mesh || d.epoch == page.epoch) continue;
      if (empty && (d.heat >= HOT) != (pass == 1)) continue;
      PathMesh* mesh = d.mesh.get();
      if (resident(mesh)) {
        // Placed a moment ago, for another draw of the same mesh.
        d.epoch = page.epoch;
        placed.push_back(static_cast<uint32_t>(i));
        continue;
      }
      if (mesh->owner != id || mesh->built_serial != serial) continue; // no points to place
      uint32_t offset = 0;
      if (mesh->texel_count != 0 && !take(mesh->texel_count, offset)) {
        if (partial) continue;
        unplace(frame);
        return false;
      }
      mesh->page_epoch = page.epoch;
      mesh->page_offset = offset;
      d.epoch = page.epoch;
      if (mesh->texel_count != 0) {
        d.flags |= PathDraw::UPLOAD;
      }
      placed.push_back(static_cast<uint32_t>(i));
    }
  }

  // What is left free, and the rows to send.
  runs_after.clear();
  for (size_t j = 0; j < page.free_runs.size(); j++) {
    const Run& r = page.free_runs[j];
    if (j >= visited.size()) {
      runs_after.push_back(r);
      continue;
    }
    const Run& v = visited[j];
    if (v.row1 > v.row0) {
      upload.spans.push_back({v.row0, v.row1 - v.row0, upload.rows});
      upload.rows += v.row1 - v.row0;
    }
    if (v.row1 < r.row1) {
      runs_after.push_back({v.row1, r.row1});
    }
  }
  return true;
}

void PathStore::sweep(PathFrame& frame, bool keep_culled) {
  // Everything a draw of the frame still draws from keeps its place and moves to a new
  // epoch; whatever else thinks it has points in the page (draws that are gone, meshes that
  // were replaced, another canvas's list) is left behind in the old one.
  const uint32_t old_epoch = page.epoch;
  if (next_epoch == 0) {
    next_epoch = 1;
  }
  const uint32_t fresh = next_epoch++;
  row_used.assign(page.rows, 0);
  const size_t n = frame.draws.size();
  for (size_t i = 0; i < n; i++) {
    PathDraw& d = frame.draws[i];
    if (i + 8 < n) {
      _mm_prefetch(reinterpret_cast<const char*>(frame.draws[i + 8].mesh.get()), _MM_HINT_T0);
    }
    PathMesh* mesh = d.mesh.get();
    if (!mesh || mesh->owner != id || old_epoch == 0) {
      d.epoch = 0;
      continue;
    }
    if (mesh->page_epoch == fresh) { // kept for another draw of the same mesh
      d.epoch = fresh;
      continue;
    }
    if (mesh->page_epoch != old_epoch || (!keep_culled && (d.flags & PathDraw::CULLED))) {
      d.epoch = 0;
      continue;
    }
    mesh->page_epoch = fresh;
    d.epoch = fresh;
    if (mesh->texel_count != 0) {
      const uint32_t r0 = mesh->page_offset / PAGE_WIDTH;
      const uint32_t r1 = std::min((mesh->page_offset + mesh->texel_count - 1) / PAGE_WIDTH, page.rows - 1);
      for (uint32_t r = r0; r <= r1; r++) {
        row_used[r] = 1;
      }
    }
  }
  page.epoch = fresh;
  page.free_runs.clear();
  for (uint32_t r = 0; r < page.rows;) {
    if (row_used[r]) {
      r++;
      continue;
    }
    uint32_t e = r + 1;
    while (e < page.rows && !row_used[e]) {
      e++;
    }
    page.free_runs.push_back({r, e});
    r = e;
  }
  stats.sweeps++;
}

auto PathStore::startPage(ContextPrivate* context, uint64_t texels, uint64_t frame_index) -> bool {
  // A page that was large enough by the usual measure and still did not last gets more room
  // (too much of the scene changes every frame for the slack to take it).
  const bool busy = page.texture && frame_index - page.created_frame < PAGE_BUSY_FRAMES && page.rows >= pageRows(texels, PAGE_SLACK);
  const uint32_t rows = pageRows(texels, busy ? PAGE_SLACK_BUSY : PAGE_SLACK);
  TextureDesc desc;
  desc.size = {PAGE_WIDTH, rows};
  desc.pixel_format = PixelFormat::R16G16B16A16Uint;
  desc.usage = RG_TEXTURE_USAGE_SHADER_READ;
  desc.label = "PathPoints";
  Arc<Texture> texture = context->getDevice()->createTexture(desc);
  if (!texture) return false;
  // Frames that are still on their way to the screen draw from the old one.
  if (page.texture) {
    context->deferRelease(std::move(page.texture));
  }
  if (next_epoch == 0) {
    next_epoch = 1;
  }
  page = Page {};
  page.texture = std::move(texture);
  page.rows = rows;
  page.epoch = next_epoch++;
  page.free_runs.push_back({0, rows});
  page.created_frame = frame_index;
  page.last_used_frame = frame_index;
  stats.pages++;
  return true;
}

auto PathStore::acquireStaging(ContextPrivate* context, size_t bytes, uint64_t frame_index) -> Staging* {
  RG_TRACE_SCOPE("regfx::PathStore::acquireStaging");
  // One that the GPU is done with (the copies of the last frames may still be pending) and
  // that is not far larger than needed: those are left to expire.
  for (Staging& st : staging) {
    if (st.size >= bytes && st.size <= bytes * 4 + (256u << 10) && st.last_used_frame + TRANSIENT_FRAME_SLOTS < frame_index + 1 &&
        st.last_used_frame != frame_index) {
      return &st;
    }
  }
  // An eighth more than asked for, so that the next frames, which need about as much, fit.
  size_t step = 64u << 10;
  while (step * 8 < bytes) {
    step *= 2;
  }
  const size_t size = alignUp(bytes, step);
  BufferDesc desc;
  desc.size = size;
  desc.usage = RG_BUFFER_USAGE_TRANSFER_SRC;
  desc.mode = StorageMode::HostVisible;
  desc.label = "PathPointsUpload";
  Arc<Buffer> buffer = context->getDevice()->createBuffer(desc);
  if (!buffer) return nullptr;
  staging.push_back({std::move(buffer), size, 0});
  return &staging.back();
}

// ---------------------------------------------------------------------------------------------
// Resolving
// ---------------------------------------------------------------------------------------------

auto PathStore::resolve(ContextPrivate* context, PathFrame& frame, uint64_t frame_index) -> Arc<Texture> {
  RG_TRACE_SCOPE("regfx::PathStore::resolve");
  // Draws of last frame that were not repeated are gone.
  if (frame.aligned && frame.draws.size() > frame.count) {
    frame.draws.resize(frame.count);
    frame.exact = false;
  }
  frame.old.clear();
  // The lists keep their memory from frame to frame, but not memory of a larger past.
  if (!frame.aligned) {
    frame.old_idle = 0;
  } else if (frame.old.capacity() != 0 && ++frame.old_idle > LIST_IDLE_FRAMES) {
    std::vector<PathDraw>().swap(frame.old);
  }
  // (The list of draws: once it has stopped growing, so that it is not copied every frame.)
  const size_t slack = frame.draws.capacity() - frame.draws.size();
  if (slack > frame.draws.size() + 64 || (slack > frame.draws.size() / 16 + 64 && frame.resolved && frame.resolved_count == frame.count)) {
    frame.draws.shrink_to_fit();
  }
  if (frame.build_list.capacity() > frame.count + 1024 && frame.build_list.size() * 4 < frame.build_list.capacity()) {
    std::vector<uint32_t>(frame.build_list).swap(frame.build_list);
  }
  const size_t n = frame.count;
  if (n == 0) {
    frame.resolved = false;
    return nullptr;
  }

  // A page far larger than what is drawn from it (the scene got smaller) is replaced by one
  // that fits, once that has lasted.
  bool replace = false;
  if (page.texture && page.rows > PAGE_MIN_ROWS && pageRows(page.live_texels, PAGE_SLACK) * 2 < page.rows) {
    replace = ++shrink_votes > PAGE_SHRINK_FRAMES;
  } else {
    shrink_votes = 0;
  }

  // The whole frame repeats: the instances of last frame are still right.
  if (!replace && frame.exact && frame.resolved && frame.resolved_count == n && frame.resolved_epoch == page.epoch && page.texture) {
    page.last_used_frame = frame_index;
    return page.texture;
  }
  PathWorkers& pool = getWorkers();
  last_build_frame = frame_index;
  if (++serial == 0) {
    serial = 1;
  }
  for (Scratch& s : scratch_builders) {
    // What a worker packs in a frame goes up and down with what moves; its buffer follows
    // down when it has been more than twice too large for a while.
    s.peak = std::max(s.peak, s.used);
    if ((serial & 63) == 0) {
      if (s.points.capacity() > s.peak * 4 + (64u << 10) / sizeof(uint32_t)) {
        std::vector<uint32_t>().swap(s.points);
        s.points.resize(s.peak * 2 + s.peak / 4);
      }
      s.peak = 0;
    }
    s.used = 0;
    s.live = 0;
  }

  // 1. Tile what changed, on all cores.
  buildAll(frame, frame.build_list);

  // 2. Points: everything visible has to be in the page. First into rows known to be free;
  // then, with the rows found again that nothing in the frame draws from; then without what
  // is in the frame but out of sight. When that is not enough either, the page is too small.
  bool fits = false;
  if (page.texture && !replace) {
    ensurePoints(frame);
    fits = place(frame, false);
    if (!fits) {
      sweep(frame, true);
      fits = place(frame, false);
    }
    if (!fits) {
      sweep(frame, false);
      fits = place(frame, false);
    }
  }
  if (!fits) {
    // A new page. Nothing is in it: whatever is visible and was not tiled in this frame is
    // tiled now, which also tells how large the page has to be.
    if (next_epoch == 0) {
      next_epoch = 1;
    }
    page.epoch = next_epoch++;
    ensurePoints(frame);
    uint64_t texels = 0;
    for (size_t i = 0; i < n; i++) {
      const PathDraw& d = frame.draws[i];
      if (!(d.flags & PathDraw::CULLED) && d.mesh) {
        texels += d.mesh->texel_count;
      }
    }
    if (!startPage(context, texels, frame_index)) {
      frame.resolved = false;
      return nullptr;
    }
    // (More points than the largest page holds: the last paths of the frame are not drawn.)
    place(frame, true);
    shrink_votes = 0;
  }
  page.last_used_frame = frame_index;

  // New points go to the page in whole rows, through a staging buffer.
  uint8_t* stage = nullptr;
  if (upload.rows != 0) {
    const auto t0 = std::chrono::steady_clock::now();
    const size_t bytes = static_cast<size_t>(upload.rows) * ROW_BYTES;
    Staging* slot = acquireStaging(context, bytes, frame_index);
    if (!slot) {
      // Tried again next frame; no draw may refer to texels that were never written.
      unplace(frame);
      frame.resolved = false;
      return nullptr;
    }
    slot->last_used_frame = frame_index;
    upload.buffer = slot->buffer;
    // Straight into the staging buffer where it stays mapped; elsewhere into memory of our
    // own that flush() hands over in one call. Texels between and after the meshes are
    // never read, so whatever is there is uploaded as it is.
    stage = upload.buffer->getMappedData();
    if (!stage) {
      upload.local.resize(bytes);
      stage = upload.local.data();
      upload.local_frame = frame_index;
    }
    upload.bytes = bytes;
    upload.mapped = stage != upload.local.data();
    upload.pending = true;
    stats.upload_ms += msSince(t0);
  }
  page.free_runs.swap(runs_after);

  // 3. Instances and new points. Every draw has its own block of both, so they are written
  // on all cores (this is also the one pass that has to visit every mesh).
  if (frame.starts.capacity() > (n + 1) * 2 + 1024) {
    std::vector<uint32_t>().swap(frame.starts);
  }
  frame.starts.resize(n + 1);
  uint32_t total = 0;
  for (size_t i = 0; i < n; i++) {
    const PathDraw& d = frame.draws[i];
    frame.starts[i] = total;
    if ((d.flags & PathDraw::CULLED) || !d.mesh || d.epoch != page.epoch) continue;
    total += d.tile_count;
  }
  frame.starts[n] = total;
  if (frame.instances.capacity() > static_cast<size_t>(total) * 2 + 4096) {
    std::vector<path::Instance>().swap(frame.instances);
  }
  frame.instances.resize(total);
  path::Instance* out = frame.instances.data();
  const auto emit = [&](size_t i, size_t worker) {
    PathDraw& d = frame.draws[i];
    if ((d.flags & PathDraw::CULLED) || !d.mesh || d.epoch != page.epoch) return;
    const PathMesh* mesh = d.mesh.get();
    if (d.flags & PathDraw::UPLOAD) {
      d.flags &= static_cast<uint8_t>(~PathDraw::UPLOAD);
      // The span of rows the mesh was placed in, and where that is in the staging buffer.
      const uint32_t row = mesh->page_offset / PAGE_WIDTH;
      auto span = std::upper_bound(upload.spans.begin(), upload.spans.end(), row, [](uint32_t r, const Span& s) { return r < s.row0; });
      --span;
      const size_t texel = static_cast<size_t>(span->stage_row) * PAGE_WIDTH + (mesh->page_offset - span->row0 * PAGE_WIDTH);
      std::memcpy(stage + texel * TEXEL_BYTES, scratch_builders[mesh->pending_worker].points.data() + static_cast<size_t>(mesh->pending) * 2,
                  static_cast<size_t>(mesh->texel_count) * TEXEL_BYTES);
    }
    scratch_builders[worker].live += mesh->texel_count;
    if (frame.starts[i + 1] != frame.starts[i]) {
      emitInstances(d, out + frame.starts[i]);
    }
  };
  if (total > 20000 || upload.rows != 0) {
    pool.run(n, emit);
  } else {
    for (size_t i = 0; i < n; i++) {
      emit(i, 0);
    }
  }
  page.live_texels = 0;
  for (const Scratch& s : scratch_builders) {
    page.live_texels += s.live;
  }
  frame.resolved = true;
  frame.resolved_count = n;
  frame.resolved_epoch = page.epoch;

  // Dash patterns of draws that are gone pile up; compact them now and then.
  if (frame.dashes.size() > 256) {
    std::vector<Dash> live;
    for (PathDraw& d : frame.draws) {
      if (!d.dash_count) continue;
      live.push_back(frame.dashes[d.dash_index]);
      d.dash_index = static_cast<uint32_t>(live.size() - 1);
    }
    frame.dashes.swap(live);
  }
  return page.texture;
}

void PathStore::flush(ContextPrivate*, CommandBuffer* cmd, uint64_t) {
  RG_TRACE_SCOPE("regfx::PathStore::flush");
  if (!upload.pending) return;
  upload.pending = false;
  if (!upload.buffer || !page.texture || upload.spans.empty()) {
    upload.buffer.reset();
    return;
  }
  const auto t0 = std::chrono::steady_clock::now();
  if (!upload.mapped) {
    upload.buffer->copyHostBuffer(0, {upload.local.data(), upload.bytes});
  }
  BlitPassEncoder* blit = cmd->beginBlitPass();
  for (const Span& span : upload.spans) {
    blit->copyBufferToTexture(BufferView {upload.buffer, Range {static_cast<size_t>(span.stage_row) * ROW_BYTES, static_cast<size_t>(span.rows) * ROW_BYTES}},
                              page.texture, 0, span.row0, Size {PAGE_WIDTH, span.rows});
  }
  cmd->endBlitPass(blit);
  upload.buffer.reset();
  upload.spans.clear();
  upload.rows = 0;
  stats.upload_ms += msSince(t0);
}

void PathStore::maintain(ContextPrivate* context, PathFrame& frame, uint64_t frame_index) {
  // Staging buffers are only needed in frames that tile something.
  std::erase_if(staging, [&](Staging& st) {
    if (st.last_used_frame + STAGING_IDLE_FRAMES >= frame_index) return false;
    context->deferRelease(std::move(st.buffer));
    return true;
  });
  if (staging.empty() && staging.capacity() != 0) {
    std::vector<Staging>().swap(staging);
  }
  if (!upload.pending && upload.local.capacity() != 0 && upload.local_frame + STAGING_IDLE_FRAMES < frame_index) {
    std::vector<uint8_t>().swap(upload.local);
  }
  // So is the tilers' scratch memory (the threads stay: they cost nothing while they wait).
  if (!scratch_builders.empty() && last_build_frame + SCRATCH_IDLE_FRAMES < frame_index) {
    std::vector<Scratch>().swap(scratch_builders);
    std::vector<uint32_t>().swap(extra_builds);
    std::vector<uint32_t>().swap(placed);
    std::vector<uint8_t>().swap(row_used);
  }
  // Nothing has drawn a path for a long time: the page and the list of draws go as well.
  // (`frame` is empty while a canvas is recording into it, and then the page is in use.)
  if (page.texture && page.last_used_frame + STORE_IDLE_FRAMES < frame_index) {
    context->deferRelease(std::move(page.texture));
    page = Page {};
    frame = PathFrame {};
  }
}

void PathStore::purge(PathFrame& frame, bool frame_lent) {
  // Points resolve() wrote that flush() has not sent yet: a frame is being encoded.
  if (upload.pending) return;
  std::vector<Staging>().swap(staging);
  upload = Upload {};
  std::vector<Scratch>().swap(scratch_builders);
  std::vector<uint32_t>().swap(extra_builds);
  std::vector<uint32_t>().swap(placed);
  std::vector<uint8_t>().swap(row_used);
  if (!frame_lent && page.texture) {
    page = Page {};
    frame = PathFrame {};
  }
}

auto PathStore::getMemory(const PathFrame& frame) const -> Memory {
  Memory m;
  std::vector<const PathMesh*> seen;
  for (const PathDraw& d : frame.draws) {
    if (d.mesh) {
      seen.push_back(d.mesh.get());
    }
  }
  std::sort(seen.begin(), seen.end());
  seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
  for (const PathMesh* mesh : seen) {
    m.meshes += mesh->bytes() + 16; // + what malloc keeps per block
  }
  m.draws = frame.draws.capacity() * sizeof(PathDraw) + frame.old.capacity() * sizeof(PathDraw) +
            frame.dashes.capacity() * sizeof(Dash) + frame.build_list.capacity() * sizeof(uint32_t);
  m.instances = frame.instances.capacity() * sizeof(path::Instance) + frame.starts.capacity() * sizeof(uint32_t);
  for (const Scratch& s : scratch_builders) {
    m.scratch += s.builder.bytes() + s.mesh.bytes() + s.points.capacity() * sizeof(uint32_t);
  }
  m.scratch += upload.local.capacity() + extra_builds.capacity() * sizeof(uint32_t) + placed.capacity() * sizeof(uint32_t) + row_used.capacity();
  if (page.texture) {
    m.gpu_pages += page.rows * ROW_BYTES;
  }
  for (const Staging& st : staging) {
    m.gpu_staging += st.size;
  }
  m.points = static_cast<size_t>(page.live_texels) * TEXEL_BYTES;
  return m;
}

void PathStore::clear() {
  upload = Upload {};
  page = Page {};
  staging.clear();
}

} // namespace regfx
