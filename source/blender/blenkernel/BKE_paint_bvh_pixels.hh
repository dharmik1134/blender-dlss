/* SPDX-FileCopyrightText: 2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include "BLI_array.hh"
#include "BLI_bounds.hh"
#include "BLI_concurrent_map.hh"
#include "BLI_function_ref.hh"
#include "BLI_kdtree_new.hh"
#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_rect.hh"
#include "BLI_vector.hh"

#include "DNA_image_types.h"

#include "BKE_image.hh"
#include "BKE_image_wrappers.hh"
#include "BKE_paint_bvh.hh"

#include "IMB_imbuf_types.hh"
#include "IMB_partial_update.hh"

#include "PRF_profile.hh"

namespace blender::bke::pbvh::pixels {

/**
 * Encode sequential pixels to reduce memory footprint.
 */
struct PackedPixelRow {
  /** Number of sequential pixels encoded in this package. */
  ushort num_pixels;
  /** Reference to the pbvh triangle index. */
  ushort uv_primitive_index;
};

/**
 * Node pixel data containing the pixels for a single UDIM tile.
 */
struct UDIMTilePixels {
  /** UDIM Tile number. */
  image::TileNumber tile_number;

  struct {
    bool dirty : 1;
  } flags;

  /* Dirty region of the tile in image space. */
  rcti dirty_region;

  Vector<PackedPixelRow> pixel_rows;

  /** Offsets into #pixel_rows grouping it into contiguous runs for batch processing. */
  Vector<int> pixel_row_run_starts;

  /** Image coordinate of the first pixel of each run. */
  Vector<ushort2> pixel_row_run_start_coords;

  UDIMTilePixels()
  {
    flags.dirty = false;
    BLI_rcti_init_minmax(&dirty_region);
  }

  void mark_dirty(const Bounds<int2> &bounds)
  {
    BLI_rcti_do_minmax_v(&dirty_region, bounds.min);
    BLI_rcti_do_minmax_v(&dirty_region, bounds.max);
    flags.dirty = true;
  }

  void clear_dirty()
  {
    BLI_rcti_init_minmax(&dirty_region);
    flags.dirty = false;
  }
};

/** A pixel in an image tile, which brushes that sample nearby pixels read from. */
struct PixelSource {
  image::TileNumber tile_number;
  int img_index;
};

/**
 * Map back from an given pixel within the node to the tile and pixel index.
 */
struct PixelSourceData : NonCopyable, NonMovable {
  Array<PixelSource, 0> sources;

  PixelSourceData(Array<PixelSource, 0> sources_in) : sources(std::move(sources_in)) {}
};

/**
 * A node's pixels covered by the original UV map, without the ones only covered by border
 * extension.
 *
 * Contains a tree to find the ones closest to a position.
 */
struct SearchData : NonCopyable, NonMovable {
  Array<float3, 0> positions;
  Bounds<float3> bounds;
  KDTree<float3> tree;

  SearchData(Array<float3, 0> positions_in)
      : positions(std::move(positions_in)),
        bounds(bounds::min_max(positions.as_span()).value_or(Bounds<float3>(float3(0.0f)))),
        tree(positions)
  {
  }
};

/**
 * Uniform spatial grid for querying averaged colors.
 *
 * Positions passed to insertion, tagging, and interpolation are expected to be within the grid
 * bounds.
 */
class PaintHashGrid : NonCopyable, NonMovable {
  using Key = int3;
  struct Value {
    Vector<PixelSource, 0> pixel_sources = {};

    /** To lock vector while inserting */
    Mutex mutex = {};

    struct {
      /** Whether the cell average itself needs to be recalculated. */
      bool dirty : 1 = true;
    } flags;

    /** Cached color of the above indices */
    float4 average_color = float4(-1.0f);
  };
  using CellMap = ConcurrentMap<Key, Value *>;

  Bounds<float3> bounds_;

  /** The dimension of a hash cell. */
  float dim_;

  /** The total number of hash cells */
  int3 num_cells_;

  /**
   * The actual stored data.
   */
  CellMap cells_ = {};

 public:
  PaintHashGrid(Bounds<float3> bounds, float dim) : bounds_(bounds), dim_(dim)
  {
    const float3 bounds_span = bounds_.max - bounds_.min;
    num_cells_ = math::max(int3(math::ceil(bounds_span / dim)), int3(1));
  }

  ~PaintHashGrid()
  {
    for (std::pair<Key, Value *> element : cells_) {
      MEM_delete(element.second);
    }
    cells_ = {};
  }

  float cell_size() const
  {
    return dim_;
  }

  void insert(float3 position, PixelSource pixel_source)
  {
    const Key cell_key = to_cell_id(position);
    Value *cell = get_or_create(cell_key);

    if (cell == nullptr) {
      BLI_assert(0);
      return;
    }

    {
      std::scoped_lock cell_lock(cell->mutex);
      cell->pixel_sources.append(pixel_source);
      cell->flags.dirty = true;
    }
  }

  void insert(int3 cell_id, Span<PixelSource> pixel_source)
  {
    const Key cell_key = cell_id;
    Value *cell = get_or_create(cell_key);

    if (cell == nullptr) {
      BLI_assert(0);
      return;
    }

    {
      std::scoped_lock cell_lock(cell->mutex);
      cell->pixel_sources.extend(pixel_source);
      cell->flags.dirty = true;
    }
  }

  void tag(const float3 position)
  {
    const Key cell_key = to_cell_id(position);
    Value *cell = nullptr;
    {
      CellMap::ConstAccessor const_accessor;
      if (cells_.lookup(const_accessor, cell_key)) {
        cell = const_accessor->second;
      }
    }
    if (cell == nullptr) {
      /* This is possible for border extension pixels */
      return;
    }
    cell->flags.dirty = true;
  }

  int3 to_cell_id(const float3 position) const
  {
    const float3 offset = position - bounds_.min;
    return int3(offset.x / dim_, offset.y / dim_, offset.z / dim_);
  }

  int3 get_cell_0(const float3 position) const
  {
    return math::max(to_cell_id(position - float3(dim_ / 2.0f)), int3(0));
  }

  std::pair<int3, int3> get_trilinear_neighbor_min_max(const float3 position) const
  {
    const int3 cell_min = math::max(to_cell_id(position - float3(dim_ / 2.0f)), int3(0));
    const int3 cell_max = math::min(cell_min + int3(1), num_cells_ - int3(1));
    return std::make_pair(cell_min, cell_max);
  }

  Array<float4, 8> get_trilinear_neighbor_colors(std::pair<int3, int3> min_max) const
  {
    const int3 cell_min = min_max.first;
    const int3 cell_max = min_max.second;

    const int3 c_000 = cell_min;
    const int3 c_001(cell_max.x, cell_min.y, cell_min.z);

    const int3 c_010(cell_min.x, cell_max.y, cell_min.z);
    const int3 c_011(cell_max.x, cell_max.y, cell_min.z);

    const int3 c_100(cell_min.x, cell_min.y, cell_max.z);
    const int3 c_101(cell_max.x, cell_min.y, cell_max.z);

    const int3 c_110(cell_min.x, cell_max.y, cell_max.z);
    const int3 c_111 = cell_max;

    Array<float4, 8> neighbor_colors(8);
    auto cell_average_or_default = [&](const Key &key) {
      CellMap::ConstAccessor neighbor_accessor;
      if (cells_.lookup(neighbor_accessor, key)) {
        return neighbor_accessor->second->average_color;
      }
      return float4(-1.0f);
    };

    neighbor_colors[0] = cell_average_or_default(c_000);
    neighbor_colors[1] = cell_average_or_default(c_001);
    neighbor_colors[2] = cell_average_or_default(c_010);
    neighbor_colors[3] = cell_average_or_default(c_011);
    neighbor_colors[4] = cell_average_or_default(c_100);
    neighbor_colors[5] = cell_average_or_default(c_101);
    neighbor_colors[6] = cell_average_or_default(c_110);
    neighbor_colors[7] = cell_average_or_default(c_111);

    return neighbor_colors;
  }

  std::pair<int3, int3> get_tricubic_neighbor_cell_0_and_1(const float3 position) const
  {
    return get_trilinear_neighbor_min_max(position);
  }

  std::pair<int3, int3> get_tricubic_neighbor_min_max(const float3 position) const
  {
    const int3 source_cell = math::max(to_cell_id(position - float3(dim_ / 2.0f)), int3(0));

    const int3 cell_min = math::max(source_cell - int3(1), int3(0));
    const int3 cell_max = math::min(source_cell + int3(2), num_cells_ - int3(1));
    return std::make_pair(cell_min, cell_max);
  }

  Array<float4, 64> get_tricubic_neighbor_colors(const int3 cell_0) const
  {
    constexpr std::array<int, 4> OFFSETS = {-1, 0, 1, 2};

    Array<float4, 64> neighbor_colors(64);
    auto cell_average_or_default = [&](const Key &key) {
      CellMap::ConstAccessor neighbor_accessor;
      if (cells_.lookup(neighbor_accessor, key)) {
        return neighbor_accessor->second->average_color;
      }
      return float4(0.0f);
    };

    int cell_i = 0;
    for (const int k : OFFSETS) {
      for (const int j : OFFSETS) {
        for (const int i : OFFSETS) {
          neighbor_colors[cell_i] = cell_average_or_default(math::clamp(
              int3(cell_0.x + i, cell_0.y + j, cell_0.z + k), int3(0), int3(num_cells_ - 1)));
          cell_i++;
        }
      }
    }
    return neighbor_colors;
  }

  /** Recalculates all average colors for each dirty cell. */
  void update(FunctionRef<float4(PixelSource)> fn);

  /** Trilinear interpolation of the color in the surrounding cells */
  float4 trilinear_interpolate_color_at(const float3 position) const;
  float4 trilinear_interpolate_color_at(const float3 position,
                                        const std::pair<int3, int3> cell_0_and_1,
                                        const Array<float4, 8> &neighbor_colors) const;

  float4 tricubic_interpolate_color_at(const float3 position,
                                       const std::pair<int3, int3> cell_0_and_1,
                                       const Array<float4, 64> &neighbor_colors) const;

 private:
  Value *get_or_create(const Key cell_key)
  {
    Value *cell = nullptr;
    {
      CellMap::ConstAccessor const_accessor;
      if (cells_.lookup(const_accessor, cell_key)) {
        cell = const_accessor->second;
      }
      else {
        CellMap::MutableAccessor accessor;
        if (cells_.add(accessor, cell_key)) {
          accessor->second = MEM_new<Value>(__func__);
        }
        cell = accessor->second;
      }
    }
    return cell;
  }

  float3 calc_uvw(const float3 position, std::pair<int3, int3> cell_0_and_1) const;
};

/**
 * Contains triangle/pixel data used during texture painting.
 */
struct PixelNode {
  struct {
    /* Indicates whether the node data was painted to */
    bool dirty : 1;

    /* Indicates whether the node data should be rebuilt */
    bool rebuild : 1;
  } flags;

  Vector<UDIMTilePixels, 0> tiles;

  struct {
    /** Corresponding index into triangles */
    Array<int, 0> tri_indices;

    /**
     * Per primitive affine map from image pixel coordinate to object space position:
     * P = pixel_to_position * (pixel_x, pixel_y, 1)
     */
    Array<float3x3, 0> pixel_to_position;

    /**
     * Mask indicating whether a triangle is originally part of the mesh or created by border
     * extension.
     */
    BitVector<> original_tris;
  } uv_primitives;

  /** Built on first use by brushes that sample nearby pixels. */
  std::unique_ptr<PixelSourceData> source_data;
  std::unique_ptr<SearchData> search_data;

  PixelNode()
  {
    flags.dirty = false;
    flags.rebuild = true;
  }

  UDIMTilePixels *find_tile_data(const image::ImageTileWrapper &image_tile)
  {
    for (UDIMTilePixels &tile : tiles) {
      if (tile.tile_number == image_tile.get_tile_number()) {
        return &tile;
      }
    }
    return nullptr;
  }

  void mark_region(UDIMTilePixels &tile, ImBuf &image_buffer)
  {
    if (tile.flags.dirty) {
      if (image_buffer.color_mode == ImColorMode::BW) {
        image_buffer.color_mode = ImColorMode::RGBA;
        IMB_partial_update_mark_full(&image_buffer);
      }
      else {
        IMB_partial_update_mark_region(&image_buffer, tile.dirty_region);
      }
      IMB_mark_dirty(&image_buffer);
      tile.clear_dirty();
    }
  }

  void collect_dirty_tiles(Vector<image::TileNumber> &r_dirty_tiles)
  {
    for (UDIMTilePixels &tile : tiles) {
      if (tile.flags.dirty) {
        r_dirty_tiles.append_non_duplicates(tile.tile_number);
      }
    }
  }

  void clear_data()
  {
    tiles.clear();
    uv_primitives.tri_indices.reinitialize(0);
    uv_primitives.pixel_to_position.reinitialize(0);
    uv_primitives.original_tris.clear();
    search_data.reset();
  }
};

/* -------------------------------------------------------------------- */
/** \name Fix non-manifold edge bleeding.
 * \{ */

/**
 * Each UDIM tile is split into smaller (64x64) seam tiles for which we can
 * do seam bleeding. These are tagged as modified during painting, and only
 * the modified subset will be processed.
 */
constexpr int SEAM_TILE_BITS = 6;
constexpr int SEAM_TILE_SIZE = 1 << SEAM_TILE_BITS;

struct DeltaCopyPixelCommand {
  char2 delta_source_1;
  char2 delta_source_2;
  uint8_t mix_factor;

  DeltaCopyPixelCommand(char2 delta_source_1, char2 delta_source_2, uint8_t mix_factor)
      : delta_source_1(delta_source_1), delta_source_2(delta_source_2), mix_factor(mix_factor)
  {
  }
};

struct CopyPixelGroup {
  int2 start_destination;
  int2 start_source_1;
  int64_t start_delta_index;
  int num_deltas;
};

struct CopyPixelTile {
  image::TileNumber tile_number;
  Vector<CopyPixelGroup> groups;
  Vector<DeltaCopyPixelCommand> command_deltas;

  /**
   * The groups used by each seam tile, as an index range into #groups which is
   * sorted by seam tile.
   */
  Map<int, IndexRange> seam_tile_to_groups;

  CopyPixelTile(image::TileNumber tile_number) : tile_number(tile_number) {}

  static int seam_tile_index(const int2 source, const int seam_tiles_x)
  {
    return (source.x >> SEAM_TILE_BITS) + (source.y >> SEAM_TILE_BITS) * seam_tiles_x;
  }

  void build_seam_tile_map(const int2 resolution);

  void copy_pixels(ImBuf &tile_buffer, IndexRange group_range) const;

  void print_compression_rate() const;
};

struct CopyPixelTiles {
  Vector<CopyPixelTile> tiles;

  std::optional<std::reference_wrapper<CopyPixelTile>> find_tile(image::TileNumber tile_number)
  {
    for (CopyPixelTile &tile : tiles) {
      if (tile.tile_number == tile_number) {
        return tile;
      }
    }
    return std::nullopt;
  }

  void clear()
  {
    tiles.clear();
  }
};

/** \} */

/**
 * Storage for texture painting on bke::pbvh::Tree level.
 */
struct PixelData {
  struct {
    bool dirty : 1;
  } flags;

  /** Per ImageTile the pixels to copy to fix non-manifold bleeding. */
  CopyPixelTiles tiles_copy_pixels;

  Vector<PixelNode> nodes;
};

void mark_image_dirty(bke::pbvh::Node &node,
                      PixelNode &pixel_node,
                      Map<image::TileNumber, ImBuf *> &buffers);
PixelData &data_get(bke::pbvh::Tree &pbvh);
void collect_dirty_tiles(PixelNode &pixel_node, Vector<image::TileNumber> &r_dirty_tiles);

void copy_pixels(bke::pbvh::Tree &pbvh,
                 Map<image::TileNumber, ImBuf *> &buffers,
                 image::TileNumber tile_number,
                 Span<bool> seam_tiles_modified,
                 FunctionRef<void(int x_start, int x_end, int y)> push_undo_tiles);

}  // namespace blender::bke::pbvh::pixels
