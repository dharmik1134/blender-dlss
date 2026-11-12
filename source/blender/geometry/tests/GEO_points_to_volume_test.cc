/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "BLI_array.hh"
#include "BLI_math_matrix.hh"
#include "BLI_vector.hh"

#include "GEO_points_to_volume.hh"

#include "testing/testing.h"

#ifdef WITH_OPENVDB
#  include <openvdb/openvdb.h>
#endif

namespace blender::geometry::tests {

/** Length of the ellipsoid's extent along \a direction, which must be normalized. */
static float ellipsoid_extent(const float3x3 &axes, const float3 &direction)
{
  /* The ellipsoid is `{M * u : |u| = 1}`, its support along a direction d is `|M^T * d|`. */
  return math::length(math::transpose(axes) * direction);
}

static Vector<float3> plane_points(const int resolution, const float spacing)
{
  Vector<float3> positions;
  const float offset = float(resolution - 1) * spacing * 0.5f;
  for (const int y : IndexRange(resolution)) {
    for (const int x : IndexRange(resolution)) {
      positions.append(float3(float(x) * spacing - offset, float(y) * spacing - offset, 0.0f));
    }
  }
  return positions;
}

static int center_index(const int resolution)
{
  return (resolution / 2) * resolution + resolution / 2;
}

/**
 * Weighted variance of the neighborhood of \a center along \a axis, for a neighborhood that is
 * symmetric around the center, so that the mean is the center itself.
 */
static float symmetric_variance(const Span<float3> positions,
                                const float3 &center,
                                const float search_radius,
                                const int axis)
{
  double sum = 0.0;
  double weight_sum = 0.0;
  for (const float3 &position : positions) {
    const double distance = math::distance(position, center);
    if (distance > search_radius) {
      continue;
    }
    const double weight = 1.0 - std::pow(distance / search_radius, 3.0);
    sum += weight * std::pow(double(position[axis] - center[axis]), 2.0);
    weight_sum += weight;
  }
  return float(sum / weight_sum);
}

/** Variance of a uniformly filled neighborhood, see #points_fit_ellipsoids. */
static float reference_variance(const float search_radius)
{
  return 0.15f * search_radius * search_radius;
}

TEST(points_fit_ellipsoids, IsolatedPointIsSphere)
{
  const Array<float3> positions = {float3(1.0f, 2.0f, 3.0f)};
  const Array<float> radii = {0.5f};
  Array<float3> centers(1);
  Array<float3x3> axes(1);
  points_fit_ellipsoids(positions, radii, {}, centers, axes);

  EXPECT_V3_NEAR(centers[0], positions[0], 1e-6f);
  for (const float3 direction : {float3(1, 0, 0), float3(0, 1, 0), math::normalize(float3(1))}) {
    EXPECT_NEAR(ellipsoid_extent(axes[0], direction), 0.5f, 1e-6f);
  }
}

TEST(points_fit_ellipsoids, PlaneFlattensAlongNormal)
{
  const int resolution = 21;
  const Vector<float3> positions = plane_points(resolution, 0.1f);
  const Array<float> radii(positions.size(), 0.1f);
  PointEllipsoidParams params;
  params.search_radius = 0.35f;
  Array<float3> centers(positions.size());
  Array<float3x3> axes(positions.size());
  points_fit_ellipsoids(positions, radii, params, centers, axes);

  const int i = center_index(resolution);
  /* The neighborhood is symmetric, so smoothing does not move the point. */
  EXPECT_V3_NEAR(centers[i], positions[i], 1e-5f);

  /* There is no variance along the normal, so it is clamped to a quarter of the tangent variance.
   * The size is relative to the variance of a uniformly filled neighborhood. */
  const float tangent_variance = symmetric_variance(positions, positions[i], 0.35f, 0);
  const float scale = 0.1f / std::min(tangent_variance, reference_variance(0.35f));
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(1, 0, 0)), tangent_variance * scale, 1e-4f);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(0, 1, 0)), tangent_variance * scale, 1e-4f);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(0, 0, 1)), tangent_variance * 0.25f * scale, 1e-4f);
  /* A sheet is wider than the sphere, but much thinner. */
  EXPECT_GT(ellipsoid_extent(axes[i], float3(1, 0, 0)), 0.1f);
  EXPECT_LT(ellipsoid_extent(axes[i], float3(0, 0, 1)), 0.05f);
}

TEST(points_fit_ellipsoids, LineRespectsMaxStretch)
{
  Vector<float3> positions;
  for (const int x : IndexRange(41)) {
    positions.append(float3(float(x - 20) * 0.05f, 0.0f, 0.0f));
  }
  const Array<float> radii(positions.size(), 0.1f);
  PointEllipsoidParams params;
  params.search_radius = 0.3f;
  params.min_neighbors = 5;
  params.max_stretch = 2.0f;
  Array<float3> centers(positions.size());
  Array<float3x3> axes(positions.size());
  points_fit_ellipsoids(positions, radii, params, centers, axes);

  const int i = 20;
  const float line_variance = symmetric_variance(positions, positions[i], 0.3f, 0);
  const float scale = 0.1f / std::min(line_variance, reference_variance(0.3f));
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(1, 0, 0)), line_variance * scale, 1e-4f);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(0, 1, 0)), line_variance * 0.5f * scale, 1e-4f);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(0, 0, 1)), line_variance * 0.5f * scale, 1e-4f);
}

TEST(points_fit_ellipsoids, FewNeighborsStaySphere)
{
  const int resolution = 21;
  const Vector<float3> positions = plane_points(resolution, 0.1f);
  const Array<float> radii(positions.size(), 0.1f);
  PointEllipsoidParams params;
  params.search_radius = 0.35f;
  /* Half of the minimum is more than the 37 points within the search radius. */
  params.min_neighbors = 100;
  Array<float3> centers(positions.size());
  Array<float3x3> axes(positions.size());
  points_fit_ellipsoids(positions, radii, params, centers, axes);

  const int i = center_index(resolution);
  for (const float3 direction : {float3(1, 0, 0), float3(0, 0, 1), math::normalize(float3(1))}) {
    EXPECT_NEAR(ellipsoid_extent(axes[i], direction), 0.1f, 1e-6f);
  }
}

TEST(points_fit_ellipsoids, AnisotropyFadesWithNeighborCount)
{
  const int resolution = 21;
  const Vector<float3> positions = plane_points(resolution, 0.1f);
  const Array<float> radii(positions.size(), 0.1f);
  PointEllipsoidParams params;
  params.search_radius = 0.35f;
  /* The 37 neighbors are between half of the minimum and the minimum. */
  params.min_neighbors = 60;
  Array<float3> centers(positions.size());
  Array<float3x3> axes(positions.size());
  points_fit_ellipsoids(positions, radii, params, centers, axes);

  const int i = center_index(resolution);
  const float factor = (37.0f - 30.0f) / 30.0f;
  const float tangent_variance = symmetric_variance(positions, positions[i], 0.35f, 0);
  const float scale = 1.0f / std::min(tangent_variance, reference_variance(0.35f));
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(0, 0, 1)),
              0.1f * math::interpolate(1.0f, tangent_variance * 0.25f * scale, factor),
              1e-4f);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(1, 0, 0)),
              0.1f * math::interpolate(1.0f, tangent_variance * scale, factor),
              1e-4f);
}

TEST(points_fit_ellipsoids, DenseClusterKeepsRadius)
{
  /* All points are much closer together than the search radius, so their variance is tiny
   * compared to a filled neighborhood. The ellipsoid must not shrink below the radius. */
  const int resolution = 5;
  const Vector<float3> positions = plane_points(resolution, 0.01f);
  const Array<float> radii(positions.size(), 0.1f);
  PointEllipsoidParams params;
  params.search_radius = 1.0f;
  params.min_neighbors = 20;
  params.smoothing = 0.0f;
  Array<float3> centers(positions.size());
  Array<float3x3> axes(positions.size());
  points_fit_ellipsoids(positions, radii, params, centers, axes);

  const int i = center_index(resolution);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(1, 0, 0)), 0.1f, 1e-4f);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(0, 1, 0)), 0.1f, 1e-4f);
  EXPECT_NEAR(ellipsoid_extent(axes[i], float3(0, 0, 1)), 0.025f, 1e-4f);
}

TEST(points_fit_ellipsoids, SmoothingMovesTowardsNeighbors)
{
  Vector<float3> positions;
  for (const int x : IndexRange(10)) {
    positions.append(float3(float(x) * 0.1f, 0.0f, 0.0f));
  }
  const Array<float> radii(positions.size(), 0.1f);
  Array<float3> centers(positions.size());
  Array<float3x3> axes(positions.size());

  PointEllipsoidParams params;
  params.search_radius = 0.25f;
  params.min_neighbors = 3;
  params.smoothing = 0.0f;
  points_fit_ellipsoids(positions, radii, params, centers, axes);
  EXPECT_V3_NEAR(centers[0], positions[0], 1e-6f);

  /* The end point only has neighbors on one side, so it moves inwards. */
  params.smoothing = 1.0f;
  points_fit_ellipsoids(positions, radii, params, centers, axes);
  EXPECT_GT(centers[0].x, positions[0].x + 0.01f);
  EXPECT_NEAR(centers[0].y, 0.0f, 1e-6f);
  /* Interior points have a symmetric neighborhood. */
  EXPECT_V3_NEAR(centers[5], positions[5], 1e-5f);
}

#ifdef WITH_OPENVDB

static float sdf_value_at(const bke::VolumeGrid<float> &grid, const int3 &index)
{
  bke::VolumeTreeAccessToken token;
  const openvdb::FloatGrid &vdb_grid = grid.grid(token);
  return vdb_grid.getConstAccessor().getValue(openvdb::Coord(index.x, index.y, index.z));
}

TEST(ellipsoids_to_sdf_grid, SphereMatchesPointsToSdf)
{
  /* Off the voxel lattice, so that no voxel lies exactly on the edge of the narrow band, where
   * the two distance computations may round differently. */
  const Array<float3> positions = {float3(0.1013f, -0.2027f, 0.3041f)};
  const Array<float> radii = {0.5f};
  const Array<float3x3> axes = {float3x3::identity() * 0.5f};
  const float voxel_size = 0.05f;

  const bke::VolumeGrid<float> spheres = points_to_sdf_grid(positions, radii, voxel_size);
  const bke::VolumeGrid<float> ellipsoids = ellipsoids_to_sdf_grid(positions, axes, voxel_size);
  ASSERT_TRUE(spheres);
  ASSERT_TRUE(ellipsoids);

  bke::VolumeTreeAccessToken token_a;
  bke::VolumeTreeAccessToken token_b;
  const openvdb::FloatGrid &grid_a = spheres.grid(token_a);
  const openvdb::FloatGrid &grid_b = ellipsoids.grid(token_b);
  EXPECT_EQ(grid_a.activeVoxelCount(), grid_b.activeVoxelCount());
  EXPECT_EQ(grid_b.getGridClass(), openvdb::GRID_LEVEL_SET);
  EXPECT_NEAR(grid_a.voxelSize().x(), grid_b.voxelSize().x(), 1e-7);
  EXPECT_FLOAT_EQ(grid_a.background(), grid_b.background());

  const openvdb::FloatGrid::ConstAccessor accessor_b = grid_b.getConstAccessor();
  for (openvdb::FloatGrid::ValueOnCIter iter = grid_a.cbeginValueOn(); iter; ++iter) {
    EXPECT_TRUE(accessor_b.isValueOn(iter.getCoord()));
    EXPECT_NEAR(accessor_b.getValue(iter.getCoord()), *iter, 1e-4f);
  }
}

TEST(ellipsoids_to_sdf_grid, EllipsoidSurface)
{
  /* Semi-axes of 1.0 along X and 0.25 along Y and Z, rotated by 90 degrees around Z, so that the
   * long axis points along Y. */
  const float3x3 axes = float3x3(float3(0, 1, 0), float3(-0.25f, 0, 0), float3(0, 0, 0.25f));
  const float voxel_size = 0.05f;
  const bke::VolumeGrid<float> grid = ellipsoids_to_sdf_grid(
      Span<float3>({float3(0.0f)}), Span<float3x3>({axes}), voxel_size);
  ASSERT_TRUE(grid);

  /* Voxel indices map to `index * voxel_size` in object space. */
  EXPECT_LT(sdf_value_at(grid, int3(0, 0, 0)), 0.0f);
  EXPECT_LT(sdf_value_at(grid, int3(0, 19, 0)), 0.0f);
  EXPECT_GT(sdf_value_at(grid, int3(0, 21, 0)), 0.0f);
  EXPECT_LT(sdf_value_at(grid, int3(4, 0, 0)), 0.0f);
  EXPECT_GT(sdf_value_at(grid, int3(6, 0, 0)), 0.0f);
  EXPECT_LT(sdf_value_at(grid, int3(0, 0, -4)), 0.0f);
  EXPECT_GT(sdf_value_at(grid, int3(0, 0, -6)), 0.0f);
  EXPECT_GT(sdf_value_at(grid, int3(10, 10, 0)), 0.0f);
  /* The surface lies close to the zero crossing, in voxel units like #points_to_sdf_grid. */
  EXPECT_NEAR(sdf_value_at(grid, int3(0, 20, 0)), 0.0f, 0.05f);
  EXPECT_NEAR(sdf_value_at(grid, int3(5, 0, 0)), 0.0f, 0.05f);
}

TEST(ellipsoids_to_sdf_grid, Empty)
{
  const bke::VolumeGrid<float> grid = ellipsoids_to_sdf_grid({}, {}, 0.1f);
  ASSERT_TRUE(grid);
  bke::VolumeTreeAccessToken token;
  EXPECT_EQ(grid.grid(token).activeVoxelCount(), 0);
}

#endif

}  // namespace blender::geometry::tests
