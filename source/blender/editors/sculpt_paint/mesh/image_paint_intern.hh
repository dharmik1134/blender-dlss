/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edsculpt
 */

#pragma once

#include "BKE_image_wrappers.hh"
#include "BKE_paint.hh"
#include "BLI_kdtree_types.hh"

#include "IMB_colormanagement.hh"

namespace blender::ed::sculpt_paint::image {
/* -------------------------------------------------------------------- */
/** \name 3D Texture Paint (Experimental)
 * \{ */

struct TileColorspaceProcessor : NonCopyable {
  ColormanageProcessor buffer_to_linear_processor = {};
  ColormanageProcessor linear_to_buffer_processor = {};
  bool is_noop = true;
  bool is_srgb_byte = false;
};

using BufferType = std::variant<std::monostate, MutableSpan<float4>, MutableSpan<uchar4>>;

constexpr int scratch_tile_bits = 6;
constexpr int scratch_tile_size = (1 << scratch_tile_bits);
constexpr int scratch_tile_area = scratch_tile_size * scratch_tile_size;

struct ImageData : NonCopyable {
  Image *image = nullptr;
  CanvasImageUser image_user;

  Map<bke::image::TileNumber, ImBuf *> image_buffers = {};
  Map<bke::image::TileNumber, BufferType> data_buffers = {};

  Map<bke::image::TileNumber, TileColorspaceProcessor> processors = {};

  /** Per undo tile, to quickly check if it was already pushed. */
  Map<bke::image::TileNumber, Array<uint32_t>> undo_tile_pushed = {};

  /** Per seam tile modified state, to only do seam bleeding where needed. */
  Map<bke::image::TileNumber, Array<uint8_t>> seam_tile_modified = {};

  Mutex scratch_mutex;
  Map<bke::image::TileNumber, Array<uint32_t>> scratch_data_allocated = {};
  Map<bke::image::TileNumber, Vector<Vector<float4>, 0>> scratch_color_data = {};
  Map<bke::image::TileNumber, Vector<Vector<float>, 0>> scratch_factor_data = {};

  ~ImageData();

  static std::unique_ptr<ImageData> init_active_image(Object &ob, ImagePaintSettings &settings);
  static std::unique_ptr<ImageData> init_mask_image(ImagePaintSettings &settings);
  const ImageUser &image_user_get() const
  {
    if (std::holds_alternative<ImageUser *>(image_user)) {
      return *std::get<ImageUser *>(image_user);
    }

    return std::get<ImageUser>(image_user);
  }
};

IndexMask build_pixel_position_map(Object &ob,
                                   const ImageData &data,
                                   IndexMaskMemory &memory,
                                   Vector<float3, 0> &r_pixel_positions,
                                   Vector<int, 0> &r_offsets);

class Paint3DHashGrid {
  using Key = int3;
  struct Value {
    Vector<int, 0> pixel_indices = {};

    /* Cached color of the above indices */
    float4 average_color = float4(0);
    bool dirty = true;
  };

  Bounds<float3> bounds_;

  /* The dimension of a hash cell. */
  float dim_;

  /* The actual stored data. */
  Map<Key, Value> cells_;

  /* Lock for inserting a new element into the map */
  Mutex lock_;

 public:
  Paint3DHashGrid(Bounds<float3> bounds, float dim) : bounds_(bounds), dim_(dim) {}

  void insert(float3 position, int pixel_index);

  /* Recalculates all average colors for each dirty cell. */
  void update();

  /* Trilinear interpolation of the color in the surrounding cells */
  float4 interpolate_color_at(float3 position);

 private:
  int3 to_cell_index(float3 position);
};

void do_3d_image_paint_brush(const Depsgraph &depsgraph,
                             const Paint &paint,
                             const Brush &brush,
                             Object &ob,
                             ImageData &image_data,
                             const IndexMask &node_mask);
void do_3d_image_blur_brush(const Depsgraph &depsgraph,
                            const Paint &paint,
                            const Brush &brush,
                            Object &ob,
                            ImageData &image_data,
                            const KDTreeNew<float3> &tree,
                            const IndexMask &node_mask);
/** \} */
}  // namespace blender::ed::sculpt_paint::image
