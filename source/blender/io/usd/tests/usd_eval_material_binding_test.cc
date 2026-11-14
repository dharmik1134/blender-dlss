/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd_stage_eval.hh"

#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>

namespace blender::io::usd {

namespace {

struct BindingFixture {
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();

  BindingFixture()
  {
    pxr::UsdShadeMaterial::Define(stage, pxr::SdfPath("/Materials/Red"));
    pxr::UsdShadeMaterial::Define(stage, pxr::SdfPath("/Materials/Green"));
    pxr::UsdShadeMaterial::Define(stage, pxr::SdfPath("/Materials/Blue"));
  }

  pxr::UsdGeomMesh define_mesh(const char *path)
  {
    pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath(path));
    mesh.GetPointsAttr().Set(
        pxr::VtVec3fArray{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {2, 0, 0}, {2, 1, 0}});
    mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray{4, 3, 3, 4});
    mesh.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray{0, 1, 2, 3, 1, 4, 2, 4, 5, 2, 1, 2, 3, 1});
    return mesh;
  }

  void bind_with_api(const pxr::UsdPrim &prim, const char *material)
  {
    pxr::UsdShadeMaterialBindingAPI::Apply(prim).Bind(
        pxr::UsdShadeMaterial(stage->GetPrimAtPath(pxr::SdfPath(material))));
  }

  void add_subset(const pxr::UsdGeomMesh &mesh,
                  const char *name,
                  const char *family,
                  const std::vector<int> &faces,
                  const char *material)
  {
    pxr::UsdGeomSubset subset = pxr::UsdGeomSubset::CreateGeomSubset(
        mesh,
        pxr::TfToken(name),
        pxr::UsdGeomTokens->face,
        pxr::VtIntArray(faces.begin(), faces.end()),
        pxr::TfToken(family));
    bind_with_api(subset.GetPrim(), material);
  }

  FaceMaterialBindings read(const char *path)
  {
    return read_face_material_bindings(
        stage->GetPrimAtPath(pxr::SdfPath(path)), 4, MtlPurpose::All, pxr::UsdTimeCode(0.0));
  }
};

}  // namespace

TEST(usd_eval_material_binding, subsets_map_faces_to_material_paths)
{
  BindingFixture f;
  pxr::UsdGeomMesh mesh = f.define_mesh("/Mesh");
  /* Subsets in two different families. */
  f.add_subset(mesh, "red", "materialBind", {0, 3}, "/Materials/Red");
  f.add_subset(mesh, "green", "other", {1}, "/Materials/Green");
  f.add_subset(mesh, "blue", "materialBind", {2}, "/Materials/Blue");

  const FaceMaterialBindings result = f.read("/Mesh");
  ASSERT_EQ(result.material_paths.size(), 3);
  ASSERT_EQ(result.face_indices.size(), 4);
  EXPECT_EQ(result.material_paths[result.face_indices[0]], "/Materials/Red");
  EXPECT_EQ(result.material_paths[result.face_indices[1]], "/Materials/Green");
  EXPECT_EQ(result.material_paths[result.face_indices[2]], "/Materials/Blue");
  EXPECT_EQ(result.face_indices[3], result.face_indices[0]);
  EXPECT_EQ(result.mesh_level_index, -1);
}

TEST(usd_eval_material_binding, mesh_level_binding_covers_unassigned_faces)
{
  BindingFixture f;
  pxr::UsdGeomMesh mesh = f.define_mesh("/Mesh");
  f.bind_with_api(mesh.GetPrim(), "/Materials/Blue");
  f.add_subset(mesh, "red", "materialBind", {1}, "/Materials/Red");

  const FaceMaterialBindings result = f.read("/Mesh");
  ASSERT_EQ(result.material_paths.size(), 2);
  ASSERT_EQ(result.face_indices.size(), 4);
  EXPECT_EQ(result.material_paths[result.face_indices[1]], "/Materials/Red");
  for (const int face : {0, 2, 3}) {
    EXPECT_EQ(result.material_paths[result.face_indices[face]], "/Materials/Blue");
  }
  EXPECT_EQ(result.material_paths[result.mesh_level_index], "/Materials/Blue");
}

TEST(usd_eval_material_binding, binding_without_applied_api_is_found)
{
  BindingFixture f;
  pxr::UsdGeomMesh mesh = f.define_mesh("/Mesh");
  /* Author the relationship directly, without applying MaterialBindingAPI. */
  mesh.GetPrim()
      .CreateRelationship(pxr::UsdShadeTokens->materialBinding)
      .SetTargets({pxr::SdfPath("/Materials/Green")});
  ASSERT_FALSE(mesh.GetPrim().HasAPI<pxr::UsdShadeMaterialBindingAPI>());

  const FaceMaterialBindings result = f.read("/Mesh");
  ASSERT_EQ(result.material_paths.size(), 1);
  EXPECT_EQ(result.material_paths[0], "/Materials/Green");
  for (const int index : result.face_indices) {
    EXPECT_EQ(index, 0);
  }
}

TEST(usd_eval_material_binding, unbound_mesh_reports_no_material)
{
  BindingFixture f;
  f.define_mesh("/Mesh");

  const FaceMaterialBindings result = f.read("/Mesh");
  EXPECT_TRUE(result.material_paths.is_empty());
  ASSERT_EQ(result.face_indices.size(), 4);
  for (const int index : result.face_indices) {
    EXPECT_EQ(index, -1);
  }
  EXPECT_EQ(result.mesh_level_index, -1);
}

TEST(usd_eval_material_binding, instance_proxy_binding_resolves)
{
  BindingFixture f;
  pxr::UsdGeomMesh proto_mesh = f.define_mesh("/Proto/Mesh");
  f.add_subset(proto_mesh, "red", "materialBind", {0}, "/Materials/Red");
  f.bind_with_api(proto_mesh.GetPrim(), "/Materials/Green");

  pxr::UsdPrim instance = f.stage->DefinePrim(pxr::SdfPath("/Instance"));
  instance.GetReferences().AddInternalReference(pxr::SdfPath("/Proto"));
  instance.SetInstanceable(true);

  const pxr::UsdPrim proxy = f.stage->GetPrimAtPath(pxr::SdfPath("/Instance/Mesh"));
  ASSERT_TRUE(proxy);
  ASSERT_TRUE(proxy.IsInstanceProxy());

  const FaceMaterialBindings result = f.read("/Instance/Mesh");
  ASSERT_EQ(result.face_indices.size(), 4);
  EXPECT_EQ(result.material_paths[result.face_indices[0]], "/Materials/Red");
  EXPECT_EQ(result.material_paths[result.face_indices[1]], "/Materials/Green");
}

}  // namespace blender::io::usd
