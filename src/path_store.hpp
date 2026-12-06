#pragma once

#include <regfx/backend.hpp>
#include <regfx/path.hpp>
#include "path_internal.hpp"
#include "path_raster.hpp"
#include <shaders.hpp>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

namespace regfx {

class ContextPrivate;

/// What a tiled path was built for. The translation only enters through its fractional part:
/// a mesh is reused for any whole-pixel move (scrolling, dragging).
///
/// Dashed strokes and meshes cut to the clip are not described by it: those stay with the
/// draw that built them and are never looked up through the path.
struct PathMeshKey {
  float a = 1, b = 0, c = 0, d = 1;
  float frac_x = 0, frac_y = 0;
  float stroke_width = -1.0f; // < 0: fill
  float miter_limit = 0.0f;
  uint8_t cap = 0;
  uint8_t join = 0;
  uint8_t fill_rule = 0;
  uint8_t pad = 0;

  auto operator==(const PathMeshKey& o) const -> bool {
    return a == o.a && b == o.b && c == o.c && d == o.d && frac_x == o.frac_x && frac_y == o.frac_y &&
           stroke_width == o.stroke_width && miter_limit == o.miter_limit && cap == o.cap && join == o.join &&
           fill_rule == o.fill_rule;
  }
};

/// A tiled path: one block of memory, this header followed by its tile quads.
///
/// The line pieces themselves are not kept on the CPU at all. They are packed into points
/// (pathr::packPieces) while tiling, copied to the store's page texture in the same frame,
/// and from then on only exist there: `page_epoch` / `page_offset` say where. Should the page
/// lose them (it was replaced, or the range was given to something else), the path is tiled
/// again: the Path is the cache, this is only what a frame needs to draw it.
struct PathMesh : PathCache {
  uint32_t owner = 0;        // PathStore::id of the store that tiled it; only that store uses it
  uint32_t page_epoch = 0;   // allocation epoch of the owner's page the points are valid in
  uint32_t page_offset = 0;  // first texel
  uint32_t texel_count = 0;  // two points each
  uint32_t built_serial = 0; // PathStore::serial of the resolve() that packed the points ...
  uint32_t pending = 0;      // ... which are at this texel in the scratch of `pending_worker`
  uint16_t pending_worker = 0;
  bool even_odd = false;
  /// Device position of the grid origin, relative to the integer part of the matrix
  /// translation the mesh was built with.
  int32_t origin_x = 0;
  int32_t origin_y = 0;
  int32_t grid_w = 0; // tiles
  int32_t grid_h = 0;
  uint32_t tile_count = 0;
  uint32_t tile_capacity = 0;
  PathMeshKey key;

  auto tiles() -> pathr::Tile* { return reinterpret_cast<pathr::Tile*>(this + 1); }
  auto tiles() const -> const pathr::Tile* { return reinterpret_cast<const pathr::Tile*>(this + 1); }
  auto bytes() const -> size_t { return sizeof(PathMesh) + tile_capacity * sizeof(pathr::Tile); }

  /// A new mesh with room for `tile_capacity` tiles; the caller owns the one reference.
  static auto create(uint32_t tile_capacity) -> PathMesh*;
};
static_assert(std::is_trivially_destructible_v<PathMesh>);
static_assert(sizeof(PathMesh) % alignof(pathr::Tile) == 0);

/// Owning reference to a PathMesh.
class PathMeshRef {
public:
  PathMeshRef() = default;
  PathMeshRef(const PathMeshRef& o) : ptr(o.ptr) { PathCache::retain(ptr); }
  PathMeshRef(PathMeshRef&& o) noexcept : ptr(o.ptr) { o.ptr = nullptr; }
  ~PathMeshRef() { PathCache::release(ptr); }
  auto operator=(const PathMeshRef& o) -> PathMeshRef& {
    PathCache::retain(o.ptr);
    PathCache::release(ptr);
    ptr = o.ptr;
    return *this;
  }
  auto operator=(PathMeshRef&& o) noexcept -> PathMeshRef& {
    if (this != &o) {
      PathCache::release(ptr);
      ptr = o.ptr;
      o.ptr = nullptr;
    }
    return *this;
  }

  /// Takes over a reference the caller owns.
  static auto adopt(PathMesh* mesh) -> PathMeshRef {
    PathMeshRef ref;
    ref.ptr = mesh;
    return ref;
  }
  void reset() {
    PathCache::release(ptr);
    ptr = nullptr;
  }
  auto get() const -> PathMesh* { return ptr; }
  auto operator->() const -> PathMesh* { return ptr; }
  explicit operator bool() const { return ptr != nullptr; }

private:
  PathMesh* ptr = nullptr;
};

/// One Canvas::drawPath call, kept from frame to frame.
///
/// The list of a frame's draws is a dense array that survives into the next frame. drawPath
/// compares its arguments with the entry at the same position: the fields it needs for that
/// are the first cache line, and nothing behind a pointer is touched. See PathStore::record
/// for what happens on each outcome.
struct PathDraw {
  enum Flags : uint8_t {
    BUILD = 1,          // the mesh has to be tiled before this frame is drawn
    CULLED = 2,         // outside of the clip: draws nothing
    CLIP_DEPENDENT = 4, // the mesh only covers the clip (a path much larger than it)
    STALE = 8,          // the mesh does not match the matrix (tiling was skipped while culled)
    UPLOAD = 16,        // the points still have to be copied to the page (within resolve)
  };

  // --- compared on every draw ---
  Path path;            // pins the path data: pointer equality means "same geometry"
  float m[6] = {1, 0, 0, 1, 0, 0}; // a b c d tx ty, local -> device
  float color[4] = {0, 0, 0, 0};

  int32_t clip[4] = {0, 0, 0, 0}; // device region that is visible (l, t, r, b)
  float stroke_width = -1.0f;     // < 0: fill
  float miter_limit = 0.0f;
  uint8_t cap = 0;
  uint8_t join = 0;
  uint8_t dash_count = 0;
  uint8_t flags = 0;
  uint32_t dash_index = 0;        // PathFrame::dashes, when dash_count != 0

  // --- derived ---
  int32_t dx = 0, dy = 0;         // integer part of the translation: device offset of the mesh
  float local[4] = {0, 0, 0, 0};  // control bounds of the path
  float dev[4] = {0, 0, 0, 0};    // conservative device bounds (l, t, r, b)
  PathMeshRef mesh;
  uint32_t tile_count = 0;
  /// Page epoch at which the points of `mesh` were last seen in the page: while it is the
  /// page's current one, the draw is ready without a look at the mesh.
  uint32_t epoch = 0;
  /// How often the draw was tiled again (saturates): draws that keep changing are kept apart
  /// from the ones that stay when a page is laid out.
  uint8_t heat = 0;
};

/// The path draws of a frame and what they resolve to. Lives in the context between frames;
/// the canvas that is being recorded holds it.
struct PathFrame {
  std::vector<PathDraw> draws;
  size_t count = 0;        // draws recorded so far this frame (draws[count...] are last frame's)
  /// Once this frame's sequence of draws stops lining up with the last one, the rest of the
  /// old list moves here and draws are appended instead of updated in place.
  std::vector<PathDraw> old;
  size_t old_cursor = 0;
  uint32_t old_idle = 0;   // frames since `old` was last needed
  bool aligned = true;
  bool exact = true;       // every draw so far is identical to last frame's
  std::vector<Dash> dashes;
  std::vector<uint32_t> build_list; // draws flagged BUILD this frame

  // Resolved form (PathStore::resolve): one block of tile instances per draw.
  std::vector<path::Instance> instances;
  std::vector<uint32_t> starts;     // draw i owns instances [starts[i], starts[i + 1])
  bool resolved = false;            // instances / starts describe draws[0, resolved_count)
  size_t resolved_count = 0;
  uint32_t resolved_epoch = 0;

  /// Starts recording a frame.
  void begin() {
    count = 0;
    old.clear();
    old_cursor = 0;
    aligned = true;
    exact = true;
    build_list.clear();
  }
};

/// Runs a loop body on the calling thread and a few helpers.
class PathWorkers {
public:
  PathWorkers();
  ~PathWorkers();

  /// Number of threads that take part, the caller included.
  auto count() const -> size_t { return threads.size() + 1; }

  /// Calls fn(index, worker) for every index in [0, n); `worker` < count() identifies the
  /// thread. Returns when all are done.
  void run(size_t n, const std::function<void(size_t, size_t)>& fn);

private:
  void loop(size_t worker);
  void work(size_t worker);

  std::vector<std::thread> threads;
  std::mutex mutex;
  std::condition_variable wake;
  std::condition_variable done;
  std::atomic<const std::function<void(size_t, size_t)>*> job {nullptr};
  std::atomic<size_t> next {0};
  std::atomic<size_t> total {0};
  size_t active = 0;
  uint64_t round = 0;
  bool stop = false;
};

/// Turns path draws into tile instances and keeps their line pieces on the GPU.
///
/// Frame coherence. A draw that repeats last frame's (same path, matrix, stroke, color, clip)
/// costs one comparison; when a whole frame repeats, its instances are reused as they are.
/// A draw whose translation changed by whole pixels keeps its mesh. A draw whose matrix
/// changed is tiled again, on all cores, into the same PathMesh object, so an animated scene
/// allocates nothing in the steady state.
///
/// Memory. What is kept per draw is its list entry and its tile quads. The line pieces exist
/// once, on the GPU, 4 bytes per point (pathr::packPieces), in the "page": an RGBA16UI texture
/// used as a 1D array, 2048 texels (of two points) per row. There is no CPU copy of the page and no second
/// texture:
///   - new points go to rows nothing draws from any more, through a staging buffer that only
///     lives for the frames the GPU needs it;
///   - which rows those are is found by marking the rows of every draw of the frame
///     ("sweep") when the free ones run out - the frame's list of draws is the root set, so
///     nothing has to be released explicitly, and nothing is moved;
///   - a page that is too small (or far too large) is replaced by one that fits, and what is
///     visible is tiled again into it. That is the one cost of not having a copy, and it is
///     the cost of a frame in which everything moves.
class PathStore {
public:
  struct Stats {
    uint64_t exact = 0;          // draws identical to last frame's
    uint64_t moved = 0;          // same mesh, new position / color / clip
    uint64_t builds = 0;         // meshes tiled
    uint64_t sweeps = 0;         // times the free rows of the page were worked out again
    uint64_t pages = 0;          // page textures created
    double build_ms = 0.0;       // tiling (wall time, all threads together)
    double upload_ms = 0.0;      // staging + recording point uploads
  };

  PathStore();

  /// Records one draw. `clip` is the device region that is visible. Returns false if the draw
  /// is certainly outside of it; `out_dev` are conservative device bounds otherwise. Either
  /// way the draw gets an entry: `out_index`.
  auto record(PathFrame& frame, const Path& path, const Matrix2D& matrix, const Stroke* stroke, const float color[4],
              const int32_t clip[4], uint32_t& out_index, float out_dev[4]) -> bool;

  /// Tiles what record() flagged, makes every visible draw's points resident and fills
  /// frame.instances / frame.starts. Returns the texture the instances refer to.
  auto resolve(ContextPrivate* context, PathFrame& frame, uint64_t frame_index) -> Arc<Texture>;

  /// Records the upload of the points resolve() wrote. Must run outside of a render pass,
  /// before the draws that use them.
  void flush(ContextPrivate* context, CommandBuffer* cmd, uint64_t frame_index);

  /// Once per frame (ContextPrivate::resetTransientsBuffers): lets go of what has not been
  /// needed for a while - staging buffers, tiling scratch, and everything else when nothing
  /// draws paths any more. `frame` is the context's path frame (idle between canvases).
  void maintain(ContextPrivate* context, PathFrame& frame, uint64_t frame_index);

  /// What maintain() lets go of with time, now (Context::trimMemory): staging buffers and
  /// tiling scratch, and - unless a canvas has the frame (`frame_lent`) and so draws from the
  /// page - the page and the list of draws. Nothing is kept for the GPU: only between frames,
  /// when it is done with them.
  void purge(PathFrame& frame, bool frame_lent);

  void clear();

  /// Bytes held between frames, by owner (diagnostics, benchmarks).
  struct Memory {
    size_t meshes = 0;    // tiled paths kept on the CPU
    size_t draws = 0;     // the frame's list of draws
    size_t instances = 0; // resolved tile instances
    size_t scratch = 0;   // tiling scratch buffers of all workers
    size_t gpu_pages = 0; // point texture
    size_t gpu_staging = 0;
    size_t points = 0;    // bytes of the page the visible draws of the frame use
    auto cpu() const -> size_t { return meshes + draws + instances + scratch; }
    auto gpu() const -> size_t { return gpu_pages + gpu_staging; }
  };
  auto getMemory(const PathFrame& frame) const -> Memory;

  auto getStats() const -> const Stats& { return stats; }

private:
  /// Rows [row0, row1) of the page.
  struct Run {
    uint32_t row0 = 0;
    uint32_t row1 = 0;
  };

  struct Page {
    Arc<Texture> texture;
    uint32_t epoch = 0;         // changes whenever ranges may have been given away
    uint32_t rows = 0;
    std::vector<Run> free_runs; // ascending
    uint64_t live_texels = 0;   // texels of the draws that were visible in the last resolve()
    uint64_t created_frame = 0;
    uint64_t last_used_frame = 0;
  };

  /// Rows written by resolve() that flush() still has to send to the page texture.
  struct Span {
    uint32_t row0 = 0;
    uint32_t rows = 0;
    uint32_t stage_row = 0; // where they are in the staging buffer
  };
  struct Upload {
    Arc<Buffer> buffer;         // staging buffer the rows were (or will be) written to
    std::vector<uint8_t> local; // the rows, when the staging buffer cannot be written directly
    std::vector<Span> spans;
    uint32_t rows = 0;
    size_t bytes = 0;
    uint64_t local_frame = 0;   // last frame `local` was needed
    bool mapped = false;
    bool pending = false;
  };

  struct Staging {
    Arc<Buffer> buffer;
    size_t size = 0;
    uint64_t last_used_frame = 0;
  };

  struct Scratch {
    pathr::Builder builder;
    pathr::Mesh mesh;
    std::vector<uint32_t> points; // packed points of the meshes this worker tiled this frame
    size_t used = 0;              // texels (pairs of points) of it in use
    size_t peak = 0;              // most that was in use in a frame, lately
    uint64_t live = 0;            // texels of the visible draws this worker went through
  };

  auto getWorkers() -> PathWorkers&;
  void build(PathFrame& frame, PathDraw& draw, Scratch& scratch, size_t worker);
  void buildAll(PathFrame& frame, std::span<const uint32_t> list);
  auto resident(const PathMesh* mesh) const -> bool {
    return mesh->owner == id && mesh->page_epoch == page.epoch && page.epoch != 0;
  }
  /// Tiles again every visible draw whose points are neither in the page nor in the scratch.
  void ensurePoints(PathFrame& frame);
  /// Gives every visible draw that is not in the page a range of it. All or nothing, unless
  /// `partial`: then the draws that do not fit stay out (and draw nothing).
  auto place(PathFrame& frame, bool partial) -> bool;
  void unplace(PathFrame& frame);
  void sweep(PathFrame& frame, bool keep_culled);
  auto startPage(ContextPrivate* context, uint64_t texels, uint64_t frame_index) -> bool;
  auto acquireStaging(ContextPrivate* context, size_t bytes, uint64_t frame_index) -> Staging*;

  uint32_t id = 0;            // unique among all stores of the process
  uint32_t serial = 0;        // counts resolve() calls that went past the "nothing changed" exit
  uint32_t next_epoch = 1;
  uint32_t shrink_votes = 0;
  uint64_t last_build_frame = 0;

  std::unique_ptr<PathWorkers> workers;
  std::vector<Scratch> scratch_builders;
  std::vector<uint32_t> extra_builds;
  std::vector<uint32_t> placed;  // draws place() stamped
  std::vector<Run> visited;      // per free run place() went into: [row0, first row it left free)
  std::vector<Run> runs_after;   // the free runs if the placement is kept
  std::vector<uint8_t> row_used;

  Page page;
  Upload upload;
  std::vector<Staging> staging;
  Stats stats;
};

} // namespace regfx
