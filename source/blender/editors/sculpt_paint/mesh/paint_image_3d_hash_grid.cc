/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edsculpt
 */

#include "BLI_index_mask.hh"

#include "image_paint_intern.hh"

namespace blender {
namespace ed::sculpt_paint::image {

/**
 * Left to Right, Back to Front, Bottom to Top
 */
enum class CornerType : int8_t {
  v_000 = 0,
  v_001 = 1,
  v_010 = 2,
  v_011 = 3,
  v_100 = 4,
  v_101 = 5,
  v_110 = 6,
  v_111 = 7,
};

static constexpr std::array<CornerType, 8> corner_types = {CornerType::v_000,
                                                           CornerType::v_001,
                                                           CornerType::v_010,
                                                           CornerType::v_011,
                                                           CornerType::v_100,
                                                           CornerType::v_101,
                                                           CornerType::v_110,
                                                           CornerType::v_111};

/**
 * Assuming a 3d grid cell and its 26 adjacent neighbors (3 x 3), map the given corner to the
 * indices of the flattened array. */
static Map<CornerType, Vector<int>> corner_to_adjacent_neighbors = {
    {CornerType::v_000, {0, 1, 3, 4, 9, 10, 12, 13}},
    {CornerType::v_001, {1, 2, 4, 5, 10, 11, 13, 14}},
    {CornerType::v_010, {3, 4, 6, 7, 12, 13, 15, 16}},
    {CornerType::v_011, {4, 5, 7, 8, 13, 14, 16, 17}},
    {CornerType::v_100, {9, 10, 12, 13, 18, 19, 21, 22}},
    {CornerType::v_101, {10, 11, 13, 14, 19, 20, 22, 23}},
    {CornerType::v_110, {12, 13, 15, 16, 21, 22, 24, 25}},
    {CornerType::v_111, {13, 14, 16, 17, 22, 23, 25, 26}},
};

Array<std::optional<float4>, 27> Paint3DHashGrid::gather_surrounding_averages(const int cell_index)
{
  Array<std::optional<float4>, 27> surrounding_averages(27, std::nullopt);

  int num_valid = 0;
  foreach_surrounding_cell(cell_index, [&](const int neighbor_i, const int pos) {
    if (neighbor_i != -1) {
      surrounding_averages[pos] = cells_[neighbor_i]->average_color;
      num_valid++;
    }
  });
  BLI_assert(num_valid >= 8);
  BLI_assert(surrounding_averages[13].has_value());

  return surrounding_averages;
}

void Paint3DHashGrid::update(
    Span<int> offsets,
    const Map<bke::image::TileNumber, TileColorspaceProcessor> &tile_processors,
    const Map<bke::image::TileNumber, BufferType> &tile_buffers,
    const Span<bke::image::TileNumber> tile_index_to_number)
{
  /* Iterate over all cells, if it needs an update, do an update */
  IndexMaskMemory memory;
  const IndexMask dirty_cells = IndexMask::from_predicate(
      cells_.index_range(), memory, [&](const int i) { return cells_[i]->flags.cell_dirty; });

  Array<bool> dirty_corner_cell(cells_.size(), false);
  dirty_cells.foreach_index([&](const int i) {
    Value *cell = cells_[i];

    float4 accum(0.0f);
    int num = 0;
    for (const int pixel_i : cell->pixel_indices) {
      /* Get scene linear color. */
      std::optional<IndexRemainder> index_remainder = index_remainder_in(offsets, pixel_i);
      if (!index_remainder.has_value()) [[unlikely]] {
        BLI_assert(0);
      }
      else {
        auto [span_i, source_pixel_i] = index_remainder.value();
        accum += scene_linear_pixel_get(
            tile_processors, tile_buffers, tile_index_to_number, span_i, source_pixel_i);
        num++;
      }
    }

    cell->average_color = math::safe_divide(accum, float(num));

    /* If a cell was updated, mark all adjacent cells as needing their corners updated */
    foreach_neighbor_cell_index(
        i, [&](const int neighbor_i) { dirty_corner_cell[neighbor_i] = true; });
  });

  const IndexMask corners_to_recalculate = IndexMask::from_bools(dirty_corner_cell, memory);
  corners_to_recalculate.foreach_index([&](const int cell_i) {
    /* Gather the nearby corners into an array */
    const Array<std::optional<float4>, 27> neighbor_averages = gather_surrounding_averages(cell_i);

    /* Recalculate each corner */
    for (const CornerType corner : corner_types) {
      const int corner_index = int(corner);
      const Span<int> neighbor_indices = corner_to_adjacent_neighbors.lookup(corner);

      int num = 0;
      float4 accum(0.0f);
      for (const int neighbor_i : neighbor_indices) {
        if (neighbor_averages[neighbor_i].has_value()) {
          accum += neighbor_averages[neighbor_i].value();
          num++;
        }
      }
      BLI_assert(num > 0);
      cells_[cell_i]->corner_values[corner_index] = math::safe_divide(accum, float(num));
    }
  });
}

float4 Paint3DHashGrid::interpolate_color_at(const float3 position) const
{
  const int3 cell_index = to_cell(position);
  const int index = to_index(cell_index);
  const Value *cell_value = cells_[index];
  if (cell_value == nullptr) {
    BLI_assert(0);
    return float4(0.0f);
  }

  /* Turn position into 0.0 ~ 1.0 linear factors */
  const float3 cell_min(float3(cell_index) * dim_);

  const float3 offset_position = position - bounds_.min - cell_min;
  const float3 factors = offset_position / dim_;
  BLI_assert(factors.x >= 0.0f && factors.x <= 1.0f);
  BLI_assert(factors.y >= 0.0f && factors.y <= 1.0f);
  BLI_assert(factors.z >= 0.0f && factors.z <= 1.0f);

  /* Do trilinear interpolation of the corner values */
  const float4 c_00 = cell_value->corner_values[int(CornerType::v_000)] * (1.0f - factors.x) +
                      cell_value->corner_values[int(CornerType::v_001)] * factors.x;
  const float4 c_01 = cell_value->corner_values[int(CornerType::v_010)] * (1.0f - factors.x) +
                      cell_value->corner_values[int(CornerType::v_011)] * factors.x;
  const float4 c_10 = cell_value->corner_values[int(CornerType::v_100)] * (1.0f - factors.x) +
                      cell_value->corner_values[int(CornerType::v_101)] * factors.x;
  const float4 c_11 = cell_value->corner_values[int(CornerType::v_110)] * (1.0f - factors.x) +
                      cell_value->corner_values[int(CornerType::v_111)] * factors.x;

  const float4 c_0 = c_00 * (1.0f - factors.y) + c_01 * factors.y;
  const float4 c_1 = c_10 * (1.0f - factors.y) + c_11 * factors.y;

  const float4 c = c_0 * (1.0f - factors.z) + c_1 * factors.z;

  return c;
}
}  // namespace ed::sculpt_paint::image
}  // namespace blender
