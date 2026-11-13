/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include <algorithm>

#include "BLI_rand.hh"
#include "BLI_vector.hh"

#include "GEO_point_grid.hh"

#include "testing/testing.h"

namespace blender::geometry::tests {

static Vector<int> brute_force(const Span<float3> points, const float3 &query, const float radius)
{
  Vector<int> result;
  for (const int i : points.index_range()) {
    if (math::distance_squared(query, points[i]) <= radius * radius) {
      result.append(i);
    }
  }
  return result;
}

TEST(point_grid, MatchesBruteForce)
{
  /* Random points plus a lattice, so that some points lie exactly on the upper bound and on cell
   * borders, and one point far away. Queries come from inside, outside and far away. */
  RandomNumberGenerator rng(3);
  Vector<float3> points;
  for (const int z : IndexRange(5)) {
    for (const int y : IndexRange(5)) {
      for (const int x : IndexRange(5)) {
        points.append(float3(x, y, z) * 0.1f - 0.2f);
      }
    }
  }
  for ([[maybe_unused]] const int i : IndexRange(500)) {
    points.append(float3(rng.get_float(), rng.get_float(), rng.get_float()) * 0.6f - 0.2f);
  }
  points.append(float3(5.0f, 0.0f, 0.0f));
  const float radius = 0.1f;
  const PointGrid grid(points, radius);

  Vector<float3> queries = points;
  for ([[maybe_unused]] const int i : IndexRange(500)) {
    queries.append(float3(rng.get_float(), rng.get_float(), rng.get_float()) * 1.2f - 0.5f);
  }
  queries.append(float3(-10.0f));
  queries.append(float3(4.95f, 0.0f, 0.0f));
  for (const float3 &query : queries) {
    const Vector<int> expected = brute_force(points, query, radius);
    Vector<int> found;
    grid.foreach_in_radius(query, [&](const int i, float /*distance_sq*/) { found.append(i); });
    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, expected);
    EXPECT_EQ(grid.count_in_radius(query), expected.size());
  }
}

TEST(point_grid, Empty)
{
  const PointGrid grid({}, 1.0f);
  EXPECT_EQ(grid.count_in_radius(float3(0.0f)), 0);
}

TEST(point_grid, SpreadOutPointsStayCorrect)
{
  /* A tiny radius over a huge extent would need billions of cells; the grid uses larger cells
   * instead, and searches still find exactly the points within the radius. */
  const Vector<float3> points = {float3(0.0f), float3(1e-4f, 0.0f, 0.0f), float3(1e4f)};
  const PointGrid grid(points, 1e-3f);
  EXPECT_EQ(grid.count_in_radius(float3(0.0f)), 2);
  EXPECT_EQ(grid.count_in_radius(float3(1e4f)), 1);
  EXPECT_EQ(grid.count_in_radius(float3(5e3f)), 0);
}

}  // namespace blender::geometry::tests
