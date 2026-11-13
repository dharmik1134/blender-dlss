/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup geo
 */

#include <algorithm>

#include "BLI_array.hh"
#include "BLI_math_vector.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_span.hh"
#include "BLI_utility_mixins.hh"

namespace blender::geometry {

/**
 * Points sorted into a uniform grid, for finding all points within a fixed radius ("index sort"
 * in "A Parallel SPH Implementation on Multi-Core CPUs", Ihmsen et al. 2011). Cells are at least
 * as large as the radius, so a search visits at most 3 x 3 x 3 cells, and the points of a row of
 * cells are contiguous in memory. For the same points, searches are deterministic.
 */
class PointGrid : NonCopyable, NonMovable {
  float radius_;
  float3 min_;
  float3 max_;
  float inv_cell_size_ = 0.0f;
  int3 resolution_ = int3(0);
  /** Start of every cell in the sorted arrays, plus the total at the end. */
  Array<int> cell_offsets_;
  Array<int> sorted_indices_;
  Array<float3> sorted_positions_;

  /** The cell coordinate of `value` along `axis`, clamped to one cell outside of the grid. */
  int cell_coordinate(const float value, const int axis) const
  {
    const float cell = std::floor((value - min_[axis]) * inv_cell_size_);
    /* Clamp in floating point first, so points far outside of the grid can't overflow. */
    return int(std::clamp(cell, -1.0f, float(resolution_[axis])));
  }

 public:
  /** \note The grid keeps a copy of the positions. */
  PointGrid(Span<float3> positions, float radius);

  float radius() const
  {
    return radius_;
  }

  /** Call `fn(index, distance_sq)` for every point within the radius of `position`. */
  template<typename Fn> void foreach_in_radius(const float3 &position, Fn &&fn) const
  {
    if (sorted_indices_.is_empty()) {
      return;
    }
    int3 min, max;
    for (const int axis : IndexRange(3)) {
      /* Decide in world space whether the search misses all points, since rounding can put a
       * point on the upper bound just past the last cell, where it is stored anyway. */
      if (position[axis] + radius_ < min_[axis] || position[axis] - radius_ > max_[axis]) {
        return;
      }
      min[axis] = std::max(this->cell_coordinate(position[axis] - radius_, axis), 0);
      max[axis] = std::min(this->cell_coordinate(position[axis] + radius_, axis),
                           resolution_[axis] - 1);
    }
    const float radius_sq = radius_ * radius_;
    for (int z = min.z; z <= max.z; z++) {
      for (int y = min.y; y <= max.y; y++) {
        /* The cells of a row are adjacent, so their points form one contiguous range. */
        const int row = (z * resolution_.y + y) * resolution_.x;
        const int begin = cell_offsets_[row + min.x];
        const int end = cell_offsets_[row + max.x + 1];
        for (int i = begin; i < end; i++) {
          const float distance_sq = math::distance_squared(position, sorted_positions_[i]);
          if (distance_sq <= radius_sq) {
            fn(sorted_indices_[i], distance_sq);
          }
        }
      }
    }
  }

  /** Number of points within the radius of `position`. */
  int count_in_radius(const float3 &position) const
  {
    int count = 0;
    this->foreach_in_radius(position, [&](int /*index*/, float /*distance_sq*/) { count++; });
    return count;
  }
};

}  // namespace blender::geometry
