#pragma once

#include <regfx/path.hpp>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <vector>

namespace regfx {

/// Header of what a path remembers about how it was last drawn (a PathMesh, see
/// src/path_store.hpp). One malloc'ed block of trivially destructible data, reference
/// counted: the path, and every draw that uses it, hold a reference.
struct PathCache {
  std::atomic<uint32_t> refs {1};

  static void retain(PathCache* c) {
    if (c) {
      c->refs.fetch_add(1, std::memory_order_relaxed);
    }
  }
  static void release(PathCache* c) {
    if (c && c->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      std::free(c);
    }
  }
};

class PathData {
  struct MeshLock {
    std::atomic_flag& flag;
    explicit MeshLock(std::atomic_flag& f) : flag(f) {
      while (flag.test_and_set(std::memory_order_acquire)) {
      }
    }
    ~MeshLock() { flag.clear(std::memory_order_release); }
  };

public:
  std::vector<PathVerb> verbs;
  std::vector<Point> points;
  std::vector<float> weights;
  Point contour_start {};
  bool needs_move = true;

  mutable std::atomic<uint64_t> generation_id {0}; // 0: not assigned yet
  /// Worked out by whoever asks first. Paths are drawn from several threads (see below):
  /// 0 = not known, 1 = one thread is writing `bounds`, 2 = `bounds` can be read.
  mutable Rect bounds {};
  mutable std::atomic<uint8_t> bounds_state {0};

  /// Whether the fill of this path is a single consistently oriented layer (winding number
  /// 0 or +1 everywhere, or 0 or -1 everywhere): 0 = not determined yet, 1 = yes, 2 = no.
  /// It is a property of the geometry that no affine transform changes, so the rasterizer
  /// works it out once and skips its overlap resolution for every later tiling of a path
  /// that does not need it (see pathr::Builder::resolveFill).
  mutable std::atomic<uint8_t> fill_layers {0};

  /// The tiled form this path was last drawn with (a PathMesh, see src/path_store.hpp): a
  /// path that is drawn the same way every frame finds it here without a hash lookup.
  /// Contexts on different threads may draw the same path, so the slot is read and written
  /// through getMesh / setMesh only (a spin lock: it is held for a pointer copy).
  /// Returns a reference the caller owns (or null).
  auto getMesh() const -> PathCache* {
    MeshLock lock(mesh_lock);
    PathCache::retain(mesh_slot);
    return mesh_slot;
  }
  /// Takes a reference of its own to `mesh` (may be null).
  void setMesh(PathCache* mesh) const {
    PathCache::retain(mesh);
    PathCache* old;
    {
      MeshLock lock(mesh_lock);
      old = mesh_slot;
      mesh_slot = mesh;
    }
    PathCache::release(old);
  }
  /// Empties the slot if it holds `mesh`; true if it did.
  auto clearMesh(const PathCache* mesh) const -> bool {
    PathCache* old;
    {
      MeshLock lock(mesh_lock);
      if (mesh_slot != mesh) return false;
      old = mesh_slot;
      mesh_slot = nullptr;
    }
    PathCache::release(old);
    return old != nullptr;
  }

  PathData() = default;
  PathData(const PathData&) = delete;
  auto operator=(const PathData&) -> PathData& = delete;
  ~PathData() { PathCache::release(mesh_slot); }

  mutable std::atomic_flag mesh_lock = ATOMIC_FLAG_INIT;
  mutable PathCache* mesh_slot = nullptr;

  auto generation() const -> uint64_t;
};

} // namespace regfx
