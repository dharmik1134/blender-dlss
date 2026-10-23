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

class Paint3DHashGrid : NonCopyable, NonMovable {
  using Key = int3;
  struct Value {
    Vector<int, 0> pixel_indices = {};

    /* To lock vector while inserting */
    Mutex mutex = {};

    /* Cached color of the above indices */
    float4 average_color = float4(0);

    /* Precomputed corner values of the surrounding cells */
    Array<float4, 8> corner_values = {};

    struct {
      /* Whether the cell average itself needs to be recalculated. */
      bool cell_dirty : 1 = true;
    } flags;
  };

  Bounds<float3> bounds_;

  /* The dimension of a hash cell. */
  float dim_;

  /* The total number of hash cells */
  int3 num_cells_;

  /* The actual stored data. */
  Array<Value *, 0> cells_ = {};

  /* TODO: Actually use this, need to have a smaller atomic lock that can be checked similar to the
   * other pattern used for undo tiles. */
  /* Quick atomic for cell lookup check */
  Array<uint32_t, 0> cell_pushed_ = {};
  /* Lock for inserting a new element into the array */
  Mutex mutex_;

 public:
  Paint3DHashGrid(Bounds<float3> bounds, float dim) : bounds_(bounds), dim_(dim)
  {
    /* TODO: Change this to not eagerly allocate everything */
    const float3 offset_max = bounds_.max - bounds_.min;
    num_cells_ = int3(offset_max / dim);
    cells_.reinitialize(num_cells_.x * num_cells_.y * num_cells_.z);
    for (int k = 0; k < num_cells_.z; k++) {
      for (int j = 0; j < num_cells_.y; j++) {
        for (int i = 0; i < num_cells_.x; i++) {
          /* TODO: It would be nice if we didn't have to dynamically allocate this to get around
           * the deleted copy constructor */
          cells_[k * num_cells_.y * num_cells_.x + j * num_cells_.x + i] = MEM_new<Value>(__func__);
        }
      }
    }
  }

  ~Paint3DHashGrid()
  {
    for (Value *cell_value : cells_) {
      MEM_delete(cell_value);
    }
  }

  void insert(float3 position, int pixel_index)
  {
    const int3 cell_index = to_cell(position);
    const int index = to_index(cell_index);
    Value *cell = cells_[index];
    if (cell == nullptr) {
      BLI_assert(0);
      return;
    }

    {
      std::scoped_lock lock(cell->mutex);
      cell->pixel_indices.append(pixel_index);
      cell->flags.cell_dirty = true;
    }
  }

  /* Recalculates all average colors for each dirty cell. */
  void update()
  {
    /* Iterate over all cells, if it needs an update, do an update */
    IndexMaskMemory memory;
    const IndexMask dirty_cells = IndexMask::from_predicate(cells_.index_range(), memory, [&](const int i) {
      return cells_[i]->flags.cell_dirty;
    });

    Array<bool> dirty_corner_cell(cells_.size(), false);
    dirty_cells.foreach_index([&](const int i) {
      Value *cell = cells_[i];

      /* Iterate and tag neighbors */
      /* dirty_corner_cell[n] = true; */
    });
    /* If a cell was updated, mark all adjacent cells as needing their corners updated */
    const IndexMask corners_to_recalculate = IndexMask::from_bools(dirty_corner_cell, memory);
    corners_to_recalculate.foreach_index([&](const int i) {
      /* Recalculate each corner */
    });
  }

  /* Trilinear interpolation of the color in the surrounding cells */
  float4 interpolate_color_at(float3 position) const
  {
    const int3 cell_index = to_cell(position);
    const int index = to_index(cell_index);
    const Value *cell_value = cells_[index];
    if (cell_value == nullptr) {
      BLI_assert(0);
      return float4(0.0f);
    }

    /* Turn position into 0.0 ~ 1.0 linear factors */

    /* Do trilinear interpolation of the corner values */

    return float4(0.0f);
  }

 private:
  int3 to_cell(float3 position) const
  {
    const float3 offset = position - bounds_.min;
    return int3(offset.x / dim_, offset.y / dim_, offset.z / dim_);
  }

  int3 to_cell(int cell_index)
  {
    return int3(cell_index % num_cells_.x, cell_index / num_cells_.x % num_cells_.y,
                cell_index / num_cells_.x / num_cells_.y);
  }

  int to_index(int3 cell) const
  {
    return cell.x + cell.y * num_cells_.x + cell.z * num_cells_.x * num_cells_.y;
  }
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
                            const KDTree<float3> &tree,
                            const IndexMask &node_mask);
/** \} */
}  // namespace blender::ed::sculpt_paint::image
