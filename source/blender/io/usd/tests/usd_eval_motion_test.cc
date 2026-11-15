/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"
#include "tests/blendfile_loading_base_test.h"

#include "usd_stage_eval.hh"

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformOp.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeleton.h>

namespace blender::io::usd {

class usd_eval_time_samples : public BlendfileLoadingBaseTest {};
class usd_eval_time_neighborhood : public BlendfileLoadingBaseTest {};
class usd_eval_motion : public BlendfileLoadingBaseTest {};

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

TEST_F(usd_eval_time_samples, includes_skeleton_animation_samples)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdSkelRoot root = pxr::UsdSkelRoot::Define(stage, pxr::SdfPath("/Root"));
  pxr::UsdSkelSkeleton::Define(stage, pxr::SdfPath("/Root/Skel"));
  pxr::UsdSkelAnimation anim = pxr::UsdSkelAnimation::Define(stage,
                                                             pxr::SdfPath("/Root/Skel/Anim"));
  anim.GetTranslationsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}}, pxr::UsdTimeCode(2.0));
  anim.GetTranslationsAttr().Set(pxr::VtVec3fArray{{1, 0, 0}}, pxr::UsdTimeCode(4.0));

  const Vector<double> samples = gather_authored_time_samples(root.GetPrim());
  ASSERT_EQ(samples.size(), 2);
  EXPECT_EQ(samples[0], 2.0);
  EXPECT_EQ(samples[1], 4.0);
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

namespace {

MotionTimeNeighborhood neighborhood(const double previous, const double current, const double next)
{
  MotionTimeNeighborhood n;
  n.previous = pxr::UsdTimeCode(previous);
  n.current = pxr::UsdTimeCode(current);
  n.next = pxr::UsdTimeCode(next);
  n.count = 1 + int(previous != current) + int(next != current);
  return n;
}

pxr::UsdGeomMesh make_triangle(const pxr::UsdStageRefPtr &stage)
{
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/Mesh"));
  mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray{3});
  mesh.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray{0, 1, 2});
  return mesh;
}

}  // namespace

TEST_F(usd_eval_motion, authored_velocities_and_accelerations_are_returned)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomMesh mesh = make_triangle(stage);
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}});
  mesh.GetVelocitiesAttr().Set(pxr::VtVec3fArray{{1, 0, 0}, {2, 0, 0}, {3, 0, 0}});
  mesh.GetAccelerationsAttr().Set(pxr::VtVec3fArray{{0, 1, 0}, {0, 2, 0}, {0, 3, 0}});

  const MeshMotion motion = evaluate_mesh_motion(mesh.GetPrim(), neighborhood(1, 2, 3));
  EXPECT_EQ(motion.source, MeshMotionSource::Authored);
  EXPECT_EQ(motion.missing, MeshMotionMissing::None);
  ASSERT_EQ(motion.velocities.size(), 3);
  ASSERT_EQ(motion.accelerations.size(), 3);
  EXPECT_EQ(motion.velocities[1], float3(2, 0, 0));
  EXPECT_EQ(motion.accelerations[2], float3(0, 3, 0));
}

TEST_F(usd_eval_motion, velocity_is_derived_from_matching_point_samples)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomMesh mesh = make_triangle(stage);
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}},
                           pxr::UsdTimeCode(1.0));
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{2, 0, 0}, {3, 0, 0}, {2, 1, 0}},
                           pxr::UsdTimeCode(3.0));

  const MeshMotion motion = evaluate_mesh_motion(mesh.GetPrim(), neighborhood(1, 2, 3));
  EXPECT_EQ(motion.source, MeshMotionSource::Derived);
  EXPECT_EQ(motion.missing, MeshMotionMissing::None);
  ASSERT_EQ(motion.velocities.size(), 3);
  EXPECT_EQ(motion.velocities[0], float3(1, 0, 0));
  EXPECT_EQ(motion.velocities[2], float3(1, 0, 0));
  EXPECT_TRUE(motion.accelerations.is_empty());

  /* Without a distinct previous and next time there is nothing to derive from. */
  const MeshMotion none = evaluate_mesh_motion(mesh.GetPrim(), neighborhood(2, 2, 2));
  EXPECT_EQ(none.source, MeshMotionSource::None);
  EXPECT_EQ(none.missing, MeshMotionMissing::NoSamples);
  EXPECT_TRUE(none.velocities.is_empty());
}

TEST_F(usd_eval_motion, derived_velocity_is_dropped_when_topology_changes)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomMesh mesh = make_triangle(stage);
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}},
                           pxr::UsdTimeCode(1.0));
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}},
                           pxr::UsdTimeCode(3.0));

  const MeshMotion motion = evaluate_mesh_motion(mesh.GetPrim(), neighborhood(1, 2, 3));
  EXPECT_EQ(motion.source, MeshMotionSource::None);
  EXPECT_EQ(motion.missing, MeshMotionMissing::TopologyDiffers);
  EXPECT_TRUE(motion.velocities.is_empty());
}

TEST_F(usd_eval_motion, animated_transform_yields_previous_and_next_matrices)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
  pxr::UsdGeomXform xform = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Xf"));
  pxr::UsdGeomXformOp op = xform.AddTranslateOp();
  op.Set(pxr::GfVec3d(0, 0, 0), pxr::UsdTimeCode(1.0));
  op.Set(pxr::GfVec3d(4, 0, 0), pxr::UsdTimeCode(3.0));

  const TransformMotion motion = evaluate_transform_motion(
      xform.GetPrim(), neighborhood(1, 2, 3), false);
  EXPECT_FALSE(motion.is_static);
  EXPECT_EQ(motion.previous.location(), float3(0, 0, 0));
  EXPECT_EQ(motion.current.location(), float3(2, 0, 0));
  EXPECT_EQ(motion.next.location(), float3(4, 0, 0));
}

TEST_F(usd_eval_motion, static_transform_is_reported_static)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
  pxr::UsdGeomXform xform = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Xf"));
  xform.AddTranslateOp().Set(pxr::GfVec3d(1, 2, 3));

  const TransformMotion motion = evaluate_transform_motion(
      xform.GetPrim(), neighborhood(1, 2, 3), false);
  EXPECT_TRUE(motion.is_static);
  EXPECT_EQ(motion.previous.location(), float3(1, 2, 3));
  EXPECT_EQ(motion.next.location(), float3(1, 2, 3));

  /* Transforms are evaluated without reading mesh points or topology. */
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/Xf/Mesh"));
  EXPECT_TRUE(evaluate_transform_motion(mesh.GetPrim(), neighborhood(1, 2, 3), false).is_static);
}

TEST_F(usd_eval_motion, instancer_motion_is_per_instance)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
  pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(stage,
                                                                            pxr::SdfPath("/Inst"));
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Inst/Proto"));
  instancer.GetPrototypesRel().AddTarget(pxr::SdfPath("/Inst/Proto"));
  instancer.GetProtoIndicesAttr().Set(pxr::VtIntArray{0, 0});
  instancer.GetPositionsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {10, 0, 0}},
                                   pxr::UsdTimeCode(1.0));
  instancer.GetPositionsAttr().Set(pxr::VtVec3fArray{{2, 0, 0}, {10, 0, 0}},
                                   pxr::UsdTimeCode(3.0));

  const PointInstancerMotion motion = evaluate_point_instancer_motion(
      instancer.GetPrim(), neighborhood(1, 2, 3), false);
  EXPECT_FALSE(motion.is_static);
  ASSERT_EQ(motion.current_matrices.size(), 1);
  ASSERT_EQ(motion.previous_matrices[0].size(), 2);
  ASSERT_EQ(motion.next_matrices[0].size(), 2);
  EXPECT_EQ(motion.previous_matrices[0][0].location(), float3(0, 0, 0));
  EXPECT_EQ(motion.current_matrices[0][0].location(), float3(1, 0, 0));
  EXPECT_EQ(motion.next_matrices[0][0].location(), float3(2, 0, 0));
  /* The second instance does not move. */
  EXPECT_EQ(motion.previous_matrices[0][1].location(), float3(10, 0, 0));
  EXPECT_EQ(motion.next_matrices[0][1].location(), float3(10, 0, 0));
}

}  // namespace blender::io::usd
