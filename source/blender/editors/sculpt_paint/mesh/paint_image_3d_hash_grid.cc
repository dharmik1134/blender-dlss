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

void Paint3DHashGrid::update(
    Span<int> offsets,
    const Map<bke::image::TileNumber, TileColorspaceProcessor> &tile_processors,
    const Map<bke::image::TileNumber, BufferType> &tile_buffers,
    const Span<bke::image::TileNumber> tile_index_to_number)
{
  /* Iterate over all cells, if it needs an update, do an update */
  IndexMaskMemory memory;
  const IndexMask dirty_cells = IndexMask::from_predicate(
      cells_.index_range(), memory, [&](const int i) {
        return cells_[i] && cells_[i]->flags.dirty;
      });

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

    cell->flags.dirty = false;
    cell->average_color = math::safe_divide(accum, float(num));
  }, exec_mode::grain_size(16));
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

  /* Calculate the 8 NN cells, floor the offset to find the lower bound, add 1 to find the upper
   * bound */
  const int3 c_000 = math::max(to_cell(position - float3(dim_ / 2.0f)), int3(0));
  const int3 c_001(std::min(c_000.x + 1, num_cells_.x - 1), c_000.y, c_000.z);

  const int3 c_010(c_000.x, std::min(c_000.y + 1, num_cells_.y - 1), c_000.z);
  const int3 c_011(
      c_000.x, std::min(c_000.y + 1, num_cells_.y - 1), std::min(c_000.z + 1, num_cells_.z - 1));

  const int3 c_100(c_000.x, c_000.y, std::min(c_000.z + 1, num_cells_.z - 1));
  const int3 c_101(
      std::min(c_000.x + 1, num_cells_.x - 1), c_000.y, std::min(c_000.z + 1, num_cells_.z - 1));

  const int3 c_110(
      c_000.x, std::min(c_000.y + 1, num_cells_.y - 1), std::min(c_000.z + 1, num_cells_.z - 1));
  const int3 c_111(std::min(c_000.x + 1, num_cells_.x - 1),
                   std::min(c_000.y + 1, num_cells_.y - 1),
                   std::min(c_000.z + 1, num_cells_.z - 1));

  /* Find the fractional remaining amount of the offset and divide by the cell width to get the 0 -
   * 1 normalized factor */
  const float3 base_offset = position - bounds_.min;
  const float3 cell_min_center_pos = float3(c_000) * dim_ + dim_ / 2.0f;
  const float3 relative_pos = base_offset - cell_min_center_pos;

  const float3 cell_max_center_pos = float3(c_111) * dim_ + dim_ / 2.0f;
  const float3 divisor = cell_max_center_pos - cell_min_center_pos;
  BLI_assert(cell_max_center_pos.x >= cell_min_center_pos.x);
  BLI_assert(cell_max_center_pos.y >= cell_min_center_pos.y);
  BLI_assert(cell_max_center_pos.z >= cell_min_center_pos.z);

  const float3 factors = math::safe_divide(relative_pos, divisor);
  BLI_assert(factors.x >= 0.0f && factors.x <= 1.0f);
  BLI_assert(factors.y >= 0.0f && factors.y <= 1.0f);
  BLI_assert(factors.z >= 0.0f && factors.z <= 1.0f);

  /* Do trilinear interpolation of the cell values */
  const float4 c_00 = cells_[to_index(c_000)]->average_color * (1.0f - factors.x) +
                      cells_[to_index(c_001)]->average_color * factors.x;
  const float4 c_01 = cells_[to_index(c_010)]->average_color * (1.0f - factors.x) +
                      cells_[to_index(c_011)]->average_color * factors.x;
  const float4 c_10 = cells_[to_index(c_100)]->average_color * (1.0f - factors.x) +
                      cells_[to_index(c_101)]->average_color * factors.x;
  const float4 c_11 = cells_[to_index(c_110)]->average_color * (1.0f - factors.x) +
                      cells_[to_index(c_111)]->average_color * factors.x;

  const float4 c_0 = c_00 * (1.0f - factors.y) + c_01 * factors.y;
  const float4 c_1 = c_10 * (1.0f - factors.y) + c_11 * factors.y;

  const float4 c = c_0 * (1.0f - factors.z) + c_1 * factors.z;

  return c;
}
}  // namespace ed::sculpt_paint::image
}  // namespace blender
