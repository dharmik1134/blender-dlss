/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup geo
 */

#include "BLI_bounds.hh"
#include "BLI_offset_indices.hh"
#include "BLI_task.hh"

#include "GEO_point_grid.hh"

namespace blender::geometry {

PointGrid::PointGrid(const Span<float3> positions, const float radius) : radius_(radius)
{
  const std::optional<Bounds<float3>> bounds = bounds::min_max(positions);
  if (!bounds) {
    return;
  }
  /* Cells as large as the radius, unless that makes far more cells than points, for example
   * when a few points are far away from the rest. Larger cells stay correct, just slower. */
  const float3 extent = bounds->max - bounds->min;
  const double max_cells = std::max(double(positions.size()) * 4.0, 4096.0);
  float cell_size = radius > 0.0f ? radius : math::reduce_max(extent) + 1.0f;
  /* Count in double precision, which can't overflow for tiny cells. */
  const auto cells_for = [&](const float size) {
    const double3 resolution = math::floor(double3(extent) / double(size)) + 1.0;
    return resolution.x * resolution.y * resolution.z;
  };
  while (cells_for(cell_size) > max_cells) {
    cell_size *= 2.0f;
  }
  resolution_ = int3(math::floor(extent / cell_size)) + 1;
  min_ = bounds->min;
  max_ = bounds->max;
  inv_cell_size_ = 1.0f / cell_size;

  /* Counting sort of the points by cell. It is stable, so the points of a cell stay in index
   * order and searches are deterministic. */
  Array<int> point_cells(positions.size());
  threading::parallel_for(positions.index_range(), 4096, [&](const IndexRange range) {
    for (const int i : range) {
      int3 cell;
      for (const int axis : IndexRange(3)) {
        cell[axis] = std::clamp(
            this->cell_coordinate(positions[i][axis], axis), 0, resolution_[axis] - 1);
      }
      point_cells[i] = (cell.z * resolution_.y + cell.y) * resolution_.x + cell.x;
    }
  });
  cell_offsets_.reinitialize(resolution_.x * resolution_.y * resolution_.z + 1);
  cell_offsets_.fill(0);
  for (const int cell : point_cells) {
    cell_offsets_[cell]++;
  }
  offset_indices::accumulate_counts_to_offsets(cell_offsets_);
  Array<int> next = cell_offsets_;
  sorted_indices_.reinitialize(positions.size());
  sorted_positions_.reinitialize(positions.size());
  for (const int i : positions.index_range()) {
    const int dst = next[point_cells[i]]++;
    sorted_indices_[dst] = i;
    sorted_positions_[dst] = positions[i];
  }
}

}  // namespace blender::geometry
