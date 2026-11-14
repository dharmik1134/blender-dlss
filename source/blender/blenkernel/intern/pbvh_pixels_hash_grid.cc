/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BLI_function_ref.hh"
#include "BLI_math_vector_types.hh"

#include "BKE_paint_bvh_pixels.hh"

namespace blender::bke::pbvh::pixels {
void PaintHashGrid::update(FunctionRef<float4(PixelSource)> fn)
{
  IndexMaskMemory memory;
  const IndexMask dirty_cells = IndexMask::from_predicate(
      cells_.index_range(), memory, [&](const int i) {
        return cells_[i] && cells_[i]->flags.dirty;
      });

  printf("Updating %d cells\n", dirty_cells.size());

  dirty_cells.foreach_index(
      [&](const int i) {
        Value *cell = cells_[i];

        float4 accum(0.0f);
        const int num = cell->pixel_sources.size();

        if (num == 0) {
          cell->flags.dirty = false;
          return;
        }

        for (const PixelSource pixel_source : cell->pixel_sources) {
          accum += fn(pixel_source);
        }

        cell->flags.dirty = false;
        cell->average_color = accum / float(num);
        float4 result = accum / float(num);
        printf("\t%f %f %f (%d)\n", result.x, result.y, result.z, num);
      },
      exec_mode::grain_size(16));
}

static inline std::optional<float4> lerp(const std::optional<float4>& v0,
                                  const std::optional<float4>& v1,
                                  const float t)
{
  if (!v0.has_value() && !v1.has_value()) [[unlikely]] {
    return std::nullopt;
  }
  if (!v0.has_value()) [[unlikely]] {
    return v1;
  }
  if (!v1.has_value()) [[unlikely]] {
    return v0;
  }
  return v0.value() * (1.0f - t) + v1.value() * t;
}

float4 PaintHashGrid::interpolate_color_at(const float3 position) const
{
  const int3 cell_key = to_key(position);
  const int index = to_index(cell_key);
  const Value *cell_value = cells_[index];
  if (cell_value == nullptr) {
    BLI_assert(0);
    return float4(0.0f);
  }

  /* Calculate the 8 NN cells, floor the offset to find the lower bound, add 1 to find the upper
   * bound */
  const int3 cell_min = math::max(to_key(position - float3(dim_ / 2.0f)), int3(0));
  const int3 cell_max = math::min(cell_min + int3(1), num_cells_ - int3(1));

  const int3 c_000 = cell_min;
  const int3 c_001(cell_max.x, cell_min.y, cell_min.z);

  const int3 c_010(cell_min.x, cell_max.y, cell_min.z);
  const int3 c_011(cell_max.x, cell_max.y, cell_min.z);

  const int3 c_100(cell_min.x, cell_min.y, cell_max.z);
  const int3 c_101(cell_max.x, cell_min.y, cell_max.z);

  const int3 c_110(cell_min.x, cell_max.y, cell_max.z);
  const int3 c_111 = cell_max;

  Array<int3, 8> cells = {c_000, c_001, c_010, c_011, c_100, c_101, c_110, c_111};
  /* Find the fractional remaining amount of the offset and divide by the cell width to get the 0 -
   * 1 normalized factor */
  const float3 base_offset = position - bounds_.min;
  const float3 cell_min_center_pos = float3(c_000) * dim_ + dim_ / 2.0f;

  const float3 cell_max_center_pos = float3(c_111) * dim_ + dim_ / 2.0f;
  const float3 divisor = cell_max_center_pos - cell_min_center_pos;

  BLI_assert(cell_max_center_pos.x >= cell_min_center_pos.x);
  BLI_assert(cell_max_center_pos.y >= cell_min_center_pos.y);
  BLI_assert(cell_max_center_pos.z >= cell_min_center_pos.z);
  const float3 clamped = math::clamp(base_offset, cell_min_center_pos, cell_max_center_pos);
  const float3 relative = clamped - cell_min_center_pos;

  const float3 factors = math::safe_divide(relative, divisor);
  BLI_assert(factors.x >= 0.0f && factors.x <= 1.0f);
  BLI_assert(factors.y >= 0.0f && factors.y <= 1.0f);
  BLI_assert(factors.z >= 0.0f && factors.z <= 1.0f);

  std::optional<float4> v_000 = cells_[to_index(c_000)]->average_color;
  std::optional<float4> v_001 = cells_[to_index(c_001)]->average_color;
  std::optional<float4> v_010 = cells_[to_index(c_010)]->average_color;
  std::optional<float4> v_011 = cells_[to_index(c_011)]->average_color;
  std::optional<float4> v_100 = cells_[to_index(c_100)]->average_color;
  std::optional<float4> v_101 = cells_[to_index(c_101)]->average_color;
  std::optional<float4> v_110 = cells_[to_index(c_110)]->average_color;
  std::optional<float4> v_111 = cells_[to_index(c_111)]->average_color;

  /* Do trilinear interpolation of the cell values */
  const std::optional<float4> v_00 = lerp(v_000, v_001 , factors.x);
  const std::optional<float4> v_01 = lerp(v_010, v_011 , factors.x);
  const std::optional<float4> v_10 = lerp(v_100, v_101 , factors.x);
  const std::optional<float4> v_11 = lerp(v_110, v_111 , factors.x);

  const std::optional<float4> v_0 = lerp(v_00, v_01, factors.y);
  const std::optional<float4> v_1 = lerp(v_10, v_11, factors.y);

  const std::optional<float4> v = lerp(v_0, v_1, factors.z);

  return v.value_or(float4(0.0f));
}
}  // namespace blender::bke::pbvh::pixels
