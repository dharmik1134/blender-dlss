/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"
#include "tests/blendfile_loading_base_test.h"

#include "usd_stage_eval.hh"

#include "BLI_math_matrix.hh"
#include "BLI_math_vector.hh"

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformCommonAPI.h>

namespace blender::io::usd {

/** Initializes the ID types needed to allocate standalone meshes. */
class usd_eval_xform : public BlendfileLoadingBaseTest {};
class usd_eval_animation : public BlendfileLoadingBaseTest {};

namespace {

float3 translation_of(const float4x4 &mat)
{
  return mat.location();
}

void expect_near(const float3 &a, const float3 &b)
{
  EXPECT_NEAR(a.x, b.x, 1e-4f);
  EXPECT_NEAR(a.y, b.y, 1e-4f);
  EXPECT_NEAR(a.z, b.z, 1e-4f);
}

pxr::UsdGeomMesh define_mesh(const pxr::UsdStageRefPtr &stage, const char *path)
{
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath(path));
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}});
  mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray{4});
  mesh.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray{0, 1, 2, 3});
  return mesh;
}

}  // namespace

TEST_F(usd_eval_xform, world_matrix_composes_ancestors_and_stage_conversion)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->y);
  pxr::UsdGeomSetStageMetersPerUnit(stage, 0.5);

  pxr::UsdGeomXform parent = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Parent"));
  parent.AddTranslateOp().Set(pxr::GfVec3d(10, 0, 0));
  pxr::UsdGeomXform child = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Parent/Child"));
  child.AddTranslateOp().Set(pxr::GfVec3d(0, 2, 0));
  child.AddScaleOp().Set(pxr::GfVec3f(3, 3, 3));

  const pxr::UsdPrim prim = child.GetPrim();
  const float4x4 world = evaluate_world_matrix(prim, pxr::UsdTimeCode(0.0), false);
  /* Stage (10, 2, 0) is rotated about X for a Y-up stage: (x, -z, y). */
  expect_near(translation_of(world), float3(10, 0, 2));
  expect_near(math::transform_point(world, float3(1, 0, 0)), float3(13, 0, 2));
  expect_near(math::transform_point(world, float3(0, 1, 0)), float3(10, -0, 5));
  expect_near(math::transform_point(world, float3(0, 0, 1)), float3(10, -3, 2));

  const float4x4 scaled = evaluate_world_matrix(prim, pxr::UsdTimeCode(0.0), true);
  expect_near(translation_of(scaled), float3(5, 0, 1));

  /* The identity conversion of a Z-up stage leaves the composed matrix untouched. */
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
  pxr::UsdGeomSetStageMetersPerUnit(stage, 1.0);
  expect_near(translation_of(evaluate_world_matrix(prim, pxr::UsdTimeCode(0.0), true)),
              float3(10, 2, 0));
}

TEST_F(usd_eval_xform, matrix_op_and_trs_ops_follow_time_code)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);

  pxr::UsdGeomXform trs = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Trs"));
  pxr::UsdGeomXformOp translate = trs.AddTranslateOp();
  translate.Set(pxr::GfVec3d(0, 0, 0), pxr::UsdTimeCode(1.0));
  translate.Set(pxr::GfVec3d(4, 0, 0), pxr::UsdTimeCode(5.0));

  pxr::UsdGeomXform matrix = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Matrix"));
  pxr::UsdGeomXformOp matrix_op = matrix.AddTransformOp();
  pxr::GfMatrix4d m1(1.0);
  pxr::GfMatrix4d m2(1.0);
  m1.SetTranslateOnly(pxr::GfVec3d(0, 0, 0));
  m2.SetTranslateOnly(pxr::GfVec3d(0, 8, 0));
  matrix_op.Set(m1, pxr::UsdTimeCode(1.0));
  matrix_op.Set(m2, pxr::UsdTimeCode(5.0));

  expect_near(translation_of(evaluate_world_matrix(
                  stage->GetPrimAtPath(pxr::SdfPath("/Trs")), pxr::UsdTimeCode(3.0), false)),
              float3(2, 0, 0));
  expect_near(translation_of(evaluate_world_matrix(
                  stage->GetPrimAtPath(pxr::SdfPath("/Trs")), pxr::UsdTimeCode(5.0), false)),
              float3(4, 0, 0));
  expect_near(translation_of(evaluate_world_matrix(
                  stage->GetPrimAtPath(pxr::SdfPath("/Matrix")), pxr::UsdTimeCode(3.0), false)),
              float3(0, 4, 0));
  expect_near(translation_of(evaluate_world_matrix(
                  stage->GetPrimAtPath(pxr::SdfPath("/Matrix")), pxr::UsdTimeCode(5.0), false)),
              float3(0, 8, 0));
}

TEST_F(usd_eval_xform, value_clip_xform_resolves_through_clips)
{
  const std::string path = blender::tests::flags_test_asset_dir() +
                           "/usd/usd_eval_value_clip.usda";
  pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(path);
  ASSERT_TRUE(stage);
  const pxr::UsdPrim prim = stage->GetPrimAtPath(pxr::SdfPath("/Root"));
  ASSERT_TRUE(prim);

  expect_near(translation_of(evaluate_world_matrix(prim, pxr::UsdTimeCode(1.0), false)),
              float3(1, 0, 0));
  expect_near(translation_of(evaluate_world_matrix(prim, pxr::UsdTimeCode(2.5), false)),
              float3(2.5f, 0, 0));
  expect_near(translation_of(evaluate_world_matrix(prim, pxr::UsdTimeCode(3.0), false)),
              float3(3, 0, 0));
  EXPECT_NE(classify_mesh_animation(prim) & PRIM_ANIMATION_XFORM, 0);
}

TEST_F(usd_eval_animation, classifies_static_xform_deform_and_topology_prims)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();

  define_mesh(stage, "/Static");
  EXPECT_EQ(classify_mesh_animation(stage->GetPrimAtPath(pxr::SdfPath("/Static"))),
            PRIM_ANIMATION_STATIC);

  /* Animation on an ancestor counts as transform animation. */
  pxr::UsdGeomXform xf = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Xf"));
  pxr::UsdGeomXformOp op = xf.AddTranslateOp();
  op.Set(pxr::GfVec3d(0, 0, 0), pxr::UsdTimeCode(1.0));
  op.Set(pxr::GfVec3d(1, 0, 0), pxr::UsdTimeCode(2.0));
  define_mesh(stage, "/Xf/Mesh");
  EXPECT_EQ(classify_mesh_animation(stage->GetPrimAtPath(pxr::SdfPath("/Xf/Mesh"))),
            PRIM_ANIMATION_XFORM);

  /* Moving points with fixed topology. */
  pxr::UsdGeomMesh deform = define_mesh(stage, "/Deform");
  deform.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}},
                             pxr::UsdTimeCode(1.0));
  deform.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}},
                             pxr::UsdTimeCode(2.0));
  EXPECT_EQ(classify_mesh_animation(stage->GetPrimAtPath(pxr::SdfPath("/Deform"))),
            PRIM_ANIMATION_POINTS);

  /* Animated face indices. */
  pxr::UsdGeomMesh topo = define_mesh(stage, "/Topology");
  topo.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray{0, 1, 2, 3}, pxr::UsdTimeCode(1.0));
  topo.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray{3, 2, 1, 0}, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(classify_mesh_animation(stage->GetPrimAtPath(pxr::SdfPath("/Topology"))),
            PRIM_ANIMATION_TOPOLOGY);

  /* Animated primvar and visibility. */
  pxr::UsdGeomMesh pv = define_mesh(stage, "/Primvar");
  pxr::UsdGeomPrimvar color = pxr::UsdGeomPrimvarsAPI(pv).CreatePrimvar(
      pxr::TfToken("displayColor"), pxr::SdfValueTypeNames->Color3fArray);
  color.Set(pxr::VtVec3fArray{{1, 0, 0}}, pxr::UsdTimeCode(1.0));
  color.Set(pxr::VtVec3fArray{{0, 1, 0}}, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(classify_mesh_animation(stage->GetPrimAtPath(pxr::SdfPath("/Primvar"))),
            PRIM_ANIMATION_PRIMVARS);

  pxr::UsdGeomMesh vis = define_mesh(stage, "/Visibility");
  vis.GetVisibilityAttr().Set(pxr::UsdGeomTokens->invisible, pxr::UsdTimeCode(1.0));
  vis.GetVisibilityAttr().Set(pxr::UsdGeomTokens->inherited, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(classify_mesh_animation(stage->GetPrimAtPath(pxr::SdfPath("/Visibility"))),
            PRIM_ANIMATION_VISIBILITY);
}

TEST_F(usd_eval_animation, point_count_change_is_topology_animation)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomMesh mesh = define_mesh(stage, "/Mesh");
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}},
                           pxr::UsdTimeCode(1.0));
  mesh.GetPointsAttr().Set(
      pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {2, 2, 0}},
      pxr::UsdTimeCode(2.0));

  const uint8_t flags = classify_mesh_animation(stage->GetPrimAtPath(pxr::SdfPath("/Mesh")));
  EXPECT_NE(flags & PRIM_ANIMATION_POINTS, 0);
  EXPECT_NE(flags & PRIM_ANIMATION_TOPOLOGY, 0);
}

}  // namespace blender::io::usd
