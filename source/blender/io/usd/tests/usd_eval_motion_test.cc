/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"
#include "tests/blendfile_loading_base_test.h"

#include "usd_stage_eval.hh"

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xform.h>

namespace blender::io::usd {

class usd_eval_time_samples : public BlendfileLoadingBaseTest {};
class usd_eval_time_neighborhood : public BlendfileLoadingBaseTest {};

namespace {

MotionTimeNeighborhood resolve(Span<double> samples, double current, double open, double close)
{
  MotionShutter shutter;
  shutter.open = open;
  shutter.close = close;
  return resolve_time_neighborhood(samples, pxr::UsdTimeCode(current), shutter);
}

}  // namespace

TEST_F(usd_eval_time_samples, gathers_union_of_authored_samples)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomXform root = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Root"));
  root.AddTranslateOp().Set(pxr::GfVec3d(0, 0, 0), pxr::UsdTimeCode(1.0));
  root.GetPrim()
      .GetAttribute(pxr::TfToken("xformOp:translate"))
      .Set(pxr::GfVec3d(1, 0, 0), pxr::UsdTimeCode(5.0));

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/Root/Mesh"));
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}}, pxr::UsdTimeCode(3.0));
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{1, 0, 0}}, pxr::UsdTimeCode(5.0));
  mesh.GetVelocitiesAttr().Set(pxr::VtVec3fArray{{0, 0, 0}}, pxr::UsdTimeCode(7.0));
  mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray{3}, pxr::UsdTimeCode(9.0));

  pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/Root/Instancer"));
  instancer.GetPositionsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}}, pxr::UsdTimeCode(11.0));

  /* A sample outside the root is not included. */
  pxr::UsdGeomXform other = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Other"));
  other.AddTranslateOp().Set(pxr::GfVec3d(0, 0, 0), pxr::UsdTimeCode(100.0));

  const Vector<double> samples = gather_authored_time_samples(root.GetPrim());
  ASSERT_EQ(samples.size(), 6);
  const double expected[] = {1.0, 3.0, 5.0, 7.0, 9.0, 11.0};
  for (const int i : IndexRange(6)) {
    EXPECT_EQ(samples[i], expected[i]);
  }
}

TEST_F(usd_eval_time_samples, static_stage_has_no_samples)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomXform root = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Root"));
  root.AddTranslateOp().Set(pxr::GfVec3d(1, 2, 3));
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/Root/Mesh"));
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}});

  EXPECT_TRUE(gather_authored_time_samples(root.GetPrim()).is_empty());
}

TEST_F(usd_eval_time_neighborhood, still_shutter_resolves_single_sample)
{
  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood still = resolve(samples, 2.0, 0.0, 0.0);
  EXPECT_EQ(still.count, 1);
  EXPECT_EQ(still.previous, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(still.current, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(still.next, pxr::UsdTimeCode(2.0));
  EXPECT_FALSE(still.has_previous());
  EXPECT_FALSE(still.has_next());

  MotionShutter shutter;
  shutter.open = -0.5;
  shutter.close = 0.5;
  const MotionTimeNeighborhood def = resolve_time_neighborhood(
      samples, pxr::UsdTimeCode::Default(), shutter);
  EXPECT_EQ(def.count, 1);
  EXPECT_TRUE(def.current.IsDefault());
}

TEST_F(usd_eval_time_neighborhood, dense_samples_snap_to_adjacent)
{
  const Vector<double> samples = {1.0, 2.0, 3.0, 4.0, 5.0};
  const MotionTimeNeighborhood n = resolve(samples, 3.0, -0.5, 0.5);
  EXPECT_EQ(n.count, 3);
  EXPECT_EQ(n.previous, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(n.current, pxr::UsdTimeCode(3.0));
  EXPECT_EQ(n.next, pxr::UsdTimeCode(4.0));
  EXPECT_TRUE(n.has_previous());
  EXPECT_TRUE(n.has_next());
}

TEST_F(usd_eval_time_neighborhood, sparse_samples_snap_within_authored_range)
{
  const Vector<double> samples = {1.0, 11.0, 21.0};
  const MotionTimeNeighborhood n = resolve(samples, 11.0, -2.0, 2.0);
  EXPECT_EQ(n.count, 3);
  EXPECT_EQ(n.previous, pxr::UsdTimeCode(1.0));
  EXPECT_EQ(n.next, pxr::UsdTimeCode(21.0));

  /* Between samples, the window ends snap outward to the surrounding samples. */
  const MotionTimeNeighborhood between = resolve(samples, 6.0, -1.0, 1.0);
  EXPECT_EQ(between.previous, pxr::UsdTimeCode(1.0));
  EXPECT_EQ(between.next, pxr::UsdTimeCode(11.0));
}

TEST_F(usd_eval_time_neighborhood, clamps_at_stage_bounds)
{
  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood start = resolve(samples, 1.0, -1.0, 1.0);
  EXPECT_EQ(start.count, 2);
  EXPECT_EQ(start.previous, pxr::UsdTimeCode(1.0));
  EXPECT_EQ(start.next, pxr::UsdTimeCode(2.0));
  EXPECT_FALSE(start.has_previous());

  const MotionTimeNeighborhood end = resolve(samples, 3.0, -1.0, 1.0);
  EXPECT_EQ(end.count, 2);
  EXPECT_EQ(end.previous, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(end.next, pxr::UsdTimeCode(3.0));
  EXPECT_FALSE(end.has_next());

  const MotionTimeNeighborhood single = resolve({7.0}, 7.0, -1.0, 1.0);
  EXPECT_EQ(single.count, 1);
}

TEST_F(usd_eval_time_neighborhood, no_authored_samples_uses_continuous_window)
{
  const MotionTimeNeighborhood n = resolve({}, 10.0, -0.25, 0.75);
  EXPECT_EQ(n.count, 3);
  EXPECT_EQ(n.previous, pxr::UsdTimeCode(9.75));
  EXPECT_EQ(n.current, pxr::UsdTimeCode(10.0));
  EXPECT_EQ(n.next, pxr::UsdTimeCode(10.75));

  /* An asymmetric window keeps the ordering. */
  const MotionTimeNeighborhood forward = resolve({}, 10.0, 0.25, 0.75);
  EXPECT_EQ(forward.previous, pxr::UsdTimeCode(10.0));
  EXPECT_EQ(forward.next, pxr::UsdTimeCode(10.75));
  EXPECT_EQ(forward.count, 2);
}

}  // namespace blender::io::usd
