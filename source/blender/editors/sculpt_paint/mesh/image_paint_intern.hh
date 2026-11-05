/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edsculpt
 */

#pragma once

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
using MaskBufferType = std::variant<std::monostate, Span<float4>, Span<uchar4>>;

constexpr int SCRATCH_TILE_BITS = 6;
constexpr int SCRATCH_TILE_SIZE = (1 << SCRATCH_TILE_BITS);
constexpr int SCRATCH_TILE_AREA = SCRATCH_TILE_SIZE * SCRATCH_TILE_SIZE;

struct ImageData : NonCopyable {
  Image *image = nullptr;
  CanvasImageUser image_user;

  Map<bke::image::TileNumber, ImBuf *> image_buffers = {};
  Map<bke::image::TileNumber, BufferType> data_buffers = {};
  Map<bke::image::TileNumber, MaskBufferType> mask_buffers = {};
  Map<bke::image::TileNumber, TileColorspaceProcessor> processors = {};

  /** Per undo tile, to quickly check if it was already pushed. */
  Map<bke::image::TileNumber, Array<uint32_t>> undo_tile_pushed = {};

  /** Per seam tile modified state, to only do seam bleeding where needed. */
  Map<bke::image::TileNumber, Array<bool>> seam_tile_modified = {};

  /** Intermediate storage helper to allow creating scratch tiles in parallel. */
  Mutex scratch_mutex;
  Map<bke::image::TileNumber, Array<uint32_t>> scratch_data_allocated = {};

  /**
   * Intermediate tracking for tiles that have been modified to perform final blending without
   * needing to refer to the BVH nodes being processed.
   */
  Map<bke::image::TileNumber, Array<bool>> scratch_data_modified = {};

  /**
   * Intermediate storage of color / factor data when it cannot be blended with the image as the
   * pixel is processed.
   *
   * Stored as 64x64 contiguous tiles.
   */
  Map<bke::image::TileNumber, Vector<Vector<float4>, 0>> scratch_color_data = {};
  Map<bke::image::TileNumber, Vector<Vector<float>, 0>> scratch_factor_data = {};

  /**
   * Position of every pixel with a non-zero factor in #scratch_factor_data.
   *
   * Needed because border extension pixels cannot easily map to their original location.
   */
  Map<bke::image::TileNumber, Vector<Vector<float3>, 0>> scratch_position_data = {};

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

void do_3d_image_paint_brush(const Depsgraph &depsgraph,
                             const ImagePaintSettings &paint_settings,
                             const Brush &brush,
                             Object &ob,
                             ImageData &image_data,
                             ImageData *mask_data,
                             const IndexMask &node_mask);

void do_3d_image_smear_brush(const Depsgraph &depsgraph,
                             const ImagePaintSettings &paint,
                             const Brush &brush,
                             Object &ob,
                             ImageData &image_data,
                             ImageData *mask_data,
                             const IndexMask &node_mask);
/** \} */
}  // namespace blender::ed::sculpt_paint::image
