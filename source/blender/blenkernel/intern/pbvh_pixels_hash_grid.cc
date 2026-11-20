/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BLI_function_ref.hh"
#include "BLI_math_vector_types.hh"

#include "BKE_paint_bvh_pixels.hh"
#include "BLI_math_interp.hh"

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

static inline float4 lerp(const float4 &v0, const float4 &v1, const float t)
{
  if (v0 == float4(-1.0f) && v1 == float4(-1.0f)) [[unlikely]] {
    return float4(-1.0f);
  }
  if (v0 == float4(-1.0f)) {
    return v1;
  }
  if (v1 == float4(-1.0f)) {
    return v0;
  }
  return math::interpolate(v0, v1, t);
}

float3 PaintHashGrid::calc_uvw(const float3 position, std::pair<int3, int3> cell_0_and_1) const
{
  const int3 cell_0 = cell_0_and_1.first;
  const int3 cell_1 = cell_0_and_1.second;

  const float3 base_offset = position - bounds_.min;
  const float3 cell_0_center_pos = float3(cell_0) * dim_ + dim_ / 2.0f;

  const float3 cell_1_center_pos = float3(cell_1) * dim_ + dim_ / 2.0f;
  const float3 divisor = cell_1_center_pos - cell_0_center_pos;

  BLI_assert(cell_1_center_pos.x >= cell_0_center_pos.x);
  BLI_assert(cell_1_center_pos.y >= cell_0_center_pos.y);
  BLI_assert(cell_1_center_pos.z >= cell_0_center_pos.z);
  const float3 clamped = math::clamp(base_offset, cell_0_center_pos, cell_1_center_pos);
  const float3 relative = clamped - cell_0_center_pos;

  const float3 factors = math::safe_divide(relative, divisor);
  BLI_assert(factors.x >= 0.0f && factors.x <= 1.0f);
  BLI_assert(factors.y >= 0.0f && factors.y <= 1.0f);
  BLI_assert(factors.z >= 0.0f && factors.z <= 1.0f);

  return factors;
}

float4 PaintHashGrid::trilinear_interpolate_color_at(const float3 position) const
{
  PRF_scope(ProfileCategory::Editor);
  /* Calculate the 8 NN cells, floor the offset to find the lower bound, add 1 to find the upper
   * bound */
  const int3 cell_min = math::max(to_cell_id(position - float3(dim_ / 2.0f)), int3(0));
  const int3 cell_max = math::min(cell_min + int3(1), num_cells_ - int3(1));

  Array<float4, 8> neighbor_colors = get_trilinear_neighbor_colors(
      std::make_pair(cell_min, cell_max));
  return trilinear_interpolate_color_at(
      position, std::make_pair(cell_min, cell_max), neighbor_colors);
}

float4 PaintHashGrid::trilinear_interpolate_color_at(const float3 position,
                                                     const std::pair<int3, int3> cell_0_and_1,
                                                     const Array<float4, 8> &neighbor_colors) const
{
  PRF_scope(ProfileCategory::Editor);
  const float3 uvw = calc_uvw(position, cell_0_and_1);

  const float4 v_00 = lerp(neighbor_colors[0], neighbor_colors[1], uvw.x);

  const float4 v_01 = lerp(neighbor_colors[2], neighbor_colors[3], uvw.x);
  const float4 v_0 = lerp(v_00, v_01, uvw.y);

  const float4 v_10 = lerp(neighbor_colors[4], neighbor_colors[5], uvw.x);

  const float4 v_11 = lerp(neighbor_colors[6], neighbor_colors[7], uvw.x);
  const float4 v_1 = lerp(v_10, v_11, uvw.y);

  const float4 v = lerp(v_0, v_1, uvw.z);

  if (v == float4(-1.0f)) {
    BLI_assert(0);
    return float4(0.0f);
  }
  return v;
}

float4 PaintHashGrid::tricubic_interpolate_color_at(const float3 position,
                                                    const std::pair<int3, int3> cell_0_and_1,
                                                    const Array<float4, 64> &neighbor_colors) const
{
  const float3 uvw = calc_uvw(position, cell_0_and_1);

  const float4 wx = math::cubic_filter_coefficients<math::eCubicFilter::BSpline>(uvw.x);
  const float4 wy = math::cubic_filter_coefficients<math::eCubicFilter::BSpline>(uvw.y);
  const float4 wz = math::cubic_filter_coefficients<math::eCubicFilter::BSpline>(uvw.z);

  int neighbor_i = 0;
  float4 result(0.0f);
  for (const int k : IndexRange(4)) {
    for (const int j : IndexRange(4)) {
      for (const int i : IndexRange(4)) {
        float w = wx[i] * wy[j] * wz[k];
        result += w * neighbor_colors[neighbor_i];
        neighbor_i++;
      }
    }
  }
  return result;
}
}  // namespace blender::bke::pbvh::pixels
