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
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>

namespace blender::io::usd {

class usd_eval_instancer : public BlendfileLoadingBaseTest {};

namespace {

struct InstancerFixture {
  pxr::UsdStageRefPtr stage;
  pxr::UsdGeomPointInstancer instancer;
};

/** Z-up stage with an instancer at (0, 0, 5) and two prototypes under it. */
InstancerFixture make_instancer(const pxr::VtIntArray &proto_indices,
                                const pxr::VtVec3fArray &positions)
{
  InstancerFixture f;
  f.stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomSetStageUpAxis(f.stage, pxr::UsdGeomTokens->z);
  f.instancer = pxr::UsdGeomPointInstancer::Define(f.stage, pxr::SdfPath("/Inst"));
  pxr::UsdGeomXformable(f.instancer).AddTranslateOp().Set(pxr::GfVec3d(0, 0, 5));
  pxr::UsdGeomXform::Define(f.stage, pxr::SdfPath("/Inst/ProtoA"));
  pxr::UsdGeomXform::Define(f.stage, pxr::SdfPath("/Inst/ProtoB"));
  f.instancer.GetPrototypesRel().AddTarget(pxr::SdfPath("/Inst/ProtoA"));
  f.instancer.GetPrototypesRel().AddTarget(pxr::SdfPath("/Inst/ProtoB"));
  f.instancer.GetProtoIndicesAttr().Set(proto_indices);
  f.instancer.GetPositionsAttr().Set(positions);
  return f;
}

void expect_near(const float3 &a, const float3 &b)
{
  EXPECT_NEAR(a.x, b.x, 1e-4f);
  EXPECT_NEAR(a.y, b.y, 1e-4f);
  EXPECT_NEAR(a.z, b.z, 1e-4f);
}

}  // namespace

TEST_F(usd_eval_instancer, matrices_match_usd_compute_instance_transforms)
{
  InstancerFixture f = make_instancer({0}, {{1, 2, 3}});
  f.instancer.GetScalesAttr().Set(pxr::VtVec3fArray{{2, 2, 2}});
  f.instancer.GetOrientationsAttr().Set(
      pxr::VtQuathArray{pxr::GfQuath(0.70710678f, 0.0f, 0.0f, 0.70710678f)});

  pxr::VtArray<pxr::GfMatrix4d> expected;
  ASSERT_TRUE(
      f.instancer.ComputeInstanceTransformsAtTime(&expected,
                                                  pxr::UsdTimeCode(0.0),
                                                  pxr::UsdTimeCode(0.0),
                                                  pxr::UsdGeomPointInstancer::ExcludeProtoXform,
                                                  pxr::UsdGeomPointInstancer::IgnoreMask));
  ASSERT_EQ(expected.size(), 1u);

  const PointInstancerEvaluation result = evaluate_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false);
  ASSERT_EQ(result.instance_matrices.size(), 2);
  ASSERT_EQ(result.instance_matrices[0].size(), 1);

  /* The instancer sits at (0, 0, 5) in a Z-up stage, so the world matrix is the translation
   * composed with the USD instance transform (row-vector convention). */
  const pxr::GfMatrix4d world = pxr::GfMatrix4d(1.0).SetTranslate(pxr::GfVec3d(0, 0, 5));
  const pxr::GfMatrix4d full = expected[0] * world;
  const float4x4 &m = result.instance_matrices[0][0];
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      EXPECT_NEAR(m[i][j], float(full[i][j]), 1e-4f) << i << "," << j;
    }
  }
}

TEST_F(usd_eval_instancer, groups_instances_by_prototype)
{
  InstancerFixture f = make_instancer({1, 0, 1, 5}, {{1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}});

  const PointInstancerEvaluation result = evaluate_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false);
  ASSERT_EQ(result.prototype_paths.size(), 2);
  EXPECT_EQ(result.prototype_paths[0], "/Inst/ProtoA");
  EXPECT_EQ(result.prototype_paths[1], "/Inst/ProtoB");
  ASSERT_EQ(result.instance_matrices[0].size(), 1);
  ASSERT_EQ(result.instance_matrices[1].size(), 2);
  expect_near(result.instance_matrices[0][0].location(), float3(2, 0, 5));
  expect_near(result.instance_matrices[1][0].location(), float3(1, 0, 5));
  expect_near(result.instance_matrices[1][1].location(), float3(3, 0, 5));
}

TEST_F(usd_eval_instancer, invisible_ids_are_skipped)
{
  InstancerFixture f = make_instancer({0, 0, 0}, {{1, 0, 0}, {2, 0, 0}, {3, 0, 0}});
  f.instancer.GetIdsAttr().Set(pxr::VtInt64Array{10, 11, 12});
  f.instancer.GetInvisibleIdsAttr().Set(pxr::VtInt64Array{11});

  const PointInstancerEvaluation result = evaluate_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false);
  ASSERT_EQ(result.instance_matrices[0].size(), 2);
  expect_near(result.instance_matrices[0][0].location(), float3(1, 0, 5));
  expect_near(result.instance_matrices[0][1].location(), float3(3, 0, 5));
}

TEST_F(usd_eval_instancer, invalid_prototype_is_skipped)
{
  InstancerFixture f = make_instancer({0, 2, 1, -1}, {{1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 0}});
  /* A third prototype whose prim does not exist. */
  f.instancer.GetPrototypesRel().AddTarget(pxr::SdfPath("/Inst/Missing"));

  const PointInstancerEvaluation result = evaluate_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false);
  ASSERT_EQ(result.instance_matrices.size(), 3);
  EXPECT_EQ(result.instance_matrices[0].size(), 1);
  EXPECT_EQ(result.instance_matrices[1].size(), 1);
  EXPECT_EQ(result.instance_matrices[2].size(), 0);
}

TEST_F(usd_eval_instancer, animated_instancer_follows_time_code)
{
  InstancerFixture f = make_instancer({0}, {{0, 0, 0}});
  f.instancer.GetPositionsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}}, pxr::UsdTimeCode(1.0));
  f.instancer.GetPositionsAttr().Set(pxr::VtVec3fArray{{4, 0, 0}}, pxr::UsdTimeCode(5.0));

  const PointInstancerEvaluation at_three = evaluate_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(3.0), false);
  ASSERT_EQ(at_three.instance_matrices[0].size(), 1);
  expect_near(at_three.instance_matrices[0][0].location(), float3(2, 0, 5));
  EXPECT_EQ(at_three.animation, POINT_INSTANCER_POSITIONS);

  const PointInstancerEvaluation at_five = evaluate_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(5.0), false);
  expect_near(at_five.instance_matrices[0][0].location(), float3(4, 0, 5));
}

namespace {

void define_mesh(const pxr::UsdStageRefPtr &stage, const char *path, const pxr::GfVec3d &offset)
{
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath(path));
  mesh.GetPointsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}});
  mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray{3});
  mesh.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray{0, 1, 2});
  pxr::UsdGeomXformable(mesh).AddTranslateOp().Set(offset);
}

const InstancedMesh *find_mesh(const Vector<InstancedMesh> &meshes, const char *path)
{
  for (const InstancedMesh &mesh : meshes) {
    if (mesh.mesh_path == path) {
      return &mesh;
    }
  }
  return nullptr;
}

}  // namespace

TEST_F(usd_eval_instancer, nested_instancers_compose_matrices)
{
  InstancerFixture f = make_instancer({0}, {{1, 0, 0}});
  /* ProtoA (translated by (0, 10, 0)) holds an inner instancer with its own prototype mesh. */
  pxr::UsdGeomXformable(f.stage->GetPrimAtPath(pxr::SdfPath("/Inst/ProtoA")))
      .AddTranslateOp()
      .Set(pxr::GfVec3d(0, 10, 0));
  pxr::UsdGeomPointInstancer inner = pxr::UsdGeomPointInstancer::Define(
      f.stage, pxr::SdfPath("/Inst/ProtoA/Inner"));
  pxr::UsdGeomXform::Define(f.stage, pxr::SdfPath("/Inst/ProtoA/Inner/Leaf"));
  define_mesh(f.stage, "/Inst/ProtoA/Inner/Leaf/Mesh", pxr::GfVec3d(0, 0, 100));
  inner.GetPrototypesRel().AddTarget(pxr::SdfPath("/Inst/ProtoA/Inner/Leaf"));
  inner.GetProtoIndicesAttr().Set(pxr::VtIntArray{0, 0});
  inner.GetPositionsAttr().Set(pxr::VtVec3fArray{{0, 1000, 0}, {0, 2000, 0}});

  const Vector<InstancedMesh> meshes = flatten_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false);
  ASSERT_EQ(meshes.size(), 1);
  EXPECT_EQ(meshes[0].mesh_path, "/Inst/ProtoA/Inner/Leaf/Mesh");
  ASSERT_EQ(meshes[0].matrices.size(), 2);
  /* Instancer (0, 0, 5) + outer position (1, 0, 0) + ProtoA (0, 10, 0) + inner position + mesh
   * (0, 0, 100). */
  expect_near(meshes[0].matrices[0].location(), float3(1, 1010, 105));
  expect_near(meshes[0].matrices[1].location(), float3(1, 2010, 105));
}

TEST_F(usd_eval_instancer, prototype_with_several_meshes_yields_one_entry_per_mesh)
{
  InstancerFixture f = make_instancer({0, 0}, {{1, 0, 0}, {2, 0, 0}});
  define_mesh(f.stage, "/Inst/ProtoA/MeshA", pxr::GfVec3d(0, 10, 0));
  define_mesh(f.stage, "/Inst/ProtoA/MeshB", pxr::GfVec3d(0, 20, 0));

  const Vector<InstancedMesh> meshes = flatten_point_instancer(
      f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false);
  ASSERT_EQ(meshes.size(), 2);
  const InstancedMesh *a = find_mesh(meshes, "/Inst/ProtoA/MeshA");
  const InstancedMesh *b = find_mesh(meshes, "/Inst/ProtoA/MeshB");
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  ASSERT_EQ(a->matrices.size(), 2);
  ASSERT_EQ(b->matrices.size(), 2);
  expect_near(a->matrices[0].location(), float3(1, 10, 5));
  expect_near(a->matrices[1].location(), float3(2, 10, 5));
  expect_near(b->matrices[0].location(), float3(1, 20, 5));
}

TEST_F(usd_eval_instancer, recursive_instancer_terminates_with_no_instances)
{
  InstancerFixture f = make_instancer({0}, {{1, 0, 0}});
  /* The only prototype is the instancer itself, and a second instancer instances the first. */
  f.instancer.GetPrototypesRel().SetTargets(pxr::SdfPathVector{pxr::SdfPath("/Inst")});
  pxr::UsdGeomPointInstancer other = pxr::UsdGeomPointInstancer::Define(f.stage,
                                                                        pxr::SdfPath("/Other"));
  other.GetPrototypesRel().AddTarget(pxr::SdfPath("/Inst"));
  other.GetProtoIndicesAttr().Set(pxr::VtIntArray{0});
  other.GetPositionsAttr().Set(pxr::VtVec3fArray{{0, 0, 0}});

  EXPECT_EQ(flatten_point_instancer(f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false).size(),
            0);
  EXPECT_EQ(flatten_point_instancer(other.GetPrim(), pxr::UsdTimeCode(0.0), false).size(), 0);
}

TEST_F(usd_eval_instancer, non_mesh_prototype_yields_nothing)
{
  InstancerFixture f = make_instancer({0, 1}, {{1, 0, 0}, {2, 0, 0}});
  EXPECT_EQ(flatten_point_instancer(f.instancer.GetPrim(), pxr::UsdTimeCode(0.0), false).size(),
            0);
}

}  // namespace blender::io::usd
