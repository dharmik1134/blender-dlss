/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"
#include "tests/blendfile_loading_base_test.h"

#include "usd.hh"
#include "usd_stage_eval.hh"

#include "intern/usd_reader_geom.hh"
#include "intern/usd_reader_stage.hh"

#include "BKE_attribute.hh"
#include "BKE_lib_id.hh"
#include "BKE_mesh.hh"

#include "BLI_math_vector.hh"

#include "DNA_mesh_types.h"

#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>

namespace blender::io::usd {

/** Initializes the ID types needed to allocate standalone meshes. */
class usd_eval_mesh : public BlendfileLoadingBaseTest {};

namespace {

struct MeshFixture {
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  USDImportParams params;
  USDStageReader reader;

  MeshFixture() : reader(stage, params) {}

  pxr::UsdGeomMesh define(const char *path,
                          const std::vector<pxr::GfVec3f> &points,
                          const std::vector<int> &counts,
                          const std::vector<int> &indices)
  {
    pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath(path));
    mesh.GetPointsAttr().Set(pxr::VtVec3fArray(points.begin(), points.end()));
    mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray(counts.begin(), counts.end()));
    mesh.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray(indices.begin(), indices.end()));
    return mesh;
  }

  Mesh *read(const char *path, const double time = 0.0)
  {
    return read_mesh_at_time(reader, path, time);
  }
};

/** Unit quad in the XY plane. */
const std::vector<pxr::GfVec3f> quad_points = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};

}  // namespace

TEST_F(usd_eval_mesh, reads_points_and_ngon_faces_into_standalone_mesh)
{
  MeshFixture f;
  /* A pentagon and a triangle sharing an edge. */
  f.define("/Mesh",
           {{0, 0, 0}, {2, 0, 0}, {3, 1, 0}, {1, 2, 0}, {-1, 1, 0}, {1, -1, 0}},
           {5, 3},
           {0, 1, 2, 3, 4, 0, 5, 1});

  Mesh *mesh = f.read("/Mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_EQ(mesh->verts_num, 6);
  ASSERT_EQ(mesh->faces_num, 2);
  EXPECT_EQ(mesh->corners_num, 8);
  EXPECT_EQ(mesh->face_offsets()[1], 5);
  EXPECT_EQ(mesh->vert_positions()[2], float3(3, 1, 0));
  EXPECT_EQ(mesh->corner_verts()[3], 3);
  EXPECT_EQ(mesh->corner_verts()[6], 5);
  BKE_id_free(nullptr, mesh);

  EXPECT_EQ(f.read("/Missing"), nullptr);
}

TEST_F(usd_eval_mesh, left_handed_orientation_flips_winding)
{
  MeshFixture f;
  pxr::UsdGeomMesh mesh_prim = f.define("/Mesh", quad_points, {4}, {0, 1, 2, 3});
  mesh_prim.GetOrientationAttr().Set(pxr::UsdGeomTokens->leftHanded);

  Mesh *mesh = f.read("/Mesh");
  ASSERT_NE(mesh, nullptr);
  ASSERT_EQ(mesh->corners_num, 4);
  EXPECT_EQ(mesh->corner_verts()[0], 3);
  EXPECT_EQ(mesh->corner_verts()[1], 2);
  EXPECT_EQ(mesh->corner_verts()[2], 1);
  EXPECT_EQ(mesh->corner_verts()[3], 0);
  BKE_id_free(nullptr, mesh);
}

TEST_F(usd_eval_mesh, face_varying_vertex_and_uniform_normals_are_applied)
{
  MeshFixture f;
  const std::vector<int> counts = {3, 3};
  const std::vector<int> indices = {0, 1, 2, 0, 2, 3};

  auto set_normals = [](pxr::UsdGeomMesh mesh, const pxr::TfToken &interp, const auto &normals) {
    mesh.GetNormalsAttr().Set(pxr::VtVec3fArray(normals.begin(), normals.end()));
    mesh.SetNormalsInterpolation(interp);
  };

  /* Face varying: one distinct normal per corner. */
  const std::vector<pxr::GfVec3f> corner_normals = {
      {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {-1, 0, 0}, {0, -1, 0}, {0, 0, -1}};
  set_normals(f.define("/FaceVarying", quad_points, counts, indices),
              pxr::UsdGeomTokens->faceVarying,
              corner_normals);
  Mesh *mesh = f.read("/FaceVarying");
  ASSERT_NE(mesh, nullptr);
  ASSERT_EQ(mesh->corners_num, 6);
  for (const int i : IndexRange(6)) {
    const float3 expected(corner_normals[i][0], corner_normals[i][1], corner_normals[i][2]);
    EXPECT_NEAR(math::dot(mesh->corner_normals()[i], expected), 1.0f, 1e-4f) << i;
  }
  BKE_id_free(nullptr, mesh);

  /* Vertex: the normal of a vertex is shared by all corners using it. */
  const std::vector<pxr::GfVec3f> vertex_normals = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, -1}};
  set_normals(f.define("/Vertex", quad_points, counts, indices),
              pxr::UsdGeomTokens->vertex,
              vertex_normals);
  mesh = f.read("/Vertex");
  ASSERT_NE(mesh, nullptr);
  for (const int i : IndexRange(6)) {
    const int v = mesh->corner_verts()[i];
    const float3 expected(vertex_normals[v][0], vertex_normals[v][1], vertex_normals[v][2]);
    EXPECT_NEAR(math::dot(mesh->corner_normals()[i], expected), 1.0f, 1e-4f) << i;
  }
  BKE_id_free(nullptr, mesh);

  /* Uniform: one normal per face. */
  const std::vector<pxr::GfVec3f> face_normals = {{1, 0, 0}, {0, -1, 0}};
  set_normals(f.define("/Uniform", quad_points, counts, indices),
              pxr::UsdGeomTokens->uniform,
              face_normals);
  mesh = f.read("/Uniform");
  ASSERT_NE(mesh, nullptr);
  for (const int i : IndexRange(6)) {
    const pxr::GfVec3f &n = face_normals[i / 3];
    EXPECT_NEAR(math::dot(mesh->corner_normals()[i], float3(n[0], n[1], n[2])), 1.0f, 1e-4f) << i;
  }
  BKE_id_free(nullptr, mesh);
}

TEST_F(usd_eval_mesh, uv_interpolation_modes_vertex_varying_facevarying_uniform_constant)
{
  MeshFixture f;
  pxr::UsdGeomMesh mesh_prim = f.define("/Mesh", quad_points, {3, 3}, {0, 1, 2, 0, 2, 3});
  pxr::UsdGeomPrimvarsAPI api(mesh_prim);

  auto add_uv = [&](const char *name, const pxr::TfToken &interp, const int count) {
    pxr::VtVec2fArray uvs;
    for (const int i : IndexRange(count)) {
      uvs.push_back(pxr::GfVec2f(0.1f * float(i + 1), 0.5f));
    }
    pxr::UsdGeomPrimvar pv = api.CreatePrimvar(
        pxr::TfToken(name), pxr::SdfValueTypeNames->TexCoord2fArray, interp);
    pv.Set(uvs);
  };
  add_uv("uv_vertex", pxr::UsdGeomTokens->vertex, 4);
  add_uv("uv_varying", pxr::UsdGeomTokens->varying, 4);
  add_uv("uv_facevarying", pxr::UsdGeomTokens->faceVarying, 6);
  add_uv("uv_uniform", pxr::UsdGeomTokens->uniform, 2);
  add_uv("uv_constant", pxr::UsdGeomTokens->constant, 1);

  Mesh *mesh = f.read("/Mesh");
  ASSERT_NE(mesh, nullptr);
  const bke::AttributeAccessor attributes = mesh->attributes();

  /* Vertex and varying values are expanded to corners by vertex index. */
  for (const char *name : {"uv_vertex", "uv_varying"}) {
    const VArraySpan<float2> uv = *attributes.lookup<float2>(name, bke::AttrDomain::Corner);
    ASSERT_EQ(uv.size(), 6) << name;
    for (const int i : IndexRange(6)) {
      EXPECT_NEAR(uv[i].x, 0.1f * float(mesh->corner_verts()[i] + 1), 1e-5f) << name << i;
    }
  }
  /* Face varying values are used per corner. */
  const VArraySpan<float2> uv_fv = *attributes.lookup<float2>("uv_facevarying",
                                                              bke::AttrDomain::Corner);
  ASSERT_EQ(uv_fv.size(), 6);
  for (const int i : IndexRange(6)) {
    EXPECT_NEAR(uv_fv[i].x, 0.1f * float(i + 1), 1e-5f) << i;
  }

  /* Uniform and constant values are not UV maps. */
  const auto uniform_meta = attributes.lookup_meta_data("uv_uniform");
  const auto constant_meta = attributes.lookup_meta_data("uv_constant");
  EXPECT_TRUE(!uniform_meta || uniform_meta->domain != bke::AttrDomain::Corner);
  EXPECT_TRUE(!constant_meta || constant_meta->domain != bke::AttrDomain::Corner);
  BKE_id_free(nullptr, mesh);
}

TEST_F(usd_eval_mesh, malformed_faces_are_dropped_and_valid_faces_kept)
{
  MeshFixture f;
  /* Triangle, two-vertex face, triangle, triangle with a missing point, triangle. */
  f.define("/Mesh",
           quad_points,
           {3, 2, 3, 3, 3},
           {0, 1, 2, /**/ 0, 1, /**/ 0, 2, 3, /**/ 1, 2, 99, /**/ 3, 2, 1});

  Mesh *mesh = f.read("/Mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_EQ(mesh->verts_num, 4);
  ASSERT_EQ(mesh->faces_num, 3);
  const OffsetIndices faces = mesh->faces();
  const Span<int> corner_verts = mesh->corner_verts();
  EXPECT_EQ_ARRAY(corner_verts.slice(faces[0]).data(), (int[]){0, 1, 2}, 3);
  EXPECT_EQ_ARRAY(corner_verts.slice(faces[1]).data(), (int[]){0, 2, 3}, 3);
  EXPECT_EQ_ARRAY(corner_verts.slice(faces[2]).data(), (int[]){3, 2, 1}, 3);
  BKE_id_free(nullptr, mesh);
}

TEST_F(usd_eval_mesh, time_sampled_points_follow_time_code)
{
  MeshFixture f;
  pxr::UsdGeomMesh mesh_prim = f.define("/Mesh", quad_points, {4}, {0, 1, 2, 3});
  std::vector<pxr::GfVec3f> moved = quad_points;
  for (pxr::GfVec3f &p : moved) {
    p[2] = 5.0f;
  }
  mesh_prim.GetPointsAttr().Set(pxr::VtVec3fArray(quad_points.begin(), quad_points.end()),
                                pxr::UsdTimeCode(1.0));
  mesh_prim.GetPointsAttr().Set(pxr::VtVec3fArray(moved.begin(), moved.end()),
                                pxr::UsdTimeCode(11.0));

  Mesh *at_start = f.read("/Mesh", 1.0);
  Mesh *at_mid = f.read("/Mesh", 6.0);
  Mesh *at_end = f.read("/Mesh", 11.0);
  ASSERT_NE(at_start, nullptr);
  ASSERT_NE(at_mid, nullptr);
  ASSERT_NE(at_end, nullptr);
  EXPECT_NEAR(at_start->vert_positions()[0].z, 0.0f, 1e-5f);
  EXPECT_NEAR(at_mid->vert_positions()[0].z, 2.5f, 1e-5f);
  EXPECT_NEAR(at_end->vert_positions()[0].z, 5.0f, 1e-5f);
  BKE_id_free(nullptr, at_start);
  BKE_id_free(nullptr, at_mid);
  BKE_id_free(nullptr, at_end);
}

TEST_F(usd_eval_mesh, topology_changed_detects_point_and_face_count_changes)
{
  MeshFixture f;
  pxr::UsdGeomMesh mesh_prim = f.define("/Mesh", quad_points, {4}, {0, 1, 2, 3});
  Mesh *mesh = f.read("/Mesh");
  ASSERT_NE(mesh, nullptr);

  USDPrimReader *prim_reader = f.reader.create_reader_for_cache(mesh_prim.GetPrim());
  USDGeomReader *geom_reader = dynamic_cast<USDGeomReader *>(prim_reader);
  ASSERT_NE(geom_reader, nullptr);

  EXPECT_FALSE(geom_reader->topology_changed(mesh, pxr::UsdTimeCode(0.0)));

  /* A time sample with more points. */
  std::vector<pxr::GfVec3f> more_points = quad_points;
  more_points.push_back({2, 2, 0});
  mesh_prim.GetPointsAttr().Set(pxr::VtVec3fArray(more_points.begin(), more_points.end()),
                                pxr::UsdTimeCode(2.0));
  EXPECT_TRUE(geom_reader->topology_changed(mesh, pxr::UsdTimeCode(2.0)));

  /* A time sample with a different face count. */
  mesh_prim.GetFaceVertexCountsAttr().Set(pxr::VtIntArray({3, 3}), pxr::UsdTimeCode(3.0));
  mesh_prim.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray({0, 1, 2, 0, 2, 3}),
                                           pxr::UsdTimeCode(3.0));
  mesh_prim.GetPointsAttr().Set(pxr::VtVec3fArray(quad_points.begin(), quad_points.end()),
                                pxr::UsdTimeCode(3.0));
  EXPECT_TRUE(geom_reader->topology_changed(mesh, pxr::UsdTimeCode(3.0)));

  delete prim_reader;
  BKE_id_free(nullptr, mesh);
}

}  // namespace blender::io::usd
