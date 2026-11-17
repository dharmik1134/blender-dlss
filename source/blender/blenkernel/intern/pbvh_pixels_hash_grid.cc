/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BLI_function_ref.hh"
#include "BLI_math_vector_types.hh"

#include "BKE_paint_bvh_pixels.hh"

#include "PRF_profile.hh"

namespace blender::bke::pbvh::pixels {
void PaintHashGrid::update(FunctionRef<float4(PixelSource)> fn)
{
  struct ColorAccum {
    float4 color = float4(0.0f);
    int count = 0;
  };

  PRF_scope(ProfileCategory::Editor);
  Vector<Value *> dirty_cells;
  {
    for (std::pair<Key, Value *> entry : cells_) {
      if (entry.second->flags.dirty) {
        dirty_cells.append(entry.second);
      }
    }
  }

  threading::parallel_for(dirty_cells.index_range(), 1, [&](const IndexRange range) {
    for (const int cell_i : range) {
      Value *cell = dirty_cells[cell_i];

      if (cell->pixel_sources.is_empty()) {
        cell->flags.dirty = false;
        continue;
      }

      const ColorAccum total = threading::parallel_reduce(
          cell->pixel_sources.index_range(),
          512,
          ColorAccum(),
          [&](const IndexRange source_range, const ColorAccum &init) {
            ColorAccum result = init;
            for (const int source_i : source_range) {
              result.color += fn(cell->pixel_sources[source_i]);
              result.count++;
            }
            return result;
          },
          [&](const ColorAccum &a, const ColorAccum &b) {
            return ColorAccum{a.color + b.color, a.count + b.count};
          });

      cell->flags.dirty = false;
      cell->average_color = total.color / float(total.count);
    }
  });
}

static inline std::optional<float4> lerp(const std::optional<float4> &v0,
                                         const std::optional<float4> &v1,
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

float3 PaintHashGrid::calc_factors(const float3 position, std::pair<int3, int3> min_max) const
{
  const int3 cell_min = min_max.first;
  const int3 cell_max = min_max.second;

  const float3 base_offset = position - bounds_.min;
  const float3 cell_min_center_pos = float3(cell_min) * dim_ + dim_ / 2.0f;

  const float3 cell_max_center_pos = float3(cell_max) * dim_ + dim_ / 2.0f;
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

  return factors;
}

float4 PaintHashGrid::interpolate_color_at(const float3 position) const
{
  PRF_scope(ProfileCategory::Editor);
  /* Calculate the 8 NN cells, floor the offset to find the lower bound, add 1 to find the upper
   * bound */
  const int3 cell_min = math::max(to_cell_id(position - float3(dim_ / 2.0f)), int3(0));
  const int3 cell_max = math::min(cell_min + int3(1), num_cells_ - int3(1));

  Array<std::optional<float4>, 8> neighbor_colors = get_neighbor_colors(
      std::make_pair(cell_min, cell_max));
  return interpolate_color_at(position, std::make_pair(cell_min, cell_max), neighbor_colors);
}

float4 PaintHashGrid::interpolate_color_at(
    const float3 position,
    const std::pair<int3, int3> min_max,
    const Array<std::optional<float4>, 8> &neighbor_colors) const
{
  PRF_scope(ProfileCategory::Editor);
  const int3 cell_min = min_max.first;
  const int3 cell_max = min_max.second;
  const float3 factors = calc_factors(position, std::make_pair(cell_min, cell_max));

  const std::optional<float4> v_000 = neighbor_colors[0];
  const std::optional<float4> v_001 = neighbor_colors[1];
  const std::optional<float4> v_00 = lerp(v_000, v_001, factors.x);

  const std::optional<float4> v_010 = neighbor_colors[2];
  const std::optional<float4> v_011 = neighbor_colors[3];
  const std::optional<float4> v_01 = lerp(v_010, v_011, factors.x);
  const std::optional<float4> v_0 = lerp(v_00, v_01, factors.y);

  const std::optional<float4> v_100 = neighbor_colors[4];
  const std::optional<float4> v_101 = neighbor_colors[5];
  const std::optional<float4> v_10 = lerp(v_100, v_101, factors.x);

  const std::optional<float4> v_110 = neighbor_colors[6];
  const std::optional<float4> v_111 = neighbor_colors[7];
  const std::optional<float4> v_11 = lerp(v_110, v_111, factors.x);
  const std::optional<float4> v_1 = lerp(v_10, v_11, factors.y);

  const std::optional<float4> v = lerp(v_0, v_1, factors.z);

  /* TODO: We should find a way to warn here if we somehow don't even have a NN to fallback to */
  return v.value_or(float4(0.0f));
}
}  // namespace blender::bke::pbvh::pixels
