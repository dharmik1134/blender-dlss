/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd_stage_eval.hh"

#include "BLI_math_matrix.hh"

#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/references.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>

namespace blender::io::usd {

namespace {

void translate(const pxr::UsdPrim &prim, const double x, const double y, const double z)
{
  pxr::UsdGeomXformable(prim).AddTranslateOp().Set(pxr::GfVec3d(x, y, z));
}

/** Z-up stage with `/Proto/Mesh` and `/Proto` shifted by (0, 0, 1). */
pxr::UsdStageRefPtr make_stage()
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Proto"));
  pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/Proto/Mesh"));
  return stage;
}

pxr::UsdPrim add_instance(const pxr::UsdStageRefPtr &stage,
                          const char *path,
                          const char *target,
                          const bool instanceable = true)
{
  pxr::UsdPrim prim = pxr::UsdGeomXform::Define(stage, pxr::SdfPath(path)).GetPrim();
  prim.GetReferences().AddInternalReference(pxr::SdfPath(target));
  prim.SetInstanceable(instanceable);
  return prim;
}

Vector<SceneGraphInstancedMesh> flatten(const pxr::UsdStageRefPtr &stage)
{
  return flatten_scene_graph_instances(stage->GetPseudoRoot(), pxr::UsdTimeCode(0.0), false);
}

}  // namespace

TEST(usd_eval_instance, instances_share_one_prototype_mesh_with_matrix_per_instance)
{
  pxr::UsdStageRefPtr stage = make_stage();
  translate(add_instance(stage, "/A", "/Proto"), 1, 0, 0);
  translate(add_instance(stage, "/B", "/Proto"), 2, 0, 0);

  const Vector<SceneGraphInstancedMesh> result = flatten(stage);
  ASSERT_EQ(result.size(), 1);
  EXPECT_EQ(result[0].prototype_mesh_path,
            stage->GetPrimAtPath(pxr::SdfPath("/A"))
                .GetPrototype()
                .GetPath()
                .AppendChild(pxr::TfToken("Mesh"))
                .GetString());
  ASSERT_EQ(result[0].matrices.size(), 2);
  EXPECT_NEAR(result[0].matrices[0].location().x, 1.0f, 1e-4f);
  EXPECT_NEAR(result[0].matrices[1].location().x, 2.0f, 1e-4f);
}

TEST(usd_eval_instance, nested_instances_compose_matrices)
{
  pxr::UsdStageRefPtr stage = make_stage();
  translate(stage->GetPrimAtPath(pxr::SdfPath("/Proto/Mesh")), 0, 0, 1);
  /* An abstract outer prototype that holds an instance of /Proto at (0, 10, 0). */
  stage->CreateClassPrim(pxr::SdfPath("/Outer"));
  translate(add_instance(stage, "/Outer/Inner", "/Proto"), 0, 10, 0);
  translate(add_instance(stage, "/Use", "/Outer"), 100, 0, 0);

  const Vector<SceneGraphInstancedMesh> result = flatten(stage);
  ASSERT_EQ(result.size(), 1);
  ASSERT_EQ(result[0].matrices.size(), 1);
  const float3 loc = result[0].matrices[0].location();
  EXPECT_NEAR(loc.x, 100.0f, 1e-4f);
  EXPECT_NEAR(loc.y, 10.0f, 1e-4f);
  EXPECT_NEAR(loc.z, 1.0f, 1e-4f);
  EXPECT_EQ(result[0].proxy_mesh_path, "/Use/Inner/Mesh");
}

TEST(usd_eval_instance, non_instanceable_references_are_not_instances)
{
  pxr::UsdStageRefPtr stage = make_stage();
  add_instance(stage, "/Ref", "/Proto", false);
  translate(add_instance(stage, "/A", "/Proto"), 1, 0, 0);

  const Vector<SceneGraphInstancedMesh> result = flatten(stage);
  ASSERT_EQ(result.size(), 1);
  EXPECT_EQ(result[0].matrices.size(), 1);
  EXPECT_EQ(result[0].proxy_mesh_path, "/A/Mesh");
}

TEST(usd_eval_instance, proxy_mesh_paths_are_recorded_per_instance)
{
  pxr::UsdStageRefPtr stage = make_stage();
  translate(add_instance(stage, "/A", "/Proto"), 1, 0, 0);
  translate(add_instance(stage, "/B", "/Proto"), 2, 0, 0);
  stage->CreateClassPrim(pxr::SdfPath("/Outer"));
  add_instance(stage, "/Outer/Inner", "/Proto");
  translate(add_instance(stage, "/C", "/Outer"), 3, 0, 0);

  const Vector<SceneGraphInstancedMesh> result = flatten(stage);
  ASSERT_EQ(result.size(), 1);
  ASSERT_EQ(result[0].matrices.size(), 3);
  ASSERT_EQ(result[0].proxy_mesh_paths.size(), 3);
  for (const int i : result[0].matrices.index_range()) {
    const std::string &path = result[0].proxy_mesh_paths[i];
    const pxr::UsdPrim proxy = stage->GetPrimAtPath(pxr::SdfPath(path));
    ASSERT_TRUE(proxy) << path;
    EXPECT_TRUE(proxy.IsInstanceProxy()) << path;
    const float x = result[0].matrices[i].location().x;
    if (path == "/A/Mesh") {
      EXPECT_NEAR(x, 1.0f, 1e-4f);
    }
    else if (path == "/B/Mesh") {
      EXPECT_NEAR(x, 2.0f, 1e-4f);
    }
    else {
      EXPECT_EQ(path, "/C/Inner/Mesh");
      EXPECT_NEAR(x, 3.0f, 1e-4f);
    }
  }
  EXPECT_NE(result[0].proxy_mesh_paths[0], result[0].proxy_mesh_paths[1]);
  EXPECT_NE(result[0].proxy_mesh_paths[0], result[0].proxy_mesh_paths[2]);
  EXPECT_NE(result[0].proxy_mesh_paths[1], result[0].proxy_mesh_paths[2]);
  EXPECT_EQ(result[0].proxy_mesh_path, result[0].proxy_mesh_paths[0]);
}

TEST(usd_eval_instance, instance_proxy_path_resolves_material_binding)
{
  pxr::UsdStageRefPtr stage = make_stage();
  const pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage,
                                                                       pxr::SdfPath("/Mat"));
  /* A binding authored on the instance root reaches its proxies, not the prototype's meshes. */
  add_instance(stage, "/Group", "/Proto");
  pxr::UsdShadeMaterialBindingAPI::Apply(stage->GetPrimAtPath(pxr::SdfPath("/Group")))
      .Bind(material);

  const Vector<SceneGraphInstancedMesh> result = flatten(stage);
  ASSERT_EQ(result.size(), 1);
  const pxr::UsdPrim proxy = stage->GetPrimAtPath(pxr::SdfPath(result[0].proxy_mesh_path));
  ASSERT_TRUE(proxy);
  EXPECT_TRUE(proxy.IsInstanceProxy());

  const FaceMaterialBindings bindings = read_face_material_bindings(
      proxy, 0, MtlPurpose::Full, pxr::UsdTimeCode(0.0));
  ASSERT_EQ(bindings.material_paths.size(), 1);
  EXPECT_EQ(bindings.material_paths[0], "/Mat");
  EXPECT_EQ(bindings.mesh_level_index, 0);
}

}  // namespace blender::io::usd
