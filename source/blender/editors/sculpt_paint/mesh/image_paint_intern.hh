/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edsculpt
 */

#pragma once

#include "BLI_kdtree_new.hh"

#include "BKE_image_wrappers.hh"
#include "BKE_paint.hh"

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
  Map<bke::image::TileNumber, Array<bool>> scratch_data_modified = {};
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

IndexMask build_pixel_position_map(Object &object,
                                   const ImageData &data,
                                   IndexMaskMemory &memory,
                                   Vector<float3, 0> &r_pixel_positions,
                                   Vector<int, 0> &r_offsets);

constexpr float blur_radius_factor = 1.05f;

IndexMask build_pixel_position_map(const Depsgraph &depsgraph,
                                   Object &object,
                                   const ImageData &data,
                                   IndexMaskMemory &memory,
                                   const IndexMask &node_mask,
                                   Vector<float3, 0> &r_pixel_positions,
                                   Vector<int, 0> &r_offsets,
                                   Map<bke::image::TileNumber, int> &r_tile_to_index_map);

void do_3d_image_paint_brush(const Depsgraph &depsgraph,
                             const Paint &paint,
                             const Brush &brush,
                             Object &ob,
                             ImageData &image_data,
                             const IndexMask &node_mask);

#define BUILD_KDTREE_PER_DAUB 0

void do_3d_image_smear_brush(const Depsgraph &depsgraph,
                             const Paint &paint,
                             const Brush &brush,
                             Object &ob,
                             ImageData &image_data,
                             const IndexMask &node_mask,
                             const IndexMask &kd_tree_node_mask);
/** \} */
}  // namespace blender::ed::sculpt_paint::image
