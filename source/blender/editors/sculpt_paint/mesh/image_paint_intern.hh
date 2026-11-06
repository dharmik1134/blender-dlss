/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edsculpt
 */

#pragma once

#include "BLI_bounds.hh"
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
using MaskBufferType = std::variant<std::monostate, Span<float4>, Span<uchar4>>;

constexpr int scratch_tile_bits = 6;
constexpr int scratch_tile_size = (1 << scratch_tile_bits);
constexpr int scratch_tile_area = scratch_tile_size * scratch_tile_size;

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

struct IndexRemainder {
  int index;
  int remainder;
};

std::optional<IndexRemainder> index_remainder_in(Span<int> offsets, int i);
float4 scene_linear_pixel_get(
    const Map<bke::image::TileNumber, TileColorspaceProcessor> &tile_processors,
    const Map<bke::image::TileNumber, BufferType> &tile_buffers,
    Span<bke::image::TileNumber> tile_index_to_number,
    int tile_index,
    int img_index);

class Paint3DHashGrid : NonCopyable, NonMovable {
  using Key = int3;
  struct Value {
    Vector<int, 0> pixel_indices = {};

    /** To lock vector while inserting */
    Mutex mutex = {};

    struct {
      /** Whether the cell average itself needs to be recalculated. */
      bool cell_dirty : 1 = true;
    } flags;

    /* TODO: Maybe this and `corner_values` should be separated to a separate array to improve
     * cache locality? */
    /** Cached color of the above indices */
    float4 average_color = float4(0);

    /** Precomputed corner values of the surrounding cells */
    Array<float4, 8> corner_values = {};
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
          cells_[k * num_cells_.y * num_cells_.x + j * num_cells_.x + i] = MEM_new<Value>(
              __func__);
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

  void tag(const Bounds<float3> bounds)
  {
    const int3 start = to_cell(bounds.min);
    const int3 bounds_dim = int3((bounds.max - bounds.min) / dim_) + int3(1);
    BLI_assert(bounds_dim.x >= 1 && bounds_dim.y >= 1 && bounds_dim.z >= 1);
    for (int k = 0; k < bounds_dim.z; k++) {
      for (int j = 0; j < bounds_dim.y; j++) {
        for (int i = 0; i < bounds_dim.x; i++) {
          const int index = to_index(start + int3(i, j, k));
          cells_[index]->flags.cell_dirty = true;
        }
      }
    }
  }

  /* Recalculates all average colors for each dirty cell. */
  void update(Span<int> offsets,
              const Map<bke::image::TileNumber, TileColorspaceProcessor> &tile_processors,
              const Map<bke::image::TileNumber, BufferType> &tile_buffers,
              Span<bke::image::TileNumber> tile_index_to_number);

  /* Trilinear interpolation of the color in the surrounding cells */
  float4 interpolate_color_at(const float3 position) const;

 private:
  int3 to_cell(float3 position) const
  {
    const float3 offset = position - bounds_.min;
    return int3(offset.x / dim_, offset.y / dim_, offset.z / dim_);
  }

  int3 to_cell(int cell_index) const
  {
    return int3(cell_index % num_cells_.x,
                cell_index / num_cells_.x % num_cells_.y,
                cell_index / num_cells_.x / num_cells_.y);
  }

  int to_index(int3 cell) const
  {
    return cell.x + cell.y * num_cells_.x + cell.z * num_cells_.x * num_cells_.y;
  }

  template<typename Fn> void foreach_neighbor_cell_index(const int cell_index, Fn &&fn) const
  {
    const int3 cell = to_cell(cell_index);
    for (const int z_offset : {-1, 0, 1}) {
      if ((z_offset == -1 && cell.z == 0) || (z_offset == 1 && cell.z == num_cells_.z - 1)) {
        continue;
      }

      for (const int y_offset : {-1, 0, 1}) {
        if ((y_offset == -1 && cell.y == 0) || (y_offset == 1 && cell.y == num_cells_.y - 1)) {
          continue;
        }

        for (const int x_offset : {-1, 0, 1}) {
          /* Current cell, skip */
          if (x_offset == 0 && y_offset == 0 && z_offset == 0) {
            continue;
          }
          if ((x_offset == -1 && cell.x == 0) || (x_offset == 1 && cell.x == num_cells_.x - 1)) {
            continue;
          }

          const int3 neighbor_cell = cell + int3(x_offset, y_offset, z_offset);
          fn(to_index(neighbor_cell));
        }
      }
    }
  }

  template<typename Fn> void foreach_surrounding_cell(const int cell_index, Fn &&fn) const
  {
    const int3 starting_cell = to_cell(cell_index);
    int pos = 0;
    for (const int z_offset : {-1, 0, 1}) {
      for (const int y_offset : {-1, 0, 1}) {
        for (const int x_offset : {-1, 0, 1}) {
          bool valid_cell = true;
          if ((z_offset == -1 && starting_cell.z == 0) ||
              (z_offset == 1 && starting_cell.z == num_cells_.z - 1))
          {
            valid_cell = false;
          }
          else if ((y_offset == -1 && starting_cell.y == 0) ||
                   (y_offset == 1 && starting_cell.y == num_cells_.y - 1))
          {
            valid_cell = false;
          }
          else if ((x_offset == -1 && starting_cell.x == 0) ||
                   (x_offset == 1 && starting_cell.x == num_cells_.x - 1))
          {
            valid_cell = false;
          }

          int index = -1;
          if (valid_cell) {
            const int3 current_cell = starting_cell + int3(x_offset, y_offset, z_offset);
            index = to_index(current_cell);
          }

          fn(index, pos);
          pos++;
        }
      }
    }
  }

  Array<std::optional<float4>, 27> gather_surrounding_averages(int cell_index);
};

void do_3d_image_paint_brush(const Depsgraph &depsgraph,
                             const ImagePaintSettings &paint_settings,
                             const Brush &brush,
                             Object &ob,
                             ImageData &image_data,
                             ImageData *mask_data,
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
