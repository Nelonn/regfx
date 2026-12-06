#pragma once

#include <regfx/backend.hpp>
#include <regfx/canvas.hpp>
#include <regfx/core.hpp>
#include <vec.hpp>
#include <vector>

namespace regfx {

class ContextPrivate;

struct CacheKey {
  enum class Type {
    Corner,
    Custom
  } type;
  float radius = 0.0f;
  int width = 0;
  int height = 0;
  float x_start_local = 0.0f;
  float y_start_local = 0.0f;
  float w_local = 0.0f;
  float h_local = 0.0f;
  Rect rect;
  Rounding rounding;
  float scale_x = 0.0f;
  float scale_y = 0.0f;

  auto operator==(const CacheKey& other) const -> bool {
    if (type != other.type) return false;
    if (type == Type::Corner) {
      return radius == other.radius &&
             std::abs(scale_x - other.scale_x) < 0.001f &&
             std::abs(scale_y - other.scale_y) < 0.001f;
    }
    return width == other.width && height == other.height &&
           x_start_local == other.x_start_local && y_start_local == other.y_start_local &&
           w_local == other.w_local && h_local == other.h_local &&
           rect.min_x == other.rect.min_x && rect.min_y == other.rect.min_y &&
           rect.max_x == other.rect.max_x && rect.max_y == other.rect.max_y &&
           rounding.tl == other.rounding.tl && rounding.tr == other.rounding.tr &&
           rounding.bl == other.rounding.bl && rounding.br == other.rounding.br &&
           std::abs(scale_x - other.scale_x) < 0.001f &&
           std::abs(scale_y - other.scale_y) < 0.001f;
  }
};

struct CacheEntry {
  CacheKey key;
  Arc<Texture> texture;
  uint64_t last_used_frame = 0;
};

/// A rounded rect clip of any size as one small texture: its four corners pushed together,
/// the straight middle left out. The fragment stage puts the middle back (ClipMaskUV in
/// shaders/clip_mask.hlsl), so the texture depends on the corner radii and the scale only,
/// never on the size or the position of the clip - every panel with the same rounding
/// samples the same few hundred texels.
struct FoldMask {
  Arc<Texture> texture;
  /// Half-size of the rounded box the texture holds, in the units of the clip rect.
  vec2 box_half {};
  /// Half-size of the whole texture (box + antialiasing border), in the same units.
  vec2 tex_half {};
};

/// Coverage masks for rounded clips, kept across frames and keyed by shape + scale. The mask
/// textures come from (and go back to) the context's texture pool, so they share one recycling
/// policy and one memory budget with canvas layers and filter intermediates.
class ClipMaskCache {
private:
  struct FoldEntry {
    Rounding rounding;
    float scale_x = 0.0f;
    float scale_y = 0.0f;
    FoldMask mask;
    uint64_t last_used_frame = 0;
  };

  std::vector<CacheEntry> entries;
  std::vector<FoldEntry> fold_entries;
  size_t last_fold = 0; // the entry the last lookup ended at: clips come in runs of one rounding

  static auto acquireTexture(ContextPrivate* context, int w, int h, bool render_target) -> Arc<Texture>;

public:
  ClipMaskCache() = default;
  ~ClipMaskCache() = default;

  auto getOrCreateCornerMask(ContextPrivate* context, float radius, float scale_x, float scale_y, uint64_t frame_index) -> Arc<Texture>;
  /// The largest radius, in texels, a fold mask is made for.
  static constexpr float MAX_FOLD_RADIUS = 512.0f;

  /// The fold mask of a rect with the corner radii `rounding`, at `scale_x` x `scale_y` texels
  /// per unit. A hit costs a few compares; a mask is rasterized and uploaded once per rounding
  /// and scale. Null (no texture) if the radii are too large for a fold mask.
  auto getOrCreateFoldMask(ContextPrivate* context, const Rounding& rounding, float scale_x, float scale_y, uint64_t frame_index) -> const FoldMask*;
  auto getOrCreateCustomMask(ContextPrivate* context, const CacheKey& key, uint64_t frame_index, bool& out_created) -> Arc<Texture>;

  void purgeUnused(ContextPrivate* context, uint64_t frame_index);

  /// Forgets every mask whatever its age (Context::trimMemory), but for the fold masks a
  /// canvas still holds. The textures are let go, not returned to the pool.
  void purge();
};

} // namespace regfx
