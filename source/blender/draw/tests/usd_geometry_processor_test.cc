/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "testing/testing.h"
#include "tests/blendfile_loading_base_test.h"

#include <cmath>
#include <cstdio>
#include <string>

#include "draw_testing.hh"

#include "BLI_fileops.hh"
#include "BLI_listbase.hh"
#include "BLI_math_vector.hh"
#include "BLI_path_utils.hh"
#include "BLI_string.hh"
#include "BLI_tempfile.hh"

#include "BKE_collection.hh"
#include "BKE_global.hh"
#include "BKE_idprop.hh"
#include "BKE_idtype.hh"
#include "BKE_lib_id.hh"
#include "BKE_main.hh"
#include "BKE_object.hh"
#include "BKE_object_types.hh"
#include "BKE_scene.hh"

#include "DNA_cachefile_types.h"
#include "DNA_collection_types.h"
#include "DNA_layer_types.h"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"
#include "DNA_usd_types.h"

#include "MEM_guardedalloc.h"

#include "engines/usd_direct/usd_direct_draw.hh"
#include "engines/usd_direct/usd_direct_system.hh"
#include "engines/usd_direct/usd_geometry_processor.hh"
#include "engines/usd_direct/usd_material_converter.hh"
#include "engines/usd_direct/usd_resource_cache.hh"
#include "engines/usd_direct/usd_stage_reader.hh"
#include "engines/usd_direct/usd_stage_static_cache.hh"

#include "usd_direct_test_utils.hh"

#include "GPU_index_buffer.hh"
#include "GPU_vertex_buffer.hh"
#include "GPU_vertex_format.hh"

#if defined(WITH_USD)
#  include <pxr/base/gf/matrix4d.h>
#  include <pxr/base/gf/quatf.h>
#  include <pxr/base/gf/quath.h>
#  include <pxr/base/gf/vec3d.h>
#  include <pxr/base/gf/vec3f.h>
#  include <pxr/base/gf/vec3h.h>
#  include <pxr/base/tf/token.h>
#  include <pxr/base/vt/array.h>
#  include <pxr/base/vt/value.h>
#  include <pxr/usd/sdf/layer.h>
#  include <pxr/usd/sdf/path.h>
#  include <pxr/usd/usd/primRange.h>
#  include <pxr/usd/usd/stage.h>
#  include <pxr/usd/usdGeom/basisCurves.h>
#  include <pxr/usd/usdGeom/imageable.h>
#  include <pxr/usd/usdGeom/mesh.h>
#  include <pxr/usd/usdGeom/metrics.h>
#  include <pxr/usd/usdGeom/pointInstancer.h>
#  include <pxr/usd/usdGeom/primvarsAPI.h>
#  include <pxr/usd/usdGeom/subset.h>
#  include <pxr/usd/usdGeom/xform.h>
#  include <pxr/usd/usdGeom/xformCache.h>
#  include <pxr/usd/usdGeom/xformOp.h>
#  include <pxr/usd/usdGeom/xformable.h>
#  include <pxr/usd/usdShade/material.h>
#  include <pxr/usd/usdShade/materialBindingAPI.h>
#  include <pxr/usd/usdShade/shader.h>
#  include <pxr/usd/usdSkel/animation.h>
#  include <pxr/usd/usdSkel/bindingAPI.h>
#  include <pxr/usd/usdSkel/blendShape.h>
#  include <pxr/usd/usdSkel/root.h>
#  include <pxr/usd/usdSkel/skeleton.h>
#endif

namespace blender::draw::usd_direct {

/**
 * Release the process-wide stage caches a #USDStageReader fills (cached stages, their pins and the
 * per-stage static data) when a test that drives the reader directly ends, so nothing it loaded
 * outlives the test.
 */
struct UsdStageCacheGuard {
  UsdStageCacheGuard() = default;
  UsdStageCacheGuard(const UsdStageCacheGuard &) = delete;
  UsdStageCacheGuard &operator=(const UsdStageCacheGuard &) = delete;
  ~UsdStageCacheGuard()
  {
    usd_stage_cache_clear();
  }
};

/* prim-hierarchy.usda ships in the repository (tests/files/usd/compare) and contains three
 * mesh prims, so the stage tests run in CI instead of skipping. */
static std::string test_usd_stage_path()
{
  return blender::tests::flags_test_asset_dir() + "/usd/compare/prim-hierarchy.usda";
}

static std::string test_usd_motion_blur_stage_path()
{
  return blender::tests::flags_test_asset_dir() + "/usd/usd_direct_motion_blur.usda";
}

static std::string test_usd_direct_animation_fixture_path(const char *filename)
{
  return blender::tests::flags_test_asset_dir() + "/usd/usd_direct_animation/" + filename;
}

/* A scene whose background Collection (not linked into the scene, no Empty instancing it) points
 * at \a stage_path. */
struct SceneCollectionFixture {
  Main *bmain = nullptr;
  bool owns_main = false;
  Scene *scene = nullptr;
  Collection *collection = nullptr;
  CollectionImport *importer = nullptr;

  explicit SceneCollectionFixture(const std::string &stage_path,
                                  const int frame = 1,
                                  const char *prim_path = "/World")
  {
    owns_main = G_MAIN == nullptr;
    bmain = BKE_main_new();
    if (owns_main) {
      G_MAIN = bmain;
    }
    BKE_idtype_init();

    scene = MEM_new<Scene>(__func__);
    scene->r.cfra = frame;
    scene->r.frs_sec = 24;
    scene->r.frs_sec_base = 1.0f;
    scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
    collection = BKE_id_new<Collection>(bmain, "UsdBackground");
    importer = BKE_collection_importer_add(collection, "IO_FH_usd");
    IDP_AddToGroup(importer->import_properties,
                   IDP_NewStringMaxSize(stage_path.c_str(), 1024, "filepath"));
    IDP_AddToGroup(importer->import_properties,
                   IDP_NewStringMaxSize(prim_path, 1024, "prim_path_mask"));
    importer->flag &= ~IO_HANDLER_USD_AUTO_UPDATE;
    scene->usd_background_collection = collection;
  }

  void set_stage_filepath(const std::string &stage_path)
  {
    IDP_AssignString(IDP_GetPropertyFromGroup(importer->import_properties, "filepath"),
                     stage_path.c_str());
  }

  ~SceneCollectionFixture()
  {
    MEM_delete(scene);
    if (owns_main) {
      G_MAIN = nullptr;
    }
    BKE_main_free(bmain);
  }
};

/* Synchronously load the scene's background Collection as its job would and return the draw
 * instances of its first record. */
static Span<DrawInstance> source_instances(USDDirectDraw &direct_draw, Scene *scene)
{
  return direct_draw.debug_reload_source(scene, USDSourceKey{scene->usd_background_collection});
}

#if defined(WITH_USD)

static std::string usd_direct_temp_stage_path(const char *filename)
{
  char temp_dir[FILE_MAX];
  BLI_temp_directory_path_get(temp_dir);

  const std::string test_dir = std::string(temp_dir) + SEP_STR +
                               "usd_direct_viewport_material_test";
  BLI_dir_create_recursive(test_dir.c_str());
  return test_dir + SEP_STR + filename;
}

static pxr::UsdStageRefPtr create_z_up_test_stage(const std::string &stage_path)
{
  /* Tests reuse a handful of shared temp filenames within a single binary run. The
   * process-wide USD Direct stage cache and pxr's Sdf layer registry keep a stage's
   * root layer open after the test that created it, which makes UsdStage::CreateNew()
   * return null for the next test that reuses the same path (it would then GTEST_SKIP).
   * Drop the cached stage and reuse-and-clear any still-open layer so creating a fresh
   * empty stage at a shared path is deterministic regardless of test ordering. */
  cache_invalidate_stage(stage_path);
  pxr::UsdStageRefPtr stage;
  if (pxr::SdfLayerRefPtr existing = pxr::SdfLayer::Find(stage_path)) {
    existing->Clear();
    stage = pxr::UsdStage::Open(existing);
  }
  else {
    stage = pxr::UsdStage::CreateNew(stage_path);
  }
  if (stage) {
    pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
    /* Authored explicitly: the USD fallback of 0.01 would scale every fixture. */
    pxr::UsdGeomSetStageMetersPerUnit(stage, 1.0);
  }
  return stage;
}

static std::string create_preview_surface_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("preview_surface_material.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Mesh"));
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(-1.0f, 1.0f, 0.0f));
  mesh.CreatePointsAttr().Set(points);

  pxr::VtArray<int> face_counts;
  face_counts.push_back(3);
  mesh.CreateFaceVertexCountsAttr().Set(face_counts);

  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(2);
  mesh.CreateFaceVertexIndicesAttr().Set(face_indices);

  pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage,
                                                                 pxr::SdfPath("/World/Material"));
  pxr::UsdShadeShader shader = pxr::UsdShadeShader::Define(
      stage, pxr::SdfPath("/World/Material/PreviewSurface"));
  shader.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPreviewSurface")));
  shader.CreateInput(pxr::TfToken("diffuseColor"), pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.18f, 0.36f, 0.72f));
  shader.CreateInput(pxr::TfToken("opacity"), pxr::SdfValueTypeNames->Float).Set(0.42f);
  shader.CreateOutput(pxr::TfToken("surface"), pxr::SdfValueTypeNames->Token);
  material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), pxr::TfToken("surface"));
  pxr::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_material_subset_range_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("material_subset_ranges.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  auto define_material = [&](const pxr::SdfPath &path, const pxr::GfVec3f &color) {
    pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage, path);
    pxr::UsdShadeShader shader = pxr::UsdShadeShader::Define(
        stage, path.AppendChild(pxr::TfToken("PreviewSurface")));
    shader.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPreviewSurface")));
    shader.CreateInput(pxr::TfToken("diffuseColor"), pxr::SdfValueTypeNames->Color3f).Set(color);
    shader.CreateOutput(pxr::TfToken("surface"), pxr::SdfValueTypeNames->Token);
    material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(),
                                                   pxr::TfToken("surface"));
    return material;
  };

  pxr::UsdShadeMaterial red = define_material(pxr::SdfPath("/World/Red"),
                                              pxr::GfVec3f(0.9f, 0.1f, 0.1f));
  pxr::UsdShadeMaterial blue = define_material(pxr::SdfPath("/World/Blue"),
                                               pxr::GfVec3f(0.1f, 0.1f, 0.9f));

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Mesh"));
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, 1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(2.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(2.0f, 1.0f, 0.0f));
  mesh.CreatePointsAttr().Set(points);
  pxr::VtArray<int> counts;
  counts.push_back(4);
  counts.push_back(4);
  mesh.CreateFaceVertexCountsAttr().Set(counts);
  pxr::VtArray<int> indices;
  indices.push_back(0);
  indices.push_back(1);
  indices.push_back(2);
  indices.push_back(3);
  indices.push_back(1);
  indices.push_back(4);
  indices.push_back(5);
  indices.push_back(2);
  mesh.CreateFaceVertexIndicesAttr().Set(indices);

  pxr::UsdGeomSubset red_subset = pxr::UsdGeomSubset::Define(stage,
                                                             pxr::SdfPath("/World/Mesh/RedFaces"));
  red_subset.CreateElementTypeAttr().Set(pxr::UsdGeomTokens->face);
  pxr::VtArray<int> red_faces;
  red_faces.push_back(0);
  red_subset.CreateIndicesAttr().Set(red_faces);
  pxr::UsdShadeMaterialBindingAPI::Apply(red_subset.GetPrim()).Bind(red);

  pxr::UsdGeomSubset blue_subset = pxr::UsdGeomSubset::Define(
      stage, pxr::SdfPath("/World/Mesh/BlueFaces"));
  blue_subset.CreateElementTypeAttr().Set(pxr::UsdGeomTokens->face);
  pxr::VtArray<int> blue_faces;
  blue_faces.push_back(1);
  blue_subset.CreateIndicesAttr().Set(blue_faces);
  pxr::UsdShadeMaterialBindingAPI::Apply(blue_subset.GetPrim()).Bind(blue);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_malformed_face_material_subset_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("malformed_face_subsets.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  auto define_material = [&](const pxr::SdfPath &path) {
    pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage, path);
    pxr::UsdShadeShader shader = pxr::UsdShadeShader::Define(
        stage, path.AppendChild(pxr::TfToken("PreviewSurface")));
    shader.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPreviewSurface")));
    shader.CreateOutput(pxr::TfToken("surface"), pxr::SdfValueTypeNames->Token);
    material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(),
                                                   pxr::TfToken("surface"));
    return material;
  };
  pxr::UsdShadeMaterial red = define_material(pxr::SdfPath("/World/Red"));
  pxr::UsdShadeMaterial blue = define_material(pxr::SdfPath("/World/Blue"));

  /* Face 0 repeats a point and is dropped when the mesh is read. */
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Mesh"));
  mesh.CreatePointsAttr().Set(pxr::VtArray<pxr::GfVec3f>{pxr::GfVec3f(0, 0, 0),
                                                         pxr::GfVec3f(1, 0, 0),
                                                         pxr::GfVec3f(1, 1, 0),
                                                         pxr::GfVec3f(0, 1, 0),
                                                         pxr::GfVec3f(2, 0, 0)});
  mesh.CreateFaceVertexCountsAttr().Set(pxr::VtArray<int>{3, 3, 3});
  mesh.CreateFaceVertexIndicesAttr().Set(pxr::VtArray<int>{0, 0, 1, 1, 2, 3, 1, 4, 2});
  pxr::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(red);

  pxr::UsdGeomSubset blue_subset = pxr::UsdGeomSubset::Define(
      stage, pxr::SdfPath("/World/Mesh/BlueFaces"));
  blue_subset.CreateElementTypeAttr().Set(pxr::UsdGeomTokens->face);
  blue_subset.CreateIndicesAttr().Set(pxr::VtArray<int>{1});
  pxr::UsdShadeMaterialBindingAPI::Apply(blue_subset.GetPrim()).Bind(blue);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static float4x4 to_blender_matrix_for_test(const pxr::GfMatrix4d &mat)
{
  float4x4 result;
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      result[i][j] = float(mat[i][j]);
    }
  }
  return result;
}

static void expect_matrix_near(const float4x4 &actual,
                               const pxr::GfMatrix4d &expected,
                               const float epsilon = 0.0001f)
{
  const float4x4 expected_blender = to_blender_matrix_for_test(expected);
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      EXPECT_NEAR(actual[i][j], expected_blender[i][j], epsilon);
    }
  }
}

static pxr::UsdGeomMesh define_triangle_mesh(const pxr::UsdStageRefPtr &stage,
                                             const pxr::SdfPath &path,
                                             const pxr::GfVec3f &display_color)
{
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, path);
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(-0.5f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(0.5f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  mesh.CreatePointsAttr().Set(points);

  pxr::VtArray<int> face_counts;
  face_counts.push_back(3);
  mesh.CreateFaceVertexCountsAttr().Set(face_counts);

  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(2);
  mesh.CreateFaceVertexIndicesAttr().Set(face_indices);

  pxr::VtArray<pxr::GfVec3f> colors;
  colors.push_back(display_color);
  mesh.CreateDisplayColorAttr(pxr::VtValue(colors));
  return mesh;
}

static std::string create_y_up_stage(const char *filename)
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->y);
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Mesh"), pxr::GfVec3f(0.2f, 0.6f, 0.9f));
  pxr::UsdGeomXformable(mesh.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 2.0, 0.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static void expect_y_up_mesh_transform_corrected(const float4x4 &transform)
{
  EXPECT_NEAR(transform.location().x, 0.0f, 0.0001f);
  EXPECT_NEAR(transform.location().y, 0.0f, 0.0001f);
  EXPECT_NEAR(transform.location().z, 2.0f, 0.0001f);
  EXPECT_NEAR(transform.x_axis().x, 1.0f, 0.0001f);
  EXPECT_NEAR(transform.y_axis().z, 1.0f, 0.0001f);
  EXPECT_NEAR(transform.z_axis().y, -1.0f, 0.0001f);
}

static void set_imageable_purpose(const pxr::UsdPrim &prim, const pxr::TfToken &purpose)
{
  pxr::UsdGeomImageable imageable(prim);
  ASSERT_TRUE(imageable);
  imageable.CreatePurposeAttr().Set(purpose);
}

static std::string create_purpose_filter_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("purpose_filter.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  define_triangle_mesh(stage, pxr::SdfPath("/World/DefaultMesh"), pxr::GfVec3f(0.8f, 0.1f, 0.1f));

  pxr::UsdGeomMesh render_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/RenderMesh"), pxr::GfVec3f(0.1f, 0.8f, 0.1f));
  set_imageable_purpose(render_mesh.GetPrim(), pxr::UsdGeomTokens->render);

  pxr::UsdGeomMesh proxy_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/ProxyMesh"), pxr::GfVec3f(0.1f, 0.1f, 0.8f));
  set_imageable_purpose(proxy_mesh.GetPrim(), pxr::UsdGeomTokens->proxy);

  pxr::UsdGeomXform proxy_scope = pxr::UsdGeomXform::Define(stage,
                                                            pxr::SdfPath("/World/ProxyScope"));
  set_imageable_purpose(proxy_scope.GetPrim(), pxr::UsdGeomTokens->proxy);
  define_triangle_mesh(
      stage, pxr::SdfPath("/World/ProxyScope/InheritedProxyMesh"), pxr::GfVec3f(0.3f, 0.3f, 0.9f));

  pxr::UsdGeomMesh guide_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/GuideMesh"), pxr::GfVec3f(0.9f, 0.9f, 0.1f));
  set_imageable_purpose(guide_mesh.GetPrim(), pxr::UsdGeomTokens->guide);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_point_bounds_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("point_bounds.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomXform rotated = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World/Rotated"));
  rotated.AddRotateZOp().Set(45.0f);

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Rotated/Mesh"));
  pxr::VtArray<pxr::GfVec3f> mesh_points;
  mesh_points.push_back(pxr::GfVec3f(-2.0f, -1.0f, 0.0f));
  mesh_points.push_back(pxr::GfVec3f(2.0f, 3.0f, 0.0f));
  mesh_points.push_back(pxr::GfVec3f(0.0f, 1.0f, 4.0f));
  mesh.CreatePointsAttr().Set(mesh_points);
  pxr::VtArray<int> face_counts;
  face_counts.push_back(3);
  mesh.CreateFaceVertexCountsAttr().Set(face_counts);
  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(2);
  mesh.CreateFaceVertexIndicesAttr().Set(face_indices);

  pxr::UsdGeomBasisCurves curve = pxr::UsdGeomBasisCurves::Define(stage,
                                                                  pxr::SdfPath("/World/Curve"));
  pxr::VtArray<pxr::GfVec3f> curve_points;
  curve_points.push_back(pxr::GfVec3f(10.0f, 0.0f, 0.0f));
  curve_points.push_back(pxr::GfVec3f(12.0f, 0.0f, 2.0f));
  curve_points.push_back(pxr::GfVec3f(14.0f, 0.0f, 4.0f));
  curve.CreatePointsAttr().Set(curve_points);
  pxr::VtArray<int> curve_counts;
  curve_counts.push_back(3);
  curve.CreateCurveVertexCountsAttr().Set(curve_counts);
  curve.CreateTypeAttr().Set(pxr::UsdGeomTokens->linear);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_xform_only_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("xform_only.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());
  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_missing_data_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("missing_data.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh no_normals_or_uvs = pxr::UsdGeomMesh::Define(
      stage, pxr::SdfPath("/World/NoNormalsOrUVs"));
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(-1.0f, 1.0f, 0.0f));
  no_normals_or_uvs.CreatePointsAttr().Set(points);

  pxr::VtArray<int> face_counts;
  face_counts.push_back(3);
  no_normals_or_uvs.CreateFaceVertexCountsAttr().Set(face_counts);

  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(2);
  no_normals_or_uvs.CreateFaceVertexIndicesAttr().Set(face_indices);

  pxr::UsdGeomMesh missing_positions = pxr::UsdGeomMesh::Define(
      stage, pxr::SdfPath("/World/MissingPositions"));
  missing_positions.CreateFaceVertexCountsAttr().Set(face_counts);
  missing_positions.CreateFaceVertexIndicesAttr().Set(face_indices);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_parse_error_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("parse_error.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  FILE *file = BLI_fopen(stage_path.c_str(), "w");
  if (file == nullptr) {
    return {};
  }
  fputs("this is not a valid usda layer\n", file);
  fclose(file);
  return stage_path;
}

static bool reader_has_mesh_path(const USDStageReader &reader, const std::string &path)
{
  for (const MeshData &mesh : reader.get_meshes()) {
    if (mesh.prim_path == path) {
      return true;
    }
  }
  return false;
}

static const MeshData *reader_find_mesh_path(const USDStageReader &reader, const std::string &path)
{
  for (const MeshData &mesh : reader.get_meshes()) {
    if (mesh.prim_path == path) {
      return &mesh;
    }
  }
  return nullptr;
}

static const MeshData *reader_find_mesh_material(const USDStageReader &reader,
                                                 const std::string &material_path)
{
  for (const MeshData &mesh : reader.get_meshes()) {
    if (mesh.material_path == material_path) {
      return &mesh;
    }
  }
  return nullptr;
}

static bool draw_instances_have_prim_path(const Span<DrawInstance> instances,
                                          const std::string &path)
{
  for (const DrawInstance &instance : instances) {
    if (instance.geometry_key.prim_path == path) {
      return true;
    }
  }
  return false;
}

static const DrawInstance *draw_instance_find_path(const Span<DrawInstance> instances,
                                                   const std::string &path)
{
  for (const DrawInstance &instance : instances) {
    if (instance.geometry_key.prim_path == path) {
      return &instance;
    }
  }
  return nullptr;
}

static bool string_span_contains(const Span<std::string> values, const std::string &value)
{
  for (const std::string &candidate : values) {
    if (candidate == value) {
      return true;
    }
  }
  return false;
}

static std::string create_animated_topology_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("animated_topology.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Mesh"));
  pxr::UsdGeomXformable mesh_xform(mesh.GetPrim());
  pxr::UsdGeomXformOp translate = mesh_xform.AddTranslateOp();
  translate.Set(pxr::GfVec3d(1.0, 0.0, 0.0), pxr::UsdTimeCode(1.0));
  translate.Set(pxr::GfVec3d(2.0, 0.0, 0.0), pxr::UsdTimeCode(2.0));
  translate.Set(pxr::GfVec3d(3.0, 0.0, 0.0), pxr::UsdTimeCode(3.0));

  pxr::VtArray<pxr::GfVec3f> points_frame_1;
  points_frame_1.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(1.0f, 1.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(-1.0f, 1.0f, 0.0f));
  mesh.CreatePointsAttr().Set(points_frame_1, pxr::UsdTimeCode(1.0));

  pxr::VtArray<pxr::GfVec3f> points_frame_2;
  points_frame_2.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points_frame_2.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points_frame_2.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  mesh.GetPointsAttr().Set(points_frame_2, pxr::UsdTimeCode(2.0));

  pxr::VtArray<pxr::GfVec3f> points_frame_3;
  points_frame_3.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points_frame_3.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points_frame_3.push_back(pxr::GfVec3f(1.0f, 1.0f, 0.0f));
  points_frame_3.push_back(pxr::GfVec3f(-1.0f, 1.0f, 0.0f));
  points_frame_3.push_back(pxr::GfVec3f(0.0f, 1.5f, 0.0f));
  mesh.GetPointsAttr().Set(points_frame_3, pxr::UsdTimeCode(3.0));

  pxr::VtArray<int> counts_frame_1;
  counts_frame_1.push_back(4);
  mesh.CreateFaceVertexCountsAttr().Set(counts_frame_1, pxr::UsdTimeCode(1.0));

  pxr::VtArray<int> indices_frame_1;
  indices_frame_1.push_back(0);
  indices_frame_1.push_back(1);
  indices_frame_1.push_back(2);
  indices_frame_1.push_back(3);
  mesh.CreateFaceVertexIndicesAttr().Set(indices_frame_1, pxr::UsdTimeCode(1.0));

  pxr::VtArray<int> counts_frame_2;
  counts_frame_2.push_back(3);
  mesh.GetFaceVertexCountsAttr().Set(counts_frame_2, pxr::UsdTimeCode(2.0));

  pxr::VtArray<int> indices_frame_2;
  indices_frame_2.push_back(0);
  indices_frame_2.push_back(1);
  indices_frame_2.push_back(2);
  mesh.GetFaceVertexIndicesAttr().Set(indices_frame_2, pxr::UsdTimeCode(2.0));

  pxr::VtArray<int> counts_frame_3;
  counts_frame_3.push_back(4);
  counts_frame_3.push_back(3);
  mesh.GetFaceVertexCountsAttr().Set(counts_frame_3, pxr::UsdTimeCode(3.0));

  pxr::VtArray<int> indices_frame_3;
  indices_frame_3.push_back(0);
  indices_frame_3.push_back(1);
  indices_frame_3.push_back(2);
  indices_frame_3.push_back(3);
  indices_frame_3.push_back(0);
  indices_frame_3.push_back(3);
  indices_frame_3.push_back(4);
  mesh.GetFaceVertexIndicesAttr().Set(indices_frame_3, pxr::UsdTimeCode(3.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_vertex_count_topology_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("vertex_count_topology.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/VertexCountTopology"), pxr::GfVec3f(0.2f, 0.4f, 0.8f));

  pxr::VtArray<pxr::GfVec3f> points_frame_1;
  points_frame_1.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  mesh.GetPointsAttr().Set(points_frame_1, pxr::UsdTimeCode(1.0));

  pxr::VtArray<pxr::GfVec3f> points_frame_2 = points_frame_1;
  points_frame_2.push_back(pxr::GfVec3f(0.0f, 2.0f, 0.0f));
  mesh.GetPointsAttr().Set(points_frame_2, pxr::UsdTimeCode(2.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_topology_disappearing_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("topology_disappearing.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/VanishingTopology"), pxr::GfVec3f(0.8f, 0.4f, 0.2f));

  pxr::VtArray<pxr::GfVec3f> points_frame_1;
  points_frame_1.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  mesh.GetPointsAttr().Set(points_frame_1, pxr::UsdTimeCode(1.0));

  pxr::VtArray<pxr::GfVec3f> points_frame_2;
  mesh.GetPointsAttr().Set(points_frame_2, pxr::UsdTimeCode(2.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_constant_topology_points_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("constant_topology_points.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Mesh"), pxr::GfVec3f(0.2f, 0.8f, 0.2f));

  pxr::VtArray<pxr::GfVec3f> points_frame_1;
  points_frame_1.push_back(pxr::GfVec3f(-0.5f, 0.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.5f, 0.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  mesh.GetPointsAttr().Set(points_frame_1, pxr::UsdTimeCode(1.0));

  pxr::VtArray<pxr::GfVec3f> points_frame_2 = points_frame_1;
  points_frame_2[2] = pxr::GfVec3f(0.0f, 2.0f, 0.0f);
  mesh.GetPointsAttr().Set(points_frame_2, pxr::UsdTimeCode(2.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_frame_appearing_material_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("frame_appearing_material.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/LateMesh"));
  pxr::VtArray<pxr::GfVec3f> empty_points;
  mesh.CreatePointsAttr().Set(empty_points, pxr::UsdTimeCode(1.0));

  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(-1.0f, -1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, -1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(-1.0f, 1.0f, 0.0f));
  mesh.GetPointsAttr().Set(points, pxr::UsdTimeCode(2.0));

  pxr::VtArray<int> face_counts;
  face_counts.push_back(3);
  mesh.CreateFaceVertexCountsAttr().Set(face_counts, pxr::UsdTimeCode(1.0));
  mesh.GetFaceVertexCountsAttr().Set(face_counts, pxr::UsdTimeCode(2.0));

  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(2);
  mesh.CreateFaceVertexIndicesAttr().Set(face_indices, pxr::UsdTimeCode(1.0));
  mesh.GetFaceVertexIndicesAttr().Set(face_indices, pxr::UsdTimeCode(2.0));

  pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage,
                                                                 pxr::SdfPath("/World/Material"));
  pxr::UsdShadeShader shader = pxr::UsdShadeShader::Define(
      stage, pxr::SdfPath("/World/Material/PreviewSurface"));
  shader.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPreviewSurface")));
  shader.CreateInput(pxr::TfToken("diffuseColor"), pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.6f, 0.25f, 0.1f));
  shader.CreateInput(pxr::TfToken("opacity"), pxr::SdfValueTypeNames->Float).Set(0.75f);
  shader.CreateOutput(pxr::TfToken("surface"), pxr::SdfValueTypeNames->Token);
  material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), pxr::TfToken("surface"));
  pxr::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_point_instancer_stage(const char *filename, const bool include_invalid)
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/World/Instancer"));
  pxr::UsdGeomXformable(instancer.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(10.0, 0.0, 0.0));

  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World/Instancer/Prototypes"));

  pxr::UsdGeomMesh proto_a = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Instancer/Prototypes/A"), pxr::GfVec3f(0.9f, 0.1f, 0.2f));
  pxr::UsdGeomXformable(proto_a.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 2.0, 0.0));

  pxr::UsdGeomXform proto_b_root = pxr::UsdGeomXform::Define(
      stage, pxr::SdfPath("/World/Instancer/Prototypes/B"));
  pxr::UsdGeomXformable(proto_b_root.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, -3.0, 0.0));
  pxr::UsdGeomMesh proto_b_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Instancer/Prototypes/B/Mesh"), pxr::GfVec3f(0.1f, 0.8f, 0.3f));
  pxr::UsdGeomXformable(proto_b_mesh.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 0.0, 1.0));

  pxr::SdfPathVector prototype_paths;
  prototype_paths.push_back(proto_a.GetPath());
  prototype_paths.push_back(proto_b_root.GetPath());
  if (include_invalid) {
    pxr::UsdGeomXform empty_proto = pxr::UsdGeomXform::Define(
        stage, pxr::SdfPath("/World/Instancer/Prototypes/Empty"));
    prototype_paths.push_back(empty_proto.GetPath());
  }
  instancer.GetPrototypesRel().SetTargets(prototype_paths);

  pxr::VtArray<int> proto_indices;
  proto_indices.push_back(0);
  proto_indices.push_back(1);
  proto_indices.push_back(0);
  proto_indices.push_back(1);
  if (include_invalid) {
    proto_indices.push_back(2);
    proto_indices.push_back(7);
  }
  instancer.CreateProtoIndicesAttr().Set(proto_indices);

  pxr::VtArray<pxr::GfVec3f> positions;
  positions.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  positions.push_back(pxr::GfVec3f(0.0f, 2.0f, 0.0f));
  positions.push_back(pxr::GfVec3f(3.0f, 0.0f, 0.0f));
  positions.push_back(pxr::GfVec3f(0.0f, 4.0f, 0.0f));
  if (include_invalid) {
    positions.push_back(pxr::GfVec3f(5.0f, 0.0f, 0.0f));
    positions.push_back(pxr::GfVec3f(6.0f, 0.0f, 0.0f));
  }
  instancer.CreatePositionsAttr().Set(positions);

  pxr::VtArray<pxr::GfVec3f> scales;
  pxr::VtArray<pxr::GfQuath> orientations;
  for (int64_t i = 0; i < int64_t(proto_indices.size()); i++) {
    scales.push_back(pxr::GfVec3f(1.0f + float(i) * 0.25f, 1.0f, 1.0f));
    orientations.push_back(i == 1 ?
                               pxr::GfQuath(0.70710677f, pxr::GfVec3h(0.0f, 0.0f, 0.70710677f)) :
                               pxr::GfQuath(1.0f, pxr::GfVec3h(0.0f, 0.0f, 0.0f)));
  }
  instancer.CreateScalesAttr().Set(scales);
  instancer.CreateOrientationsAttr().Set(orientations);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_scene_graph_reference_stage(const char *filename,
                                                      const bool instanceable)
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomXform asset = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Asset"));
  pxr::UsdGeomXformable(asset.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 2.0, 0.0));
  pxr::UsdGeomMesh asset_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/Asset/Mesh"), pxr::GfVec3f(0.2f, 0.4f, 0.9f));
  pxr::UsdGeomXformable(asset_mesh.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 0.0, 3.0));

  pxr::UsdGeomXform instance_a = pxr::UsdGeomXform::Define(stage,
                                                           pxr::SdfPath("/World/InstanceA"));
  instance_a.GetPrim().GetReferences().AddInternalReference(asset.GetPath());
  instance_a.GetPrim().SetInstanceable(instanceable);
  pxr::UsdGeomXformable(instance_a.GetPrim())
      .AddTranslateOp(pxr::UsdGeomXformOp::PrecisionDouble, pxr::TfToken("instance"))
      .Set(pxr::GfVec3d(10.0, 0.0, 0.0));

  pxr::UsdGeomXform instance_b = pxr::UsdGeomXform::Define(stage,
                                                           pxr::SdfPath("/World/InstanceB"));
  instance_b.GetPrim().GetReferences().AddInternalReference(asset.GetPath());
  instance_b.GetPrim().SetInstanceable(instanceable);
  pxr::UsdGeomXformable(instance_b.GetPrim())
      .AddTranslateOp(pxr::UsdGeomXformOp::PrecisionDouble, pxr::TfToken("instance"))
      .Set(pxr::GfVec3d(20.0, 0.0, 0.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static void set_motion_triangle_topology(const pxr::UsdGeomMesh &mesh, const pxr::UsdTimeCode time)
{
  pxr::VtArray<int> face_counts;
  face_counts.push_back(3);
  mesh.GetFaceVertexCountsAttr().Set(face_counts, time);

  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(2);
  mesh.GetFaceVertexIndicesAttr().Set(face_indices, time);
}

static pxr::VtArray<pxr::GfVec3f> motion_triangle_points(const float offset)
{
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(offset + 0.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(offset + 1.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(offset + 0.0f, 1.0f, 0.0f));
  return points;
}

static std::string create_authored_velocity_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("authored_velocity.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Mesh"));
  mesh.CreatePointsAttr().Set(motion_triangle_points(0.0f));
  mesh.CreateFaceVertexCountsAttr();
  mesh.CreateFaceVertexIndicesAttr();
  set_motion_triangle_topology(mesh, pxr::UsdTimeCode::Default());

  pxr::VtArray<pxr::GfVec3f> velocities;
  velocities.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  velocities.push_back(pxr::GfVec3f(0.0f, 2.0f, 0.0f));
  velocities.push_back(pxr::GfVec3f(0.0f, 0.0f, 3.0f));
  mesh.CreateVelocitiesAttr().Set(velocities, pxr::UsdTimeCode(2.0));

  pxr::VtArray<pxr::GfVec3f> accelerations;
  accelerations.push_back(pxr::GfVec3f(0.1f, 0.0f, 0.0f));
  accelerations.push_back(pxr::GfVec3f(0.0f, 0.2f, 0.0f));
  accelerations.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.3f));
  mesh.CreateAccelerationsAttr().Set(accelerations, pxr::UsdTimeCode(2.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_derived_motion_stage(const bool topology_change)
{
  const std::string stage_path = usd_direct_temp_stage_path(
      topology_change ? "derived_motion_topology_change.usda" : "derived_motion.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Mesh"));
  mesh.CreatePointsAttr().Set(motion_triangle_points(0.0f), pxr::UsdTimeCode(1.0));
  mesh.GetPointsAttr().Set(motion_triangle_points(1.0f), pxr::UsdTimeCode(2.0));
  pxr::VtArray<pxr::GfVec3f> next_points = motion_triangle_points(2.0f);
  if (topology_change) {
    next_points.push_back(pxr::GfVec3f(3.0f, 1.0f, 0.0f));
  }
  mesh.GetPointsAttr().Set(next_points, pxr::UsdTimeCode(3.0));

  mesh.CreateFaceVertexCountsAttr();
  mesh.CreateFaceVertexIndicesAttr();
  set_motion_triangle_topology(mesh, pxr::UsdTimeCode(1.0));
  set_motion_triangle_topology(mesh, pxr::UsdTimeCode(2.0));
  if (topology_change) {
    pxr::VtArray<int> face_counts;
    face_counts.push_back(4);
    mesh.GetFaceVertexCountsAttr().Set(face_counts, pxr::UsdTimeCode(3.0));
    pxr::VtArray<int> face_indices;
    face_indices.push_back(0);
    face_indices.push_back(1);
    face_indices.push_back(3);
    face_indices.push_back(2);
    mesh.GetFaceVertexIndicesAttr().Set(face_indices, pxr::UsdTimeCode(3.0));
  }
  else {
    set_motion_triangle_topology(mesh, pxr::UsdTimeCode(3.0));
  }

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_transform_motion_stage(const char *filename, const bool animated)
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Mesh"), pxr::GfVec3f(0.3f, 0.7f, 0.9f));
  pxr::UsdGeomXformOp translate = pxr::UsdGeomXformable(mesh.GetPrim()).AddTranslateOp();
  if (animated) {
    translate.Set(pxr::GfVec3d(1.0, 0.0, 0.0), pxr::UsdTimeCode(1.0));
    translate.Set(pxr::GfVec3d(2.0, 0.0, 0.0), pxr::UsdTimeCode(2.0));
    translate.Set(pxr::GfVec3d(3.0, 0.0, 0.0), pxr::UsdTimeCode(3.0));
  }
  else {
    translate.Set(pxr::GfVec3d(2.0, 0.0, 0.0));
  }

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_time_varying_xform_matrix_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("time_varying_xforms.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh trs_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/TRS"), pxr::GfVec3f(0.8f, 0.2f, 0.2f));
  pxr::UsdGeomXformable trs_xform(trs_mesh.GetPrim());
  pxr::UsdGeomXformOp trs_translate = trs_xform.AddTranslateOp();
  pxr::UsdGeomXformOp trs_rotate = trs_xform.AddRotateXYZOp();
  pxr::UsdGeomXformOp trs_scale = trs_xform.AddScaleOp();
  trs_translate.Set(pxr::GfVec3d(1.0, 0.0, 0.0), pxr::UsdTimeCode(1.0));
  trs_rotate.Set(pxr::GfVec3f(0.0f, 0.0f, 0.0f), pxr::UsdTimeCode(1.0));
  trs_scale.Set(pxr::GfVec3f(1.0f, 1.0f, 1.0f), pxr::UsdTimeCode(1.0));
  trs_translate.Set(pxr::GfVec3d(4.0, 2.0, 1.0), pxr::UsdTimeCode(2.0));
  trs_rotate.Set(pxr::GfVec3f(0.0f, 0.0f, 45.0f), pxr::UsdTimeCode(2.0));
  trs_scale.Set(pxr::GfVec3f(2.0f, 3.0f, 1.5f), pxr::UsdTimeCode(2.0));

  pxr::UsdGeomMesh matrix_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/MatrixOp"), pxr::GfVec3f(0.2f, 0.8f, 0.2f));
  pxr::UsdGeomXformOp matrix_op = pxr::UsdGeomXformable(matrix_mesh.GetPrim()).AddTransformOp();
  pxr::GfMatrix4d matrix_frame_1(1.0);
  matrix_frame_1.SetTranslate(pxr::GfVec3d(0.0, 1.0, 0.0));
  pxr::GfMatrix4d matrix_frame_2(1.0);
  matrix_frame_2[0][0] = 0.0;
  matrix_frame_2[0][1] = 1.5;
  matrix_frame_2[1][0] = -2.0;
  matrix_frame_2[1][1] = 0.0;
  matrix_frame_2[2][2] = 0.5;
  matrix_frame_2[3][0] = 5.0;
  matrix_frame_2[3][1] = -3.0;
  matrix_frame_2[3][2] = 2.0;
  matrix_op.Set(matrix_frame_1, pxr::UsdTimeCode(1.0));
  matrix_op.Set(matrix_frame_2, pxr::UsdTimeCode(2.0));

  pxr::UsdGeomXform instancer_root = pxr::UsdGeomXform::Define(
      stage, pxr::SdfPath("/World/AnimatedInstancerRoot"));
  pxr::UsdGeomXformOp root_translate = instancer_root.AddTranslateOp();
  root_translate.Set(pxr::GfVec3d(0.0, 0.0, 0.0), pxr::UsdTimeCode(1.0));
  root_translate.Set(pxr::GfVec3d(10.0, 0.0, 0.0), pxr::UsdTimeCode(2.0));

  pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/World/AnimatedInstancerRoot/Instancer"));
  pxr::UsdGeomXformable(instancer.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 3.0, 0.0));
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World/AnimatedInstancerRoot/Prototypes"));
  pxr::UsdGeomMesh prototype = define_triangle_mesh(
      stage,
      pxr::SdfPath("/World/AnimatedInstancerRoot/Prototypes/Triangle"),
      pxr::GfVec3f(0.2f, 0.2f, 0.8f));
  pxr::UsdGeomXformable(prototype.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 2.0, 0.0));

  pxr::SdfPathVector prototype_paths;
  prototype_paths.push_back(prototype.GetPath());
  instancer.GetPrototypesRel().SetTargets(prototype_paths);

  pxr::VtArray<int> proto_indices;
  proto_indices.push_back(0);
  proto_indices.push_back(0);
  instancer.CreateProtoIndicesAttr().Set(proto_indices);

  pxr::VtArray<pxr::GfVec3f> positions;
  positions.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  positions.push_back(pxr::GfVec3f(3.0f, 0.0f, 0.0f));
  instancer.CreatePositionsAttr().Set(positions);

  stage->GetRootLayer()->Save();
  return stage_path;
}

/* A single animated mesh split across two material subsets, so the direct path emits two
 * per-material chunked `MeshData` records (`prim_path` carries a `#material...` suffix). Used to
 * verify the transform-only motion sampler's base-prim-path keying attaches motion to every chunk.
 */
static std::string create_multi_material_transform_motion_stage(const char *filename)
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  auto define_material = [&](const pxr::SdfPath &path, const pxr::GfVec3f &color) {
    pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage, path);
    pxr::UsdShadeShader shader = pxr::UsdShadeShader::Define(
        stage, path.AppendChild(pxr::TfToken("PreviewSurface")));
    shader.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPreviewSurface")));
    shader.CreateInput(pxr::TfToken("diffuseColor"), pxr::SdfValueTypeNames->Color3f).Set(color);
    shader.CreateOutput(pxr::TfToken("surface"), pxr::SdfValueTypeNames->Token);
    material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(),
                                                   pxr::TfToken("surface"));
    return material;
  };
  pxr::UsdShadeMaterial red = define_material(pxr::SdfPath("/World/Red"),
                                              pxr::GfVec3f(0.9f, 0.1f, 0.1f));
  pxr::UsdShadeMaterial blue = define_material(pxr::SdfPath("/World/Blue"),
                                               pxr::GfVec3f(0.1f, 0.1f, 0.9f));

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Mesh"));
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, 1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(2.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(2.0f, 1.0f, 0.0f));
  mesh.CreatePointsAttr().Set(points);
  pxr::VtArray<int> counts;
  counts.push_back(4);
  counts.push_back(4);
  mesh.CreateFaceVertexCountsAttr().Set(counts);
  pxr::VtArray<int> indices;
  indices.push_back(0);
  indices.push_back(1);
  indices.push_back(2);
  indices.push_back(3);
  indices.push_back(1);
  indices.push_back(4);
  indices.push_back(5);
  indices.push_back(2);
  mesh.CreateFaceVertexIndicesAttr().Set(indices);

  pxr::UsdGeomXformOp translate = pxr::UsdGeomXformable(mesh.GetPrim()).AddTranslateOp();
  translate.Set(pxr::GfVec3d(1.0, 0.0, 0.0), pxr::UsdTimeCode(1.0));
  translate.Set(pxr::GfVec3d(2.0, 0.0, 0.0), pxr::UsdTimeCode(2.0));
  translate.Set(pxr::GfVec3d(3.0, 0.0, 0.0), pxr::UsdTimeCode(3.0));

  pxr::UsdGeomSubset red_subset = pxr::UsdGeomSubset::Define(stage,
                                                             pxr::SdfPath("/World/Mesh/RedFaces"));
  red_subset.CreateElementTypeAttr().Set(pxr::UsdGeomTokens->face);
  pxr::VtArray<int> red_faces;
  red_faces.push_back(0);
  red_subset.CreateIndicesAttr().Set(red_faces);
  pxr::UsdShadeMaterialBindingAPI::Apply(red_subset.GetPrim()).Bind(red);

  pxr::UsdGeomSubset blue_subset = pxr::UsdGeomSubset::Define(
      stage, pxr::SdfPath("/World/Mesh/BlueFaces"));
  blue_subset.CreateElementTypeAttr().Set(pxr::UsdGeomTokens->face);
  pxr::VtArray<int> blue_faces;
  blue_faces.push_back(1);
  blue_subset.CreateIndicesAttr().Set(blue_faces);
  pxr::UsdShadeMaterialBindingAPI::Apply(blue_subset.GetPrim()).Bind(blue);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_point_instancer_transform_motion_stage(
    const char *filename = "instancer_transform_motion.usda")
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/World/Instancer"));
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World/Instancer/Prototypes"));
  pxr::UsdGeomMesh prototype = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Instancer/Prototypes/Triangle"), pxr::GfVec3f(0.8f, 0.5f, 0.2f));

  pxr::SdfPathVector prototype_paths;
  prototype_paths.push_back(prototype.GetPath());
  instancer.GetPrototypesRel().SetTargets(prototype_paths);

  pxr::VtArray<int> proto_indices;
  proto_indices.push_back(0);
  proto_indices.push_back(0);
  instancer.CreateProtoIndicesAttr().Set(proto_indices);

  pxr::UsdAttribute positions_attr = instancer.CreatePositionsAttr();
  auto set_positions = [&](const double frame, const float offset) {
    pxr::VtArray<pxr::GfVec3f> positions;
    positions.push_back(pxr::GfVec3f(offset, 0.0f, 0.0f));
    positions.push_back(pxr::GfVec3f(offset + 10.0f, 0.0f, 0.0f));
    positions_attr.Set(positions, pxr::UsdTimeCode(frame));
  };
  set_positions(1.0, 1.0f);
  set_positions(2.0, 2.0f);
  set_positions(3.0, 3.0f);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_animation_classification_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("animation_classification.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdSkelRoot world = pxr::UsdSkelRoot::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  define_triangle_mesh(stage, pxr::SdfPath("/World/StaticMesh"), pxr::GfVec3f(0.2f, 0.2f, 0.2f));

  pxr::UsdGeomMesh xform_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/XformAnimated"), pxr::GfVec3f(0.8f, 0.2f, 0.2f));
  pxr::UsdGeomXformOp xform_translate =
      pxr::UsdGeomXformable(xform_mesh.GetPrim()).AddTranslateOp();
  xform_translate.Set(pxr::GfVec3d(0.0, 0.0, 0.0));
  xform_translate.Set(pxr::GfVec3d(1.0, 0.0, 0.0), pxr::UsdTimeCode(1.0));
  xform_translate.Set(pxr::GfVec3d(2.0, 0.0, 0.0), pxr::UsdTimeCode(2.0));

  pxr::UsdGeomMesh points_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/PointsAnimated"), pxr::GfVec3f(0.2f, 0.8f, 0.2f));
  pxr::VtArray<pxr::GfVec3f> points_frame_1;
  points_frame_1.push_back(pxr::GfVec3f(-0.5f, 0.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.5f, 0.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  pxr::VtArray<pxr::GfVec3f> points_frame_2 = points_frame_1;
  points_frame_2[2] = pxr::GfVec3f(0.0f, 2.0f, 0.0f);
  points_mesh.GetPointsAttr().Set(points_frame_1, pxr::UsdTimeCode(1.0));
  points_mesh.GetPointsAttr().Set(points_frame_2, pxr::UsdTimeCode(2.0));

  pxr::UsdGeomMesh topology_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/TopologyAnimated"), pxr::GfVec3f(0.2f, 0.2f, 0.8f));
  pxr::VtArray<int> counts_frame_1;
  counts_frame_1.push_back(3);
  pxr::VtArray<int> indices_frame_1;
  indices_frame_1.push_back(0);
  indices_frame_1.push_back(1);
  indices_frame_1.push_back(2);
  topology_mesh.GetFaceVertexCountsAttr().Set(counts_frame_1, pxr::UsdTimeCode(1.0));
  topology_mesh.GetFaceVertexIndicesAttr().Set(indices_frame_1, pxr::UsdTimeCode(1.0));
  pxr::VtArray<int> counts_frame_2;
  counts_frame_2.push_back(3);
  counts_frame_2.push_back(3);
  pxr::VtArray<int> indices_frame_2;
  indices_frame_2.push_back(0);
  indices_frame_2.push_back(1);
  indices_frame_2.push_back(2);
  indices_frame_2.push_back(0);
  indices_frame_2.push_back(2);
  indices_frame_2.push_back(1);
  topology_mesh.GetFaceVertexCountsAttr().Set(counts_frame_2, pxr::UsdTimeCode(2.0));
  topology_mesh.GetFaceVertexIndicesAttr().Set(indices_frame_2, pxr::UsdTimeCode(2.0));

  pxr::UsdGeomMesh mixed_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/MixedXformPoints"), pxr::GfVec3f(0.8f, 0.8f, 0.2f));
  pxr::UsdGeomXformOp mixed_translate =
      pxr::UsdGeomXformable(mixed_mesh.GetPrim()).AddTranslateOp();
  mixed_translate.Set(pxr::GfVec3d(0.0, 0.0, 0.0));
  mixed_translate.Set(pxr::GfVec3d(0.0, 1.0, 0.0), pxr::UsdTimeCode(1.0));
  mixed_translate.Set(pxr::GfVec3d(0.0, 2.0, 0.0), pxr::UsdTimeCode(2.0));
  mixed_mesh.GetPointsAttr().Set(points_frame_1, pxr::UsdTimeCode(1.0));
  mixed_mesh.GetPointsAttr().Set(points_frame_2, pxr::UsdTimeCode(2.0));

  pxr::UsdSkelSkeleton skeleton = pxr::UsdSkelSkeleton::Define(stage,
                                                               pxr::SdfPath("/World/Skeleton"));
  pxr::VtArray<pxr::TfToken> skel_joints;
  skel_joints.push_back(pxr::TfToken("Root"));
  skeleton.CreateJointsAttr().Set(skel_joints);
  pxr::VtArray<pxr::GfMatrix4d> skel_joint_transforms;
  skel_joint_transforms.push_back(pxr::GfMatrix4d(1.0));
  skeleton.CreateBindTransformsAttr().Set(skel_joint_transforms);
  skeleton.CreateRestTransformsAttr().Set(skel_joint_transforms);
  pxr::UsdGeomMesh skel_mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/SkelBound"), pxr::GfVec3f(0.8f, 0.2f, 0.8f));
  pxr::UsdSkelBindingAPI skel_api = pxr::UsdSkelBindingAPI::Apply(skel_mesh.GetPrim());
  pxr::SdfPathVector skeleton_targets;
  skeleton_targets.push_back(skeleton.GetPath());
  skel_api.CreateSkeletonRel().SetTargets(skeleton_targets);
  skel_api.CreateGeomBindTransformAttr().Set(pxr::GfMatrix4d(1.0));
  skel_api.SetRigidJointInfluence(0, 1.0f);

  pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/World/Instancer"));
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World/Instancer/Prototypes"));
  pxr::UsdGeomMesh prototype = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Instancer/Prototypes/Proto"), pxr::GfVec3f(0.2f, 0.8f, 0.8f));
  pxr::SdfPathVector prototype_paths;
  prototype_paths.push_back(prototype.GetPath());
  instancer.GetPrototypesRel().SetTargets(prototype_paths);
  pxr::VtArray<int> proto_indices;
  proto_indices.push_back(0);
  instancer.CreateProtoIndicesAttr().Set(proto_indices);
  pxr::VtArray<pxr::GfVec3f> positions_frame_1;
  positions_frame_1.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  pxr::VtArray<pxr::GfVec3f> positions_frame_2;
  positions_frame_2.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  pxr::UsdAttribute positions_attr = instancer.CreatePositionsAttr();
  positions_attr.Set(positions_frame_1);
  positions_attr.Set(positions_frame_1, pxr::UsdTimeCode(1.0));
  positions_attr.Set(positions_frame_2, pxr::UsdTimeCode(2.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

static pxr::VtArray<pxr::TfToken> usdskel_single_joint_order()
{
  pxr::VtArray<pxr::TfToken> joints;
  joints.push_back(pxr::TfToken("Root"));
  return joints;
}

static pxr::UsdSkelSkeleton define_usdskel_test_skeleton(const pxr::UsdStageRefPtr &stage,
                                                         const pxr::SdfPath &skeleton_path,
                                                         const pxr::SdfPath &animation_path,
                                                         const pxr::GfVec3f &frame_1_translation,
                                                         const pxr::GfVec3f &frame_2_translation,
                                                         const bool include_blend_shape_weights,
                                                         const bool bind_animation_source = true)
{
  const pxr::VtArray<pxr::TfToken> joints = usdskel_single_joint_order();

  pxr::UsdSkelSkeleton skeleton = pxr::UsdSkelSkeleton::Define(stage, skeleton_path);
  skeleton.CreateJointsAttr().Set(joints);

  pxr::VtArray<pxr::GfMatrix4d> joint_transforms;
  joint_transforms.push_back(pxr::GfMatrix4d(1.0));
  skeleton.CreateBindTransformsAttr().Set(joint_transforms);
  skeleton.CreateRestTransformsAttr().Set(joint_transforms);

  pxr::UsdSkelAnimation animation = pxr::UsdSkelAnimation::Define(stage, animation_path);
  animation.CreateJointsAttr().Set(joints);

  pxr::UsdAttribute translations_attr = animation.CreateTranslationsAttr();
  pxr::VtArray<pxr::GfVec3f> translations;
  translations.push_back(frame_1_translation);
  translations_attr.Set(translations, pxr::UsdTimeCode(1.0));
  translations[0] = frame_2_translation;
  translations_attr.Set(translations, pxr::UsdTimeCode(2.0));

  pxr::VtArray<pxr::GfQuatf> rotations;
  rotations.push_back(pxr::GfQuatf(1.0f));
  pxr::UsdAttribute rotations_attr = animation.CreateRotationsAttr();
  rotations_attr.Set(rotations, pxr::UsdTimeCode(1.0));
  rotations_attr.Set(rotations, pxr::UsdTimeCode(2.0));

  pxr::VtArray<pxr::GfVec3h> scales;
  scales.push_back(pxr::GfVec3h(1.0f, 1.0f, 1.0f));
  pxr::UsdAttribute scales_attr = animation.CreateScalesAttr();
  scales_attr.Set(scales, pxr::UsdTimeCode(1.0));
  scales_attr.Set(scales, pxr::UsdTimeCode(2.0));

  if (include_blend_shape_weights) {
    pxr::VtArray<pxr::TfToken> blend_shape_order;
    blend_shape_order.push_back(pxr::TfToken("RaiseTip"));
    animation.CreateBlendShapesAttr().Set(blend_shape_order);

    pxr::UsdAttribute weights_attr = animation.CreateBlendShapeWeightsAttr();
    pxr::VtFloatArray weights;
    weights.push_back(0.0f);
    weights_attr.Set(weights, pxr::UsdTimeCode(1.0));
    weights[0] = 1.0f;
    weights_attr.Set(weights, pxr::UsdTimeCode(2.0));
  }

  if (bind_animation_source) {
    pxr::UsdSkelBindingAPI skeleton_binding = pxr::UsdSkelBindingAPI::Apply(skeleton.GetPrim());
    pxr::SdfPathVector animation_targets;
    animation_targets.push_back(animation.GetPath());
    skeleton_binding.CreateAnimationSourceRel().SetTargets(animation_targets);
  }
  return skeleton;
}

static pxr::UsdGeomMesh define_usdskel_rigid_triangle_mesh(const pxr::UsdStageRefPtr &stage,
                                                           const pxr::SdfPath &mesh_path,
                                                           const pxr::UsdSkelSkeleton &skeleton,
                                                           const pxr::GfVec3f &display_color)
{
  pxr::UsdGeomMesh mesh = define_triangle_mesh(stage, mesh_path, display_color);

  pxr::UsdSkelBindingAPI mesh_binding = pxr::UsdSkelBindingAPI::Apply(mesh.GetPrim());
  pxr::SdfPathVector skeleton_targets;
  skeleton_targets.push_back(skeleton.GetPath());
  mesh_binding.CreateSkeletonRel().SetTargets(skeleton_targets);
  mesh_binding.CreateGeomBindTransformAttr().Set(pxr::GfMatrix4d(1.0));
  mesh_binding.SetRigidJointInfluence(0, 1.0f);
  return mesh;
}

static void add_usdskel_sparse_blend_shape(const pxr::UsdStageRefPtr &stage,
                                           const pxr::UsdGeomMesh &mesh)
{
  pxr::UsdSkelBlendShape blend_shape = pxr::UsdSkelBlendShape::Define(
      stage, mesh.GetPath().AppendChild(pxr::TfToken("RaiseTip")));

  pxr::VtArray<int> point_indices;
  point_indices.push_back(2);
  blend_shape.CreatePointIndicesAttr().Set(point_indices);

  pxr::VtArray<pxr::GfVec3f> offsets;
  offsets.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  blend_shape.CreateOffsetsAttr().Set(offsets);

  pxr::UsdSkelBindingAPI mesh_binding(mesh.GetPrim());
  pxr::VtArray<pxr::TfToken> blend_shape_order;
  blend_shape_order.push_back(pxr::TfToken("RaiseTip"));
  mesh_binding.CreateBlendShapesAttr().Set(blend_shape_order);

  pxr::SdfPathVector blend_shape_targets;
  blend_shape_targets.push_back(blend_shape.GetPath());
  mesh_binding.CreateBlendShapeTargetsRel().SetTargets(blend_shape_targets);
}

static std::string create_usdskel_deformation_stage(
    const char *filename = "usdskel_deformation.usda")
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdSkelRoot skel_root = pxr::UsdSkelRoot::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(skel_root.GetPrim());

  pxr::UsdSkelSkeleton skeleton_a = define_usdskel_test_skeleton(stage,
                                                                 pxr::SdfPath("/World/SkeletonA"),
                                                                 pxr::SdfPath("/World/AnimA"),
                                                                 pxr::GfVec3f(0.0f, 0.0f, 0.0f),
                                                                 pxr::GfVec3f(0.0f, 2.0f, 0.0f),
                                                                 true);
  pxr::UsdSkelSkeleton skeleton_b = define_usdskel_test_skeleton(stage,
                                                                 pxr::SdfPath("/World/SkeletonB"),
                                                                 pxr::SdfPath("/World/AnimB"),
                                                                 pxr::GfVec3f(0.0f, 0.0f, 0.0f),
                                                                 pxr::GfVec3f(3.0f, 0.0f, 0.0f),
                                                                 false);

  define_usdskel_rigid_triangle_mesh(
      stage, pxr::SdfPath("/World/SkinA"), skeleton_a, pxr::GfVec3f(0.8f, 0.2f, 0.8f));
  define_usdskel_rigid_triangle_mesh(
      stage, pxr::SdfPath("/World/SkinB"), skeleton_b, pxr::GfVec3f(0.2f, 0.8f, 0.8f));
  pxr::UsdGeomMesh blend_mesh = define_usdskel_rigid_triangle_mesh(
      stage, pxr::SdfPath("/World/SkinBlend"), skeleton_a, pxr::GfVec3f(0.8f, 0.8f, 0.2f));
  add_usdskel_sparse_blend_shape(stage, blend_mesh);

  stage->GetRootLayer()->Save();
  return stage_path;
}

static std::string create_robust_animation_edge_case_stage()
{
  const std::string stage_path = usd_direct_temp_stage_path("animation_edge_cases.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  stage->SetStartTimeCode(1.0);
  stage->SetEndTimeCode(3.0);
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh sparse_xform = define_triangle_mesh(
      stage, pxr::SdfPath("/World/SparseXform"), pxr::GfVec3f(0.8f, 0.3f, 0.2f));
  pxr::UsdGeomXformOp sparse_translate =
      pxr::UsdGeomXformable(sparse_xform.GetPrim()).AddTranslateOp();
  sparse_translate.Set(pxr::GfVec3d(1.0, 0.0, 0.0), pxr::UsdTimeCode(1.0));
  sparse_translate.Set(pxr::GfVec3d(3.0, 0.0, 0.0), pxr::UsdTimeCode(3.0));

  pxr::UsdGeomMesh empty_frame = define_triangle_mesh(
      stage, pxr::SdfPath("/World/EmptyAtFrame"), pxr::GfVec3f(0.2f, 0.7f, 0.4f));
  pxr::VtArray<pxr::GfVec3f> points_frame_1;
  points_frame_1.push_back(pxr::GfVec3f(-0.5f, 0.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.5f, 0.0f, 0.0f));
  points_frame_1.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  pxr::VtArray<pxr::GfVec3f> empty_points;
  empty_frame.GetPointsAttr().Set(points_frame_1, pxr::UsdTimeCode(1.0));
  empty_frame.GetPointsAttr().Set(empty_points, pxr::UsdTimeCode(2.0));
  empty_frame.GetPointsAttr().Set(points_frame_1, pxr::UsdTimeCode(3.0));

  pxr::UsdGeomMesh malformed_frame = define_triangle_mesh(
      stage, pxr::SdfPath("/World/MalformedAtFrame"), pxr::GfVec3f(0.2f, 0.4f, 0.9f));
  pxr::VtArray<int> valid_indices;
  valid_indices.push_back(0);
  valid_indices.push_back(1);
  valid_indices.push_back(2);
  pxr::VtArray<int> malformed_indices;
  malformed_indices.push_back(0);
  malformed_indices.push_back(1);
  malformed_indices.push_back(99);
  malformed_frame.GetFaceVertexIndicesAttr().Set(valid_indices, pxr::UsdTimeCode(1.0));
  malformed_frame.GetFaceVertexIndicesAttr().Set(malformed_indices, pxr::UsdTimeCode(2.0));
  malformed_frame.GetFaceVertexIndicesAttr().Set(valid_indices, pxr::UsdTimeCode(3.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}
#endif

static void test_usd_geometry_processor_bounds()
{
  USDGeometryProcessor processor;

  Vector<float3> positions = {
      float3(-1.0f, -1.0f, -1.0f),
      float3(1.0f, 1.0f, 1.0f),
      float3(0.0f, 0.0f, 0.0f),
  };

  Vector<int> indices = {0, 1, 2};

  GeometryData *geom = processor.process_mesh(positions, {}, {}, indices);

  ASSERT_NE(geom, nullptr);
  EXPECT_TRUE(geom->bounds_valid);

  EXPECT_NEAR(geom->bounds_center.x, 0.0f, 0.01f);
  EXPECT_NEAR(geom->bounds_center.y, 0.0f, 0.01f);
  EXPECT_NEAR(geom->bounds_center.z, 0.0f, 0.01f);

  EXPECT_NEAR(geom->bounds_half_extent.x, 1.0f, 0.01f);
  EXPECT_NEAR(geom->bounds_half_extent.y, 1.0f, 0.01f);
  EXPECT_NEAR(geom->bounds_half_extent.z, 1.0f, 0.01f);

  delete geom;
}
DRAW_TEST(usd_geometry_processor_bounds)

static void test_usd_geometry_processor_updates_squeezed_16bit_ibo_with_base()
{
  USDGeometryProcessor processor;
  Vector<float3> positions;
  positions.reinitialize(70003);
  for (const int i : positions.index_range()) {
    positions[i] = float3(float(i), 0.0f, 0.0f);
  }

  Vector<int> indices = {70000, 70001, 70002};
  GeometryData *geom = processor.process_mesh(positions, {}, {}, indices);
  ASSERT_NE(geom, nullptr);
  ASSERT_NE(geom->ibo, nullptr);
  ASSERT_FALSE(geom->ibo->is_32bit());
  EXPECT_EQ(geom->ibo->index_base_get(), 70000u);

  Vector<int> reversed_indices = {70002, 70001, 70000};
  EXPECT_TRUE(processor.update_mesh(*geom, positions, {}, {}, reversed_indices));

  uint32_t raw_words[2] = {0, 0};
  GPU_indexbuf_use(geom->ibo);
  GPU_indexbuf_read(geom->ibo, raw_words);
  const uint16_t *compressed_indices = reinterpret_cast<const uint16_t *>(raw_words);
  EXPECT_EQ(compressed_indices[0], 2);
  EXPECT_EQ(compressed_indices[1], 1);
  EXPECT_EQ(compressed_indices[2], 0);

  Vector<int> shifted_indices = {69999, 70000, 70001};
  EXPECT_FALSE(processor.update_mesh(*geom, positions, {}, {}, shifted_indices))
      << "Changing the squeezed 16-bit index base requires a full IBO rebuild";

  delete geom;
}
DRAW_TEST(usd_geometry_processor_updates_squeezed_16bit_ibo_with_base)

/* Procedurally build a dense `MeshData` for the bandwidth / peak-RAM-sensitive cases.
 * No committed multi-million-poly asset: a `quads`-by-`quads` grid of `quads * quads`
 * quad faces (`(quads + 1)^2` vertices) is generated deterministically in-memory. When
 * `face_varying_uv` is set the UVs are authored per face-corner (`uv_domain = Corner`), forcing
 * the corner-expansion path that copies the largest per-frame arrays; otherwise UVs are
 * per-vertex. `blendshape_offset` adds a single per-vertex Z displacement column (stand-in for an
 * authored blend shape) used only to perturb the deformed positions so a non-cached reference
 * comparison is meaningful. The mesh is left as a constant-topology deforming prim shape
 * (Point-domain normals cleared so the processor recomputes them from positions). */
static MeshData make_dense_test_mesh(const int quads,
                                     const bool face_varying_uv,
                                     const float blendshape_offset)
{
  MeshData mesh;
  const int side = quads + 1;
  mesh.positions.reserve(side * side);
  for (int y = 0; y < side; y++) {
    for (int x = 0; x < side; x++) {
      const float fx = float(x) / float(quads);
      const float fy = float(y) / float(quads);
      const float fz = blendshape_offset * std::sin(fx * 6.2831853f) * std::cos(fy * 6.2831853f);
      mesh.positions.append(float3(fx, fy, fz));
    }
  }
  mesh.indices.reserve(quads * quads * 4);
  mesh.face_counts.reserve(quads * quads);
  mesh.face_indices.reserve(quads * quads * 4);
  for (int y = 0; y < quads; y++) {
    for (int x = 0; x < quads; x++) {
      const int v0 = y * side + x;
      const int v1 = v0 + 1;
      const int v2 = v0 + side + 1;
      const int v3 = v0 + side;
      for (const int v : {v0, v1, v2, v3}) {
        mesh.indices.append(v);
        mesh.face_indices.append(v);
      }
      mesh.face_counts.append(4);
    }
  }
  if (face_varying_uv) {
    mesh.uv_domain = GeometryAttributeDomain::Corner;
    mesh.uvs.reserve(mesh.face_indices.size());
    for (const int corner : mesh.face_indices.index_range()) {
      const int v = mesh.face_indices[corner];
      mesh.uvs.append(float2(mesh.positions[v].x, mesh.positions[v].y));
    }
  }
  else {
    mesh.uv_domain = GeometryAttributeDomain::Point;
    mesh.uvs.reserve(mesh.positions.size());
    for (const float3 &p : mesh.positions) {
      mesh.uvs.append(float2(p.x, p.y));
    }
  }
  /* Constant-topology deforming-mesh shape: drop normals so they are recomputed from positions. */
  mesh.normals.clear();
  mesh.normal_domain = GeometryAttributeDomain::Point;
  mesh.animation_flags = USD_PRIM_ANIMATION_POINTS;
  mesh.prim_path = "/Dense/Mesh";
  return mesh;
}

/* a face-varying-UV (and recomputed corner-normal) constant-topology deform must not
 * re-run the full corner-expansion split on every frame. The cold `process_mesh` build is excluded
 * by resetting the counter after it, so driving N `update_mesh` calls with changing positions but
 * identical topology must leave `corner_expansions == 0` (the gather path reuses the cached
 * layout). Each gathered frame must reproduce a reference full-expansion run bit-for-bit
 * (positions/normals/uvs/indices), and a topology change must fall back to one full expansion. */
static void test_usd_geometry_processor_update_caches_corner_expansion()
{
  USDGeometryProcessor processor;

  const MeshData cold = make_dense_test_mesh(40, true, 0.0f);
  GeometryData *geom = processor.process_mesh(cold);
  ASSERT_NE(geom, nullptr);
  EXPECT_TRUE(geom->corner_expanded);
  EXPECT_GT(geom->corner_position_map.size(), 0);
  const int cold_index_count = geom->index_count;

  /* Corner expansion must not make unchanged source topology look different. */
  EXPECT_GT(geom->vertex_count, cold.positions.size());
  EXPECT_EQ(geom->mesh_source_vertex_count, cold.positions.size());
  EXPECT_TRUE(processor.topology_matches(*geom,
                                         cold.positions.as_span(),
                                         cold.indices.as_span(),
                                         cold.face_counts.as_span(),
                                         cold.face_indices.as_span()));
  Vector<int> changed_face_indices = cold.face_indices;
  std::swap(changed_face_indices[1], changed_face_indices[2]);
  EXPECT_FALSE(processor.topology_matches(*geom,
                                          cold.positions.as_span(),
                                          cold.indices.as_span(),
                                          cold.face_counts.as_span(),
                                          changed_face_indices.as_span()));

  for (int frame = 1; frame <= 5; frame++) {
    const MeshData deformed = make_dense_test_mesh(40, true, 0.1f * float(frame));
    EXPECT_TRUE(processor.update_mesh(*geom,
                                      deformed.positions,
                                      deformed.normals,
                                      deformed.uvs,
                                      deformed.indices,
                                      deformed.normal_domain,
                                      deformed.uv_domain,
                                      {},
                                      {},
                                      GeometryMotionSource::None,
                                      GeometryMotionDiagnostic::None,
                                      deformed.face_counts,
                                      deformed.face_indices));

    /* Reference: a fresh processor that always runs the full expansion on this frame. The gathered
     * cache entry must be bit-identical to it. */
    USDGeometryProcessor reference_processor;
    GeometryData *reference = reference_processor.process_mesh(deformed);
    ASSERT_NE(reference, nullptr);

    ASSERT_EQ(geom->mesh_positions.size(), reference->mesh_positions.size());
    for (const int i : geom->mesh_positions.index_range()) {
      EXPECT_EQ(geom->mesh_positions[i], reference->mesh_positions[i]);
    }
    ASSERT_EQ(geom->mesh_normals.size(), reference->mesh_normals.size());
    for (const int i : geom->mesh_normals.index_range()) {
      EXPECT_EQ(geom->mesh_normals[i], reference->mesh_normals[i]);
    }
    ASSERT_EQ(geom->mesh_uvs.size(), reference->mesh_uvs.size());
    for (const int i : geom->mesh_uvs.index_range()) {
      EXPECT_EQ(geom->mesh_uvs[i], reference->mesh_uvs[i]);
    }
    ASSERT_EQ(geom->mesh_indices.size(), reference->mesh_indices.size());
    for (const int i : geom->mesh_indices.index_range()) {
      EXPECT_EQ(geom->mesh_indices[i], reference->mesh_indices[i]);
    }

    delete reference;
  }
  EXPECT_EQ(geom->index_count, cold_index_count);

  delete geom;

  /* A topology change (fewer faces) must rebuild the output layout from scratch. */
  const MeshData base = make_dense_test_mesh(40, true, 0.0f);
  GeometryData *geom2 = processor.process_mesh(base);
  ASSERT_NE(geom2, nullptr);

  MeshData fewer = make_dense_test_mesh(40, true, 0.0f);
  fewer.indices.resize(fewer.indices.size() - 4);
  fewer.face_counts.resize(fewer.face_counts.size() - 1);
  fewer.face_indices.resize(fewer.face_indices.size() - 4);
  fewer.uvs.resize(fewer.uvs.size() - 4);
  EXPECT_TRUE(processor.update_mesh(*geom2,
                                    fewer.positions,
                                    fewer.normals,
                                    fewer.uvs,
                                    fewer.indices,
                                    fewer.normal_domain,
                                    fewer.uv_domain,
                                    {},
                                    {},
                                    GeometryMotionSource::None,
                                    GeometryMotionDiagnostic::None,
                                    fewer.face_counts,
                                    fewer.face_indices));

  USDGeometryProcessor fewer_reference_processor;
  GeometryData *fewer_reference = fewer_reference_processor.process_mesh(fewer);
  ASSERT_NE(fewer_reference, nullptr);
  EXPECT_EQ(geom2->index_count, fewer_reference->index_count);
  ASSERT_EQ(geom2->mesh_indices.size(), fewer_reference->mesh_indices.size());
  for (const int i : geom2->mesh_indices.index_range()) {
    EXPECT_EQ(geom2->mesh_indices[i], fewer_reference->mesh_indices[i]);
  }

  delete fewer_reference;
  delete geom2;
}
DRAW_TEST(usd_geometry_processor_update_caches_corner_expansion)

/* When a UV-bearing mesh's sampled UVs vanish on an under-capacity frame, the
 * persistent UV scratch must not upload prior-frame UVs for the referenced (live-range) vertices.
 * Build a large UV mesh (high capacity), shrink to a smaller UV mesh (under-capacity, scratch
 * holds its UVs), then deform with the UVs dropped; the uploaded UV attribute over the live range
 * must be zero. */
static void test_usd_geometry_processor_update_clears_dropped_uvs_under_capacity()
{
  USDGeometryProcessor processor;

  const MeshData large = make_dense_test_mesh(40, /*face_varying_uv=*/false, 0.0f);
  GeometryData *geom = processor.process_mesh(large);
  ASSERT_NE(geom, nullptr);
  ASSERT_TRUE(geom->has_uv);
  const int large_capacity = geom->vertex_capacity;

  /* Smaller frame, still UV-bearing: leaves the live count under capacity and the UV scratch full
   * of this frame's (non-zero) UVs. */
  const MeshData small = make_dense_test_mesh(8, /*face_varying_uv=*/false, 0.0f);
  ASSERT_LT(int(small.positions.size()), large_capacity);
  EXPECT_TRUE(processor.update_mesh(*geom,
                                    small.positions,
                                    small.normals,
                                    small.uvs,
                                    small.indices,
                                    small.normal_domain,
                                    small.uv_domain,
                                    {},
                                    {},
                                    GeometryMotionSource::None,
                                    GeometryMotionDiagnostic::None,
                                    small.face_counts,
                                    small.face_indices));
  EXPECT_LT(geom->vertex_count, geom->vertex_capacity);

  /* Same topology, UVs dropped (empty span). The live-range UV upload must default to zero, not
   * reuse the prior frame's scratch UVs. */
  EXPECT_TRUE(processor.update_mesh(*geom,
                                    small.positions,
                                    small.normals,
                                    {},
                                    small.indices,
                                    small.normal_domain,
                                    small.uv_domain,
                                    {},
                                    {},
                                    GeometryMotionSource::None,
                                    GeometryMotionDiagnostic::None,
                                    small.face_counts,
                                    small.face_indices));

  /* Read back the interleaved VBO and verify the UV attribute is zero over the live range. */
  const GPUVertFormat *format = GPU_vertbuf_get_format(geom->vbo);
  ASSERT_NE(format, nullptr);
  const GPUVertAttr *uv_attr = &format->attrs[geom->uv_id];
  const uint stride = format->stride;
  Vector<uchar> raw;
  raw.reinitialize(int(stride) * geom->vertex_capacity);
  GPU_vertbuf_use(geom->vbo);
  GPU_vertbuf_read(geom->vbo, raw.data());
  for (int v = 0; v < geom->vertex_count; v++) {
    const float2 uv = *reinterpret_cast<const float2 *>(raw.data() + v * stride + uv_attr->offset);
    EXPECT_EQ(uv, float2(0.0f)) << "dropped UVs must upload zero for live vertex " << v;
  }

  delete geom;
}
DRAW_TEST(usd_geometry_processor_update_clears_dropped_uvs_under_capacity)

static void test_usd_geometry_processor_expands_corner_motion_data()
{
  USDGeometryProcessor processor;
  Vector<float3> positions = {
      float3(0.0f, 0.0f, 0.0f),
      float3(1.0f, 0.0f, 0.0f),
      float3(1.0f, 1.0f, 0.0f),
      float3(0.0f, 1.0f, 0.0f),
  };
  Vector<float2> uvs = {
      float2(0.0f, 0.0f),
      float2(1.0f, 0.0f),
      float2(1.0f, 1.0f),
      float2(0.0f, 0.0f),
      float2(1.0f, 1.0f),
      float2(0.0f, 1.0f),
  };
  Vector<float3> velocities = {
      float3(10.0f, 0.0f, 0.0f),
      float3(20.0f, 0.0f, 0.0f),
      float3(30.0f, 0.0f, 0.0f),
      float3(40.0f, 0.0f, 0.0f),
  };
  Vector<int> indices = {0, 1, 2, 0, 2, 3};

  GeometryData *geom = processor.process_mesh(positions.as_span(),
                                              {},
                                              uvs.as_span(),
                                              indices.as_span(),
                                              GeometryAttributeDomain::Auto,
                                              GeometryAttributeDomain::Corner,
                                              velocities.as_span(),
                                              {},
                                              GeometryMotionSource::DerivedVelocity,
                                              GeometryMotionDiagnostic::AuthoredVelocityMissing);

  ASSERT_NE(geom, nullptr);
  EXPECT_EQ(geom->vertex_count, 6);
  ASSERT_EQ(geom->velocities.size(), 6);
  EXPECT_FLOAT_EQ(geom->velocities[0].x, 10.0f);
  EXPECT_FLOAT_EQ(geom->velocities[1].x, 20.0f);
  EXPECT_FLOAT_EQ(geom->velocities[2].x, 30.0f);
  EXPECT_FLOAT_EQ(geom->velocities[3].x, 10.0f);
  EXPECT_FLOAT_EQ(geom->velocities[4].x, 30.0f);
  EXPECT_FLOAT_EQ(geom->velocities[5].x, 40.0f);
  EXPECT_EQ(geom->motion_source, GeometryMotionSource::DerivedVelocity);
  EXPECT_EQ(geom->motion_diagnostic, GeometryMotionDiagnostic::AuthoredVelocityMissing);

  delete geom;
}
DRAW_TEST(usd_geometry_processor_expands_corner_motion_data)

/* Only collection-instanced USD content is selectable, and it selects as its owning Empty: every
 * instance is tagged with the Empty's native select id, and selecting the Empty highlights every
 * draw underneath it. The background stage is never selectable or highlighted. */
static void test_usd_direct_collection_instance_selects_owner_empty()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  SceneCollectionFixture fixture("/tmp/usd-ci-select.usda");
  Scene *scene = fixture.scene;
  const USDSourceKey source{fixture.collection};

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  Vector<float3> positions = {
      float3(-1.0f, -1.0f, 0.0f),
      float3(1.0f, -1.0f, 0.0f),
      float3(-1.0f, 1.0f, 0.0f),
  };
  Vector<int> indices = {0, 1, 2};

  USDGeometryProcessor processor;
  USDDirectDraw direct_draw;
  const GeometryCacheKey mesh_key(
      "/tmp/usd-ci-select.usda", "", "/World", pxr::UsdTimeCode::Default(), "/World/Mesh");
  const GeometryCacheKey proto_key(
      "/tmp/usd-ci-select.usda", "", "/World", pxr::UsdTimeCode::Default(), "/World/Proto");
  auto create_geometry = [&]() { return processor.process_mesh(positions, {}, {}, indices); };
  ASSERT_TRUE(adopt_test_mesh_for_source(
      direct_draw, scene, source, mesh_key, scene->r.cfra, create_geometry));
  const Vector<float4x4> proto_transforms = {
      math::from_location<float4x4>(float3(2.0f, 0.0f, 0.0f)),
      math::from_location<float4x4>(float3(4.0f, 0.0f, 0.0f)),
  };
  ASSERT_TRUE(adopt_test_mesh_for_source(
      direct_draw, scene, source, proto_key, scene->r.cfra, create_geometry, proto_transforms));

  /* Background stage content: not selectable, never highlighted. */
  EXPECT_TRUE(direct_draw.selection_draws_for_scene(scene, nullptr).is_empty());
  EXPECT_TRUE(
      direct_draw.collection_instance_highlights_for_scene(scene, nullptr, nullptr).is_empty());

  bke::ObjectRuntime runtime;
  runtime.select_id = 7;
  Object empty = {};
  empty.runtime = &runtime;
  empty.base_flag = BASE_SELECTABLE;
  direct_draw.debug_set_collection_instance_owner(scene, &empty);

  /* Every instance is selectable as the owning Empty. */
  const Vector<SelectionDraw> selection = direct_draw.selection_draws_for_scene(scene, nullptr);
  ASSERT_EQ(selection.size(), 3);
  for (const SelectionDraw &draw : selection) {
    EXPECT_NE(draw.batch, nullptr);
    EXPECT_EQ(draw.select_id, 7u);
  }

  /* Unselected Empty: nothing highlighted. */
  EXPECT_TRUE(
      direct_draw.collection_instance_highlights_for_scene(scene, nullptr, nullptr).is_empty());

  /* Selected Empty: everything underneath it is highlighted, active when the Empty is active. */
  empty.base_flag |= BASE_SELECTED;
  Vector<HighlightDraw> highlights = direct_draw.collection_instance_highlights_for_scene(
      scene, nullptr, nullptr);
  ASSERT_EQ(highlights.size(), 3);
  for (const HighlightDraw &draw : highlights) {
    EXPECT_FALSE(draw.is_active);
  }
  highlights = direct_draw.collection_instance_highlights_for_scene(scene, nullptr, &empty);
  ASSERT_EQ(highlights.size(), 3);
  for (const HighlightDraw &draw : highlights) {
    EXPECT_TRUE(draw.is_active);
  }

  /* An unselectable Empty (e.g. hide-select) takes its USD content out of picking. */
  empty.base_flag &= ~BASE_SELECTABLE;
  EXPECT_TRUE(direct_draw.selection_draws_for_scene(scene, nullptr).is_empty());

  direct_draw.clear_scene(scene);
  empty.runtime = nullptr;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_collection_instance_selects_owner_empty)

static void test_usd_direct_overlay_depth_prepass_submits_geometry()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_stage_path();
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD test asset not found: " << stage_path;
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  const Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_GE(instances.size(), 3) << "prim-hierarchy.usda has three single-transform mesh prims";

  /* The overlay engine rebuilds viewport depth from its own depth pre-pass whenever it cannot
   * trust the render engine's depth (e.g. viewport resolution scaling, the default on hiDPI).
   * USD geometry has no depsgraph object, so it must be submitted through this provider hook or
   * the grid's manual depth test sees empty background and draws on top of USD meshes. Each
   * prim-hierarchy mesh has a single (non-instanced) transform, so the pre-pass must register one
   * unculled resource handle per draw instance, matching the EEVEE/Workbench submission policy. */
  Manager manager;
  manager.begin_sync();
  const uint handles_before = manager.resource_handle_count();

  PassMain depth_ps = {"USD Overlay Depth Prepass Test"};
  depth_ps.init();
  PassMain::Sub &depth_sub = depth_ps.sub("Mesh");
  direct_draw.sync_depth_prepass(manager, scene, depth_sub);

  EXPECT_EQ(manager.resource_handle_count(), handles_before + uint(instances.size()));

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_overlay_depth_prepass_submits_geometry)

static void test_usd_stage_preview_surface_material_reaches_draw_instance()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_preview_surface_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD material test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;
  scene_source.importer->draw_mode = USD_DIRECT_DRAW_SOLID;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  /* Solid mode carries no material; switching to material mode on the fly picks it up. */
  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  EXPECT_FALSE(instances.first().has_material_cache_reference);
  EXPECT_FALSE(instances.first().material_data.has_preview_surface);

  scene_source.importer->draw_mode = USD_DIRECT_DRAW_MATERIAL;
  instances = source_instances(direct_draw, scene);

  ASSERT_EQ(instances.size(), 1);
  const DrawInstance &instance = instances.first();
  EXPECT_TRUE(instance.has_material_cache_reference);
  ASSERT_NE(instance.cached_material_data, nullptr);
  EXPECT_TRUE(instance.cached_material_data->has_preview_surface);
  EXPECT_FLOAT_EQ(instance.cached_material_data->base_color.x, 0.18f);
  EXPECT_FLOAT_EQ(instance.cached_material_data->base_color.y, 0.36f);
  EXPECT_FLOAT_EQ(instance.cached_material_data->base_color.z, 0.72f);
  EXPECT_FLOAT_EQ(instance.cached_material_data->opacity, 0.42f);
  EXPECT_EQ(instance.cached_material_data->base_color_texture, nullptr);

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_preview_surface_material_reaches_draw_instance)

static void test_usd_stage_reader_malformed_faces_ignore_material_subsets()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_malformed_face_material_subset_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD malformed face subset test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)));

  /* The dropped face shifts the face indices, so the subset must not be applied to the wrong
   * face: every face keeps the material bound to the mesh. */
  ASSERT_EQ(reader.get_meshes().size(), 1);
  EXPECT_EQ(reader.get_meshes().first().material_path, "/World/Red");
  EXPECT_EQ(reader.get_meshes().first().indices.size(), 6);

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_malformed_faces_ignore_material_subsets)

static void test_usd_stage_reader_preserves_material_subset_triangle_membership()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_material_subset_range_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD material subset range test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load material subset range test stage";

  ASSERT_EQ(reader.get_meshes().size(), 2);
  const MeshData *red = reader_find_mesh_material(reader, "/World/Red");
  const MeshData *blue = reader_find_mesh_material(reader, "/World/Blue");
  ASSERT_NE(red, nullptr);
  ASSERT_NE(blue, nullptr);

  /* Each material chunk holds only the points of its own faces, so triangle membership is checked
   * through positions: face 0 is the quad with points 0-3, face 1 the quad with points 1, 4, 5, 2
   * of the source mesh. */
  const float3 source_points[6] = {float3(0, 0, 0),
                                   float3(1, 0, 0),
                                   float3(1, 1, 0),
                                   float3(0, 1, 0),
                                   float3(2, 0, 0),
                                   float3(2, 1, 0)};
  ASSERT_EQ(red->indices.size(), 6);
  const int expected_red[6] = {0, 1, 2, 0, 2, 3};
  for (int i = 0; i < 6; i++) {
    EXPECT_EQ(red->positions[red->indices[i]], source_points[expected_red[i]]);
  }

  ASSERT_EQ(blue->indices.size(), 6);
  const int expected_blue[6] = {1, 4, 5, 1, 5, 2};
  for (int i = 0; i < 6; i++) {
    EXPECT_EQ(blue->positions[blue->indices[i]], source_points[expected_blue[i]]);
  }

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_preserves_material_subset_triangle_membership)

static void test_usd_direct_time_sampling_updates_transform_and_topology()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_animated_topology_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD animated topology test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance *instance = &instances.first();
  GeometryData *frame_1_geometry = instance->geometry;
  ASSERT_NE(frame_1_geometry, nullptr);
  EXPECT_EQ(frame_1_geometry->vertex_count, 4);
  EXPECT_EQ(frame_1_geometry->index_count, 6);
  pxr::GfMatrix4d expected_transform(1.0);
  expected_transform.SetTranslate(pxr::GfVec3d(1.0, 0.0, 0.0));
  expect_matrix_near(instance->transform, expected_transform);

  scene->r.cfra = 2;
  direct_draw.update_for_frame(scene, scene->r.cfra);
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  instance = &instances.first();
  EXPECT_EQ(instance->geometry->vertex_count, 3);
  EXPECT_EQ(instance->geometry->index_count, 3);
  expected_transform.SetTranslate(pxr::GfVec3d(2.0, 0.0, 0.0));
  expect_matrix_near(instance->transform, expected_transform);

  scene->r.cfra = 3;
  direct_draw.update_for_frame(scene, scene->r.cfra);
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  instance = &instances.first();
  EXPECT_EQ(instance->geometry->vertex_count, 5);
  EXPECT_EQ(instance->geometry->index_count, 9);
  expected_transform.SetTranslate(pxr::GfVec3d(3.0, 0.0, 0.0));
  expect_matrix_near(instance->transform, expected_transform);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_time_sampling_updates_transform_and_topology)

static void test_usd_direct_resampled_new_prim_uses_material_path()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_frame_appearing_material_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD frame-appearing material test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;
  scene_source.importer->draw_mode = USD_DIRECT_DRAW_MATERIAL;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  EXPECT_TRUE(instances.is_empty());
  /* No material entry exists before the prim appears. */
  EXPECT_EQ(material_cache_evict_stale(INT_MAX), 0);

  scene->r.cfra = 2;
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);

  const DrawInstance &instance = instances.first();
  EXPECT_TRUE(instance.has_material_cache_reference);
  ASSERT_NE(instance.cached_material_data, nullptr);
  EXPECT_FLOAT_EQ(instance.cached_material_data->base_color.x, 0.6f);
  EXPECT_FLOAT_EQ(instance.cached_material_data->base_color.y, 0.25f);
  EXPECT_FLOAT_EQ(instance.cached_material_data->base_color.z, 0.1f);
  EXPECT_FLOAT_EQ(instance.cached_material_data->opacity, 0.75f);
  /* The instance references the material, so it is never stale. */
  const int stale_frame = scene->r.cfra + material_cache_stale_frame_threshold;
  EXPECT_EQ(material_cache_evict_stale(stale_frame), 0);

  /* Clearing the scene drops the only reference. */
  direct_draw.clear_scene(scene);
  EXPECT_EQ(material_cache_evict_stale(stale_frame), 1);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_resampled_new_prim_uses_material_path)

static void test_usd_stage_reader_classifies_prim_animation()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_animation_classification_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD animation classification test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path)) << "USDStageReader failed to load stage";

  auto expect_reader_flags = [&](const std::string &prim_path, const uint32_t expected_flags) {
    const MeshData *mesh = reader_find_mesh_path(reader, prim_path);
    ASSERT_NE(mesh, nullptr) << prim_path;
    EXPECT_EQ(mesh->animation_flags, expected_flags) << prim_path;
  };
  expect_reader_flags("/World/StaticMesh", USD_PRIM_ANIMATION_STATIC);
  expect_reader_flags("/World/XformAnimated", USD_PRIM_ANIMATION_XFORM);
  expect_reader_flags("/World/PointsAnimated", USD_PRIM_ANIMATION_POINTS);
  expect_reader_flags("/World/TopologyAnimated", USD_PRIM_ANIMATION_TOPOLOGY);
  expect_reader_flags("/World/MixedXformPoints",
                      USD_PRIM_ANIMATION_XFORM | USD_PRIM_ANIMATION_POINTS);
  expect_reader_flags("/World/SkelBound", USD_PRIM_ANIMATION_SKEL_DEFORMED);
  expect_reader_flags("/World/Instancer/Prototypes/Proto", USD_PRIM_ANIMATION_INSTANCER);

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  const Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_GE(instances.size(), 7);

  auto expect_draw_flags = [&](const std::string &prim_path, const uint32_t expected_flags) {
    const DrawInstance *instance = draw_instance_find_path(instances, prim_path);
    ASSERT_NE(instance, nullptr) << prim_path;
    EXPECT_EQ(instance->animation_flags, expected_flags) << prim_path;
  };
  expect_draw_flags("/World/StaticMesh", USD_PRIM_ANIMATION_STATIC);
  expect_draw_flags("/World/XformAnimated", USD_PRIM_ANIMATION_XFORM);
  expect_draw_flags("/World/PointsAnimated", USD_PRIM_ANIMATION_POINTS);
  expect_draw_flags("/World/TopologyAnimated", USD_PRIM_ANIMATION_TOPOLOGY);
  expect_draw_flags("/World/MixedXformPoints",
                    USD_PRIM_ANIMATION_XFORM | USD_PRIM_ANIMATION_POINTS);
  expect_draw_flags("/World/SkelBound", USD_PRIM_ANIMATION_SKEL_DEFORMED);
  expect_draw_flags("/World/Instancer/Prototypes/Proto", USD_PRIM_ANIMATION_INSTANCER);

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_classifies_prim_animation)

static void test_usd_stage_reader_classifies_vertex_count_change_as_topology()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_vertex_count_topology_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD vertex-count topology test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "/World", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load stage";

  const MeshData *mesh = reader_find_mesh_path(reader, "/World/VertexCountTopology");
  ASSERT_NE(mesh, nullptr);
  EXPECT_EQ(mesh->animation_flags, USD_PRIM_ANIMATION_TOPOLOGY)
      << "Changing only the authored point count is a topology change";

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_classifies_vertex_count_change_as_topology)

static void test_usd_direct_animation_fixture_xforms_follow_playhead_and_hold()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_xforms.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(stage_path);
  ASSERT_TRUE(stage);

  SceneCollectionFixture scene_source(stage_path, 1);
  Scene *scene = scene_source.scene;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 2);
  const DrawInstance *trs = draw_instance_find_path(instances, "/World/TRS");
  const DrawInstance *matrix = draw_instance_find_path(instances, "/World/MatrixOp");
  ASSERT_NE(trs, nullptr);
  ASSERT_NE(matrix, nullptr);
  EXPECT_EQ(trs->animation_flags, USD_PRIM_ANIMATION_XFORM);
  EXPECT_EQ(matrix->animation_flags, USD_PRIM_ANIMATION_XFORM);
  ASSERT_NE(trs->geometry, nullptr);
  ASSERT_NE(matrix->geometry, nullptr);

  auto expect_xforms_at_time = [&](const double time_code) {
    instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
    trs = draw_instance_find_path(instances, "/World/TRS");
    matrix = draw_instance_find_path(instances, "/World/MatrixOp");
    ASSERT_NE(trs, nullptr);
    ASSERT_NE(matrix, nullptr);
    pxr::UsdGeomXformCache xform_cache{pxr::UsdTimeCode(time_code)};
    expect_matrix_near(
        trs->transform,
        xform_cache.GetLocalToWorldTransform(stage->GetPrimAtPath(pxr::SdfPath("/World/TRS"))));
    expect_matrix_near(matrix->transform,
                       xform_cache.GetLocalToWorldTransform(
                           stage->GetPrimAtPath(pxr::SdfPath("/World/MatrixOp"))));
  };
  expect_xforms_at_time(1.0);

  scene->r.cfra = 2;
  USDPerFrameDispatchStats stats = direct_draw.debug_resample_animated_for_frame(scene,
                                                                                 scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 2);
  EXPECT_EQ(stats.async_count, 0);
  expect_xforms_at_time(2.0);

  scene->r.cfra = 1000;
  stats = direct_draw.debug_resample_animated_for_frame(scene, scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 2);
  EXPECT_EQ(stats.async_count, 0);
  expect_xforms_at_time(3.0);

  scene->r.cfra = 1001;
  stats = direct_draw.debug_resample_animated_for_frame(scene, scene->r.cfra);
  EXPECT_TRUE(stats.skipped_unchanged_time)
      << "Out-of-range frames should keep holding the clamped end sample";
  EXPECT_EQ(stats.sync_count, 0);
  expect_xforms_at_time(3.0);

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_animation_fixture_xforms_follow_playhead_and_hold)

static void test_usd_direct_animation_fixture_constant_topology_deform_follows_playhead()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_points_constant_topology.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 1);
  Scene *scene = scene_source.scene;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance *deform = draw_instance_find_path(instances, "/World/ConstantTopologyDeform");
  ASSERT_NE(deform, nullptr);
  EXPECT_EQ(deform->animation_flags, USD_PRIM_ANIMATION_POINTS);
  GeometryData *frame_1_geometry = deform->geometry;
  ASSERT_NE(frame_1_geometry, nullptr);
  EXPECT_NEAR(frame_1_geometry->bounds_center.y, 0.5f, 0.0001f);
  EXPECT_NEAR(frame_1_geometry->bounds_half_extent.y, 0.5f, 0.0001f);

  scene->r.cfra = 2;
  USDPerFrameDispatchStats stats = direct_draw.debug_resample_animated_for_frame(scene,
                                                                                 scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_EQ(stats.async_count, 0);
  EXPECT_TRUE(stats.content_changed);
  instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  deform = draw_instance_find_path(instances, "/World/ConstantTopologyDeform");
  ASSERT_NE(deform, nullptr);
  ASSERT_NE(deform->geometry, nullptr);
  EXPECT_EQ(deform->geometry_key.time_code, pxr::UsdTimeCode(2.0));
  EXPECT_NEAR(deform->geometry->bounds_center.y, 1.0f, 0.0001f);
  EXPECT_NEAR(deform->geometry->bounds_half_extent.y, 1.0f, 0.0001f);

  scene->r.cfra = 3;
  stats = direct_draw.debug_resample_animated_for_frame(scene, scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_EQ(stats.async_count, 0);
  instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  deform = draw_instance_find_path(instances, "/World/ConstantTopologyDeform");
  ASSERT_NE(deform, nullptr);
  ASSERT_NE(deform->geometry, nullptr);
  EXPECT_EQ(deform->geometry_key.time_code, pxr::UsdTimeCode(3.0));
  EXPECT_NEAR(deform->geometry->bounds_center.y, 0.625f, 0.0001f);
  EXPECT_NEAR(deform->geometry->bounds_half_extent.y, 0.625f, 0.0001f);
  EXPECT_NEAR(deform->geometry->bounds_center.z, 0.375f, 0.0001f);
  EXPECT_NEAR(deform->geometry->bounds_half_extent.z, 0.375f, 0.0001f);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_animation_fixture_constant_topology_deform_follows_playhead)

static void test_usd_direct_animation_fixtures_route_structural_background_jobs()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const bool system_was_initialized = USDDirectSystem::is_initialized();
  if (!system_was_initialized) {
    USDDirectSystem::initialize();
  }
  USDDirectSystem &system = USDDirectSystem::get_instance();
  USDDirectDraw *direct_draw = system.get_provider();
  ASSERT_NE(direct_draw, nullptr);

  const std::string topology_stage = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_topology.usda");
  const std::string instancer_stage = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_point_instancer.usda");
  if (!BLI_is_file(topology_stage.c_str()) || !BLI_is_file(instancer_stage.c_str())) {
    if (!system_was_initialized) {
      USDDirectSystem::shutdown();
    }
    GTEST_SKIP() << "USD Direct animation fixtures not found";
    return;
  }

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  SceneCollectionFixture topology_scene_source(topology_stage, 1);
  Scene *topology_scene = topology_scene_source.scene;
  Span<DrawInstance> instances = source_instances(*direct_draw, topology_scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance *topology = draw_instance_find_path(instances, "/World/TopologyChanging");
  ASSERT_NE(topology, nullptr);
  EXPECT_EQ(topology->animation_flags, USD_PRIM_ANIMATION_TOPOLOGY);
  ASSERT_NE(topology->geometry, nullptr);
  EXPECT_EQ(topology->geometry->vertex_count, 3);
  EXPECT_EQ(topology->geometry->index_count, 3);

  topology_scene->r.cfra = 2;
  USDPerFrameDispatchStats stats = direct_draw->debug_resample_animated_for_frame(
      topology_scene, topology_scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 0);
  EXPECT_EQ(stats.async_count, 1);
  EXPECT_TRUE(system.has_pending_job_request(topology_scene,
                                             USDSourceKey{topology_scene_source.collection}));
  EXPECT_TRUE(system.pending_job_request_is_targeted(
      topology_scene, USDSourceKey{topology_scene_source.collection}));
  Vector<std::string> target_paths = system.pending_job_request_prim_paths(
      topology_scene, USDSourceKey{topology_scene_source.collection});
  EXPECT_TRUE(string_span_contains(target_paths.as_span(), "/World/TopologyChanging"));

  system.clear_scene_data(topology_scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  SceneCollectionFixture instancer_scene_source(instancer_stage, 1);
  Scene *instancer_scene = instancer_scene_source.scene;
  instances = source_instances(*direct_draw, instancer_scene);
  ASSERT_EQ(instances.size(), 2);
  const DrawInstance *proto_a = draw_instance_find_path(instances,
                                                        "/World/Instancer/Prototypes/ProtoA");
  const DrawInstance *proto_b = draw_instance_find_path(instances,
                                                        "/World/Instancer/Prototypes/ProtoB");
  ASSERT_NE(proto_a, nullptr);
  ASSERT_NE(proto_b, nullptr);
  ASSERT_EQ(proto_a->instance_transforms.size(), 2);
  ASSERT_EQ(proto_b->instance_transforms.size(), 2);
  EXPECT_NEAR(proto_a->instance_transforms[0].location().x, 0.0f, 0.0001f);
  EXPECT_NEAR(proto_a->instance_transforms[1].location().x, 2.0f, 0.0001f);
  EXPECT_NEAR(proto_b->instance_transforms[0].location().x, 4.0f, 0.0001f);
  EXPECT_NEAR(proto_b->instance_transforms[1].location().x, 6.0f, 0.0001f);

  instancer_scene->r.cfra = 2;
  stats = direct_draw->debug_resample_animated_for_frame(instancer_scene, instancer_scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 2);
  EXPECT_EQ(stats.async_count, 0);
  EXPECT_FALSE(system.has_pending_job_request(instancer_scene,
                                              USDSourceKey{instancer_scene_source.collection}));
  instances = direct_draw->debug_cached_stage_instances_for_scene(instancer_scene);
  proto_a = draw_instance_find_path(instances, "/World/Instancer/Prototypes/ProtoA");
  proto_b = draw_instance_find_path(instances, "/World/Instancer/Prototypes/ProtoB");
  ASSERT_NE(proto_a, nullptr);
  ASSERT_NE(proto_b, nullptr);
  ASSERT_EQ(proto_a->instance_transforms.size(), 2);
  EXPECT_NEAR(proto_a->instance_transforms[0].location().x, 20.0f, 0.0001f);
  EXPECT_NEAR(proto_a->instance_transforms[1].location().x, 30.0f, 0.0001f);
  EXPECT_TRUE(proto_b->instance_transforms.is_empty());
  EXPECT_NEAR(proto_b->transform.location().x, 10.0f, 0.0001f);

  instancer_scene->r.cfra = 3;
  stats = direct_draw->debug_resample_animated_for_frame(instancer_scene, instancer_scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 2);
  EXPECT_EQ(stats.async_count, 0);
  EXPECT_TRUE(system.has_pending_job_request(instancer_scene,
                                             USDSourceKey{instancer_scene_source.collection}));
  EXPECT_TRUE(system.pending_job_request_is_targeted(
      instancer_scene, USDSourceKey{instancer_scene_source.collection}));
  target_paths = system.pending_job_request_prim_paths(
      instancer_scene, USDSourceKey{instancer_scene_source.collection});
  EXPECT_TRUE(string_span_contains(target_paths.as_span(), "/World/Instancer"));

  system.clear_scene_data(instancer_scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  /* A mixed stage: only the structurally changing prim is dispatched, and instancer prototypes map
   * back to their instancer. Static, xform-only and per-frame sampled prims stay synchronous. */
  const std::string mixed_stage = create_animation_classification_stage();
  if (mixed_stage.empty() || !BLI_is_file(mixed_stage.c_str())) {
    if (!system_was_initialized) {
      USDDirectSystem::shutdown();
    }
    GTEST_SKIP() << "Unable to create USD animation classification test stage";
    return;
  }
  SceneCollectionFixture mixed_scene_source(mixed_stage, 1);
  Scene *mixed_scene = mixed_scene_source.scene;
  mixed_scene_source.importer->flag &= ~IO_HANDLER_USD_AUTO_UPDATE;
  instances = source_instances(*direct_draw, mixed_scene);
  ASSERT_GE(instances.size(), 7);
  const DrawInstance *mixed_topology = draw_instance_find_path(instances,
                                                               "/World/TopologyAnimated");
  ASSERT_NE(mixed_topology, nullptr);
  EXPECT_EQ(mixed_topology->async_update_prim_path, "/World/TopologyAnimated");
  const DrawInstance *mixed_instancer = draw_instance_find_path(
      instances, "/World/Instancer/Prototypes/Proto");
  ASSERT_NE(mixed_instancer, nullptr);
  EXPECT_EQ(mixed_instancer->async_update_prim_path, "/World/Instancer");

  mixed_scene->r.cfra = 2;
  stats = direct_draw->debug_resample_animated_for_frame(mixed_scene, mixed_scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.static_skipped, 1);
  EXPECT_EQ(stats.sync_count, 5);
  EXPECT_EQ(stats.async_count, 1);
  EXPECT_TRUE(
      system.has_pending_job_request(mixed_scene, USDSourceKey{mixed_scene_source.collection}));
  EXPECT_TRUE(system.pending_job_request_is_targeted(mixed_scene,
                                                     USDSourceKey{mixed_scene_source.collection}));
  target_paths = system.pending_job_request_prim_paths(
      mixed_scene, USDSourceKey{mixed_scene_source.collection});
  EXPECT_EQ(target_paths.size(), 1);
  EXPECT_TRUE(string_span_contains(target_paths.as_span(), "/World/TopologyAnimated"));
  EXPECT_FALSE(string_span_contains(target_paths.as_span(), "/World/Instancer"));
  EXPECT_FALSE(string_span_contains(target_paths.as_span(), "/World/StaticMesh"));
  EXPECT_FALSE(string_span_contains(target_paths.as_span(), "/World/XformAnimated"));

  system.clear_scene_data(mixed_scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(mixed_stage.c_str(), false, false);
  if (!system_was_initialized) {
    USDDirectSystem::shutdown();
  }
}
DRAW_TEST(usd_direct_animation_fixtures_route_structural_background_jobs)

static void test_usd_direct_animation_fixture_instancer_prototype_deforms_follow_playhead()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_instancer_prototype.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 1);
  Scene *scene = scene_source.scene;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance *prototype = draw_instance_find_path(
      instances, "/World/Instancer/Prototypes/AnimatedProto");
  ASSERT_NE(prototype, nullptr);
  EXPECT_EQ(prototype->animation_flags, USD_PRIM_ANIMATION_INSTANCER | USD_PRIM_ANIMATION_POINTS);
  ASSERT_EQ(prototype->instance_transforms.size(), 2);
  EXPECT_NEAR(prototype->instance_transforms[0].location().x, 1.0f, 0.0001f);
  EXPECT_NEAR(prototype->instance_transforms[1].location().x, 3.0f, 0.0001f);
  GeometryData *frame_1_geometry = prototype->geometry;
  ASSERT_NE(frame_1_geometry, nullptr);
  EXPECT_NEAR(frame_1_geometry->bounds_center.y, 0.5f, 0.0001f);

  scene->r.cfra = 2;
  const USDPerFrameDispatchStats stats = direct_draw.debug_resample_animated_for_frame(
      scene, scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_EQ(stats.async_count, 0);
  EXPECT_TRUE(stats.content_changed);

  instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  prototype = draw_instance_find_path(instances, "/World/Instancer/Prototypes/AnimatedProto");
  ASSERT_NE(prototype, nullptr);
  ASSERT_EQ(prototype->instance_transforms.size(), 2);
  EXPECT_NEAR(prototype->instance_transforms[0].location().x, 10.0f, 0.0001f);
  EXPECT_NEAR(prototype->instance_transforms[1].location().x, 30.0f, 0.0001f);
  ASSERT_NE(prototype->geometry, nullptr);
  EXPECT_EQ(prototype->geometry_key.time_code, pxr::UsdTimeCode(2.0));
  EXPECT_NEAR(prototype->geometry->bounds_center.y, 1.5f, 0.0001f);
  EXPECT_NEAR(prototype->geometry->bounds_half_extent.y, 1.5f, 0.0001f);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_animation_fixture_instancer_prototype_deforms_follow_playhead)

static void test_usd_direct_animation_fixture_timeline_mapping_modes_and_holds()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_fps_mismatch_48tcps.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 0);
  Scene *scene = scene_source.scene;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance *sample = draw_instance_find_path(instances, "/World/HalfSecondSamples");
  ASSERT_NE(sample, nullptr);
  EXPECT_EQ(sample->animation_flags, USD_PRIM_ANIMATION_XFORM);
  EXPECT_NEAR(sample->transform.location().x, 0.0f, 0.0001f);

  scene_source.importer->time_mapping.mode = USD_TIME_MAPPING_MODE_FRAME;
  scene_source.importer->time_mapping.frame_offset = 2.0f;
  scene_source.importer->time_mapping.speed = 2.0f;
  scene->r.cfra = 23;
  instances = source_instances(direct_draw, scene);
  sample = draw_instance_find_path(instances, "/World/HalfSecondSamples");
  ASSERT_NE(sample, nullptr);
  EXPECT_NEAR(sample->transform.location().x, 2.0f, 0.0001f);

  scene_source.importer->time_mapping.mode = USD_TIME_MAPPING_MODE_SECONDS;
  scene_source.importer->time_mapping.frame_offset = 0.0f;
  scene_source.importer->time_mapping.speed = 1.0f;
  scene->r.cfra = 48;
  instances = source_instances(direct_draw, scene);
  sample = draw_instance_find_path(instances, "/World/HalfSecondSamples");
  ASSERT_NE(sample, nullptr);
  EXPECT_NEAR(sample->transform.location().x, 4.0f, 0.0001f);

  scene_source.importer->time_mapping.mode = USD_TIME_MAPPING_MODE_FRAME;
  scene_source.importer->time_mapping.flag = USD_TIME_MAPPING_USE_OVERRIDE;
  scene_source.importer->time_mapping.override_frame = 0.0f;
  scene_source.importer->time_mapping.frame_offset = 100.0f;
  scene_source.importer->time_mapping.speed = 100.0f;
  scene->r.cfra = 48;
  instances = source_instances(direct_draw, scene);
  sample = draw_instance_find_path(instances, "/World/HalfSecondSamples");
  ASSERT_NE(sample, nullptr);
  EXPECT_NEAR(sample->transform.location().x, 0.0f, 0.0001f);

  scene_source.importer->time_mapping.flag = 0;
  scene_source.importer->time_mapping.frame_offset = 0.0f;
  scene_source.importer->time_mapping.speed = 1.0f;
  scene->r.cfra = 1000;
  instances = source_instances(direct_draw, scene);
  sample = draw_instance_find_path(instances, "/World/HalfSecondSamples");
  ASSERT_NE(sample, nullptr);
  EXPECT_NEAR(sample->transform.location().x, 4.0f, 0.0001f);

  scene->r.cfra = 1001;
  instances = source_instances(direct_draw, scene);
  sample = draw_instance_find_path(instances, "/World/HalfSecondSamples");
  ASSERT_NE(sample, nullptr);
  EXPECT_NEAR(sample->transform.location().x, 4.0f, 0.0001f);

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_animation_fixture_timeline_mapping_modes_and_holds)

static void test_usd_direct_animation_value_clip_fixture_follows_mapping()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_value_clip_xforms.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct value-clip fixture not found: " << stage_path;
    return;
  }

  pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(stage_path);
  ASSERT_TRUE(stage);
  EXPECT_TRUE(stage->GetPrimAtPath(pxr::SdfPath("/World")).HasMetadata(pxr::TfToken("clips")));

  SceneCollectionFixture scene_source(stage_path, 0);
  Scene *scene = scene_source.scene;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  auto expect_clip_cube_x = [&](const float expected_x) {
    Span<DrawInstance> instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
    const DrawInstance *clip_cube = draw_instance_find_path(instances, "/World/ClipCube");
    ASSERT_NE(clip_cube, nullptr);
    EXPECT_EQ(clip_cube->animation_flags, USD_PRIM_ANIMATION_XFORM);
    EXPECT_NEAR(clip_cube->transform.location().x, expected_x, 0.0001f);
    ASSERT_NE(clip_cube->geometry, nullptr);
  };

  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  expect_clip_cube_x(0.0f);

  scene->r.cfra = 6;
  USDPerFrameDispatchStats stats = direct_draw.debug_resample_animated_for_frame(scene,
                                                                                 scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_EQ(stats.async_count, 0);
  expect_clip_cube_x(1.0f);

  scene->r.cfra = 12;
  stats = direct_draw.debug_resample_animated_for_frame(scene, scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_EQ(stats.async_count, 0);
  expect_clip_cube_x(10.0f);

  scene_source.importer->time_mapping.mode = USD_TIME_MAPPING_MODE_SECONDS;
  scene->r.cfra = 6;
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  expect_clip_cube_x(10.0f);

  scene->r.cfra = 12;
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  expect_clip_cube_x(20.0f);

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_animation_value_clip_fixture_follows_mapping)

static void test_usd_direct_animation_robustness_edge_cases_and_setting_changes()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const bool system_was_initialized = USDDirectSystem::is_initialized();
  if (!system_was_initialized) {
    USDDirectSystem::initialize();
  }
  USDDirectSystem &system = USDDirectSystem::get_instance();
  USDDirectDraw *direct_draw = system.get_provider();
  ASSERT_NE(direct_draw, nullptr);

  const std::string stage_path = create_robust_animation_edge_case_stage();
  const std::string replacement_stage = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_points_constant_topology.usda");
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str()) ||
      !BLI_is_file(replacement_stage.c_str()))
  {
    if (!system_was_initialized) {
      USDDirectSystem::shutdown();
    }
    GTEST_SKIP() << "Unable to create USD Direct animation robustness stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 1);
  Scene *scene = scene_source.scene;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  Span<DrawInstance> instances = source_instances(*direct_draw, scene);
  ASSERT_EQ(instances.size(), 3);
  const DrawInstance *sparse = draw_instance_find_path(instances, "/World/SparseXform");
  const DrawInstance *empty = draw_instance_find_path(instances, "/World/EmptyAtFrame");
  const DrawInstance *malformed = draw_instance_find_path(instances, "/World/MalformedAtFrame");
  ASSERT_NE(sparse, nullptr);
  ASSERT_NE(empty, nullptr);
  ASSERT_NE(malformed, nullptr);
  EXPECT_EQ(sparse->animation_flags, USD_PRIM_ANIMATION_XFORM);
  EXPECT_NE(empty->animation_flags & USD_PRIM_ANIMATION_TOPOLOGY, 0u);
  EXPECT_NE(malformed->animation_flags & USD_PRIM_ANIMATION_TOPOLOGY, 0u);
  EXPECT_NEAR(sparse->transform.location().x, 1.0f, 0.0001f);

  scene->r.cfra = 2;
  USDPerFrameDispatchStats stats = direct_draw->debug_resample_animated_for_frame(scene,
                                                                                  scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_EQ(stats.async_count, 2);
  EXPECT_TRUE(system.has_pending_job_request(scene, USDSourceKey{scene_source.collection}));
  instances = direct_draw->debug_cached_stage_instances_for_scene(scene);
  sparse = draw_instance_find_path(instances, "/World/SparseXform");
  ASSERT_NE(sparse, nullptr);
  EXPECT_NEAR(sparse->transform.location().x, 2.0f, 0.0001f)
      << "Missing exact xform sample should resolve through USD interpolation";

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "/World/EmptyAtFrame", pxr::UsdTimeCode(2.0)));
  EXPECT_TRUE(reader.get_meshes().is_empty());
  ASSERT_TRUE(reader.load_stage(stage_path, "/World/MalformedAtFrame", pxr::UsdTimeCode(2.0)));
  EXPECT_TRUE(reader.get_meshes().is_empty());

  scene_source.set_stage_filepath(replacement_stage);
  scene->r.cfra = 1;
  instances = source_instances(*direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  EXPECT_NE(draw_instance_find_path(instances, "/World/ConstantTopologyDeform"), nullptr);

  system.clear_scene_data(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
  if (!system_was_initialized) {
    USDDirectSystem::shutdown();
  }
}
DRAW_TEST(usd_direct_animation_robustness_edge_cases_and_setting_changes)

static void test_usd_direct_targeted_empty_topology_removes_stale_geometry()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_topology_disappearing_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD disappearing topology test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance *instance = draw_instance_find_path(instances, "/World/VanishingTopology");
  ASSERT_NE(instance, nullptr);
  EXPECT_EQ(instance->animation_flags, USD_PRIM_ANIMATION_TOPOLOGY);
  const pxr::UsdTimeCode record_time = instance->last_sampled_time_code;

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "/World/VanishingTopology", pxr::UsdTimeCode(2.0)));
  EXPECT_TRUE(reader.get_meshes().is_empty());

  const Vector<std::string> live_paths;
  EXPECT_TRUE(
      direct_draw.remove_stale_async_geometry_for_scene(scene,
                                                        "/World/VanishingTopology",
                                                        live_paths.as_span(),
                                                        USDSourceKey{scene_source.collection},
                                                        record_time));
  instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  EXPECT_TRUE(instances.is_empty());

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_targeted_empty_topology_removes_stale_geometry)

static void test_usd_direct_sync_points_animation_uses_time_keyed_cache()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_constant_topology_points_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD constant-topology points test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  const Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance &instance = instances.first();
  EXPECT_EQ(instance.animation_flags, USD_PRIM_ANIMATION_POINTS);
  GeometryData *frame_1_geometry = instance.geometry;
  ASSERT_NE(frame_1_geometry, nullptr);
  EXPECT_EQ(instance.geometry_key.time_code, pxr::UsdTimeCode(1.0));
  EXPECT_NEAR(frame_1_geometry->bounds_center.y, 0.5f, 0.0001f);
  EXPECT_NEAR(frame_1_geometry->bounds_half_extent.y, 0.5f, 0.0001f);

  scene->r.cfra = 2;
  USDPerFrameDispatchStats stats = direct_draw.debug_resample_animated_for_frame(scene,
                                                                                 scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.static_skipped, 0);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_EQ(stats.async_count, 0);
  EXPECT_TRUE(stats.content_changed);
  Span<DrawInstance> cached_instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  ASSERT_EQ(cached_instances.size(), 1);
  const DrawInstance &frame_2_instance = cached_instances.first();
  GeometryData *frame_2_geometry = frame_2_instance.geometry;
  ASSERT_NE(frame_2_geometry, nullptr);
  EXPECT_EQ(frame_2_instance.geometry_key.time_code, pxr::UsdTimeCode(2.0));
  EXPECT_EQ(frame_2_geometry->vertex_count, 3);
  EXPECT_EQ(frame_2_geometry->index_count, 3);
  EXPECT_NEAR(frame_2_geometry->bounds_center.y, 1.0f, 0.0001f);
  EXPECT_NEAR(frame_2_geometry->bounds_half_extent.y, 1.0f, 0.0001f);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  stats = direct_draw.debug_resample_animated_for_frame(scene, scene->r.cfra);
  EXPECT_TRUE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 0);
  EXPECT_FALSE(stats.content_changed);

  scene->r.cfra = 1;
  stats = direct_draw.debug_resample_animated_for_frame(scene, scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 1);
  EXPECT_TRUE(stats.content_changed);
  cached_instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  ASSERT_EQ(cached_instances.size(), 1);
  EXPECT_EQ(cached_instances.first().geometry_key.time_code, pxr::UsdTimeCode(1.0));
  ASSERT_NE(cached_instances.first().geometry, nullptr);
  EXPECT_NEAR(cached_instances.first().geometry->bounds_center.y, 0.5f, 0.0001f);
  EXPECT_NEAR(cached_instances.first().geometry->bounds_half_extent.y, 0.5f, 0.0001f);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);

  /* USDSkel deformation follows the same time-keyed update path. */
  const std::string skel_stage_path = create_usdskel_deformation_stage();
  if (skel_stage_path.empty() || !BLI_is_file(skel_stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD Skel deformation test stage";
    return;
  }

  SceneCollectionFixture skel_scene_source(skel_stage_path);
  Scene *skel_scene = skel_scene_source.scene;

  USDDirectDraw skel_draw;
  Span<DrawInstance> skel_instances = source_instances(skel_draw, skel_scene);
  ASSERT_EQ(skel_instances.size(), 3);
  const DrawInstance *skin_a = draw_instance_find_path(skel_instances, "/World/SkinA");
  ASSERT_NE(skin_a, nullptr);
  EXPECT_NE(skin_a->animation_flags & USD_PRIM_ANIMATION_SKEL_DEFORMED, 0u);
  ASSERT_NE(skin_a->geometry, nullptr);
  EXPECT_EQ(skin_a->geometry_key.time_code, pxr::UsdTimeCode(1.0));
  EXPECT_NEAR(skin_a->geometry->bounds_center.y, 0.5f, 0.0001f);
  EXPECT_NEAR(skin_a->geometry->bounds_half_extent.y, 0.5f, 0.0001f);

  skel_scene->r.cfra = 2;
  stats = skel_draw.debug_resample_animated_for_frame(skel_scene, skel_scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.static_skipped, 0);
  EXPECT_EQ(stats.sync_count, 3);
  EXPECT_EQ(stats.async_count, 0);
  EXPECT_TRUE(stats.content_changed);
  skel_instances = skel_draw.debug_cached_stage_instances_for_scene(skel_scene);
  ASSERT_EQ(skel_instances.size(), 3);
  skin_a = draw_instance_find_path(skel_instances, "/World/SkinA");
  ASSERT_NE(skin_a, nullptr);
  ASSERT_NE(skin_a->geometry, nullptr);
  EXPECT_EQ(skin_a->geometry_key.time_code, pxr::UsdTimeCode(2.0));
  EXPECT_NEAR(skin_a->geometry->bounds_center.y, 2.5f, 0.0001f);
  EXPECT_NEAR(skin_a->geometry->bounds_half_extent.y, 0.5f, 0.0001f);

  skel_scene->r.cfra = 1;
  stats = skel_draw.debug_resample_animated_for_frame(skel_scene, skel_scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.sync_count, 3);
  EXPECT_TRUE(stats.content_changed);
  skel_instances = skel_draw.debug_cached_stage_instances_for_scene(skel_scene);
  skin_a = draw_instance_find_path(skel_instances, "/World/SkinA");
  ASSERT_NE(skin_a, nullptr);
  ASSERT_NE(skin_a->geometry, nullptr);
  EXPECT_EQ(skin_a->geometry_key.time_code, pxr::UsdTimeCode(1.0));
  EXPECT_NEAR(skin_a->geometry->bounds_center.y, 0.5f, 0.0001f);

  skel_draw.clear_scene(skel_scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(skel_stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_sync_points_animation_uses_time_keyed_cache)

static void test_usd_direct_anim_topology_cache_grows_shrinks_and_keys_by_time()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  /* User-delivered topology-changing-over-time geometry cache. A strip of unit quads growing along
   * +X. Column j sits at x=j with bottom vert (j,0,0) at index 2j and top vert (j,1,0) at index
   * 2j+1; quad k spans columns k..k+1. For n quads there are 2*(n+1) verts and n faces; each quad
   * triangulates to 6 indices so index_count == 6*n. Per-frame quad count n
   * (startTimeCode=1, endTimeCode=50): frames 1..20 grow (n=frame), 21..39 shrink (n=40-frame),
   * 40..50 regrow (n=frame-38). Normals are NOT authored, so the geometry processor recomputes
   * point normals from the per-frame positions. */
  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_topology_cache.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct topology-cache fixture not found: " << stage_path;
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 1);
  Scene *scene = scene_source.scene;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDStageReader reader;
  USDGeometryProcessor processor;
  USDDirectDraw direct_draw;
  const USDSourceKey source{scene_source.collection};

  /* Geometry for n quads: verts = 2*(n+1), index_count = 6*n; x spans [0, n] so the AABB center is
   * (n/2, 0.5, 0) with half-extent (n/2, 0.5, 0). */
  const auto verts_for_quads = [](const int n) { return 2 * (n + 1); };
  const auto indices_for_quads = [](const int n) { return 6 * n; };

  /* Drive the per-frame topology adoption the same way the background-job chunk does for an
   * async-routed topology prim: read the mesh at the target time, build its time-keyed cache key,
   * and adopt it as a replacement via adopt_mesh_for_source (which rekeys+reuses on shrink/equal
   * and reallocates on grow). Returns the live DrawInstance after adoption. */
  const auto adopt_frame = [&](const int frame) -> const DrawInstance * {
    EXPECT_TRUE(
        reader.load_stage(stage_path, "/World/TopologyCache", pxr::UsdTimeCode(double(frame))))
        << "frame " << frame;
    EXPECT_EQ(reader.get_meshes().size(), 1) << "frame " << frame;
    if (reader.get_meshes().size() != 1) {
      return nullptr;
    }
    const MeshData &mesh = reader.get_meshes().first();
    /* Per-frame normals: the fixture authors no normals, so the reader carries none and the
     * processor recomputes point normals from the deformed positions for this exact topology. */
    EXPECT_TRUE(mesh.normals.is_empty())
        << "frame " << frame << ": unauthored normals must not be carried across topology change";
    EXPECT_EQ(mesh.normal_domain, GeometryAttributeDomain::Point) << "frame " << frame;
    const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
        stage_path, "", "/World", pxr::UsdTimeCode(double(frame)), mesh);
    scene->r.cfra = frame;
    EXPECT_TRUE(direct_draw.adopt_mesh_for_source(
        scene,
        source,
        key,
        mesh,
        [&]() { return processor.process_mesh(mesh); },
        nullptr,
        []() { return MaterialData(); },
        frame,
        pxr::UsdTimeCode(double(frame)),
        true))
        << "frame " << frame;
    const Span<DrawInstance> cached = direct_draw.debug_cached_stage_instances_for_scene(scene);
    return draw_instance_find_path(cached, "/World/TopologyCache");
  };

  /* Frame 1 (n=1): single quad, classified as a topology animation routed to the async path. */
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance *instance = draw_instance_find_path(instances, "/World/TopologyCache");
  ASSERT_NE(instance, nullptr);
  EXPECT_EQ(instance->animation_flags, USD_PRIM_ANIMATION_TOPOLOGY);
  EXPECT_EQ(instance->async_update_prim_path, "/World/TopologyCache");
  EXPECT_EQ(usd_per_frame_dispatch_route_for_flags(instance->animation_flags),
            USDPerFrameDispatchRoute::Async);
  GeometryData *frame_1_geometry = instance->geometry;
  ASSERT_NE(frame_1_geometry, nullptr);
  EXPECT_EQ(frame_1_geometry->vertex_count, verts_for_quads(1));
  EXPECT_EQ(frame_1_geometry->index_count, indices_for_quads(1));
  EXPECT_NEAR(frame_1_geometry->bounds_center.x, 0.5f, 0.0001f);
  EXPECT_NEAR(frame_1_geometry->bounds_center.y, 0.5f, 0.0001f);
  EXPECT_NEAR(frame_1_geometry->bounds_half_extent.x, 0.5f, 0.0001f);
  EXPECT_NEAR(frame_1_geometry->bounds_half_extent.y, 0.5f, 0.0001f);
  EXPECT_EQ(instance->geometry_key.time_code, pxr::UsdTimeCode(1.0));
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  /* Growth: frame 2 (n=2) has a larger topology than frame 1. */
  instance = adopt_frame(2);
  ASSERT_NE(instance, nullptr);
  EXPECT_EQ(instance->animation_flags, USD_PRIM_ANIMATION_TOPOLOGY);
  ASSERT_NE(instance->geometry, nullptr);
  EXPECT_EQ(instance->geometry->vertex_count, verts_for_quads(2));
  EXPECT_EQ(instance->geometry->index_count, indices_for_quads(2));
  EXPECT_NEAR(instance->geometry->bounds_center.x, 1.0f, 0.0001f);
  EXPECT_NEAR(instance->geometry->bounds_half_extent.x, 1.0f, 0.0001f);
  EXPECT_EQ(instance->geometry_key.time_code, pxr::UsdTimeCode(2.0));

  /* Grow to the maximum topology (frame 20, n=20). */
  instance = adopt_frame(20);
  ASSERT_NE(instance, nullptr);
  ASSERT_NE(instance->geometry, nullptr);
  EXPECT_EQ(instance->geometry->vertex_count, verts_for_quads(20));
  EXPECT_EQ(instance->geometry->index_count, indices_for_quads(20));
  EXPECT_NEAR(instance->geometry->bounds_center.x, 10.0f, 0.0001f);
  EXPECT_NEAR(instance->geometry->bounds_half_extent.x, 10.0f, 0.0001f);
  /* Still a single reference after all the growth. */
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  /* Shrink: frame 39 (n=1) is much smaller; the vertex/index counts drop to the smaller
   * topology. */
  instance = adopt_frame(39);
  ASSERT_NE(instance, nullptr);
  ASSERT_NE(instance->geometry, nullptr);
  EXPECT_EQ(instance->geometry->vertex_count, verts_for_quads(1));
  EXPECT_EQ(instance->geometry->index_count, indices_for_quads(1));
  /* Per-frame bounds recompute back to the small extent for culling correctness. */
  EXPECT_NEAR(instance->geometry->bounds_center.x, 0.5f, 0.0001f);
  EXPECT_NEAR(instance->geometry->bounds_half_extent.x, 0.5f, 0.0001f);
  EXPECT_EQ(instance->geometry_key.time_code, pxr::UsdTimeCode(39.0));

  /* Regrow (frame 50, n=12): active counts rise again, bounds track the new extent. */
  instance = adopt_frame(50);
  ASSERT_NE(instance, nullptr);
  ASSERT_NE(instance->geometry, nullptr);
  EXPECT_EQ(instance->geometry->vertex_count, verts_for_quads(12));
  EXPECT_EQ(instance->geometry->index_count, indices_for_quads(12));
  EXPECT_NEAR(instance->geometry->bounds_center.x, 6.0f, 0.0001f);
  EXPECT_NEAR(instance->geometry->bounds_half_extent.x, 6.0f, 0.0001f);
  EXPECT_EQ(instance->geometry_key.time_code, pxr::UsdTimeCode(50.0));

  /* Longer playback: scrub every authored frame. */
  for (int frame = 1; frame <= 50; frame++) {
    instance = adopt_frame(frame);
    ASSERT_NE(instance, nullptr) << frame;
    ASSERT_NE(instance->geometry, nullptr) << frame;
    int n = 0;
    if (frame <= 20) {
      n = frame;
    }
    else if (frame <= 39) {
      n = 40 - frame;
    }
    else {
      n = frame - 38;
    }
    EXPECT_EQ(instance->geometry->vertex_count, verts_for_quads(n)) << frame;
    EXPECT_EQ(instance->geometry->index_count, indices_for_quads(n)) << frame;
    EXPECT_NEAR(instance->geometry->bounds_center.x, float(n) * 0.5f, 0.001f) << frame;
    EXPECT_NEAR(instance->geometry->bounds_half_extent.x, float(n) * 0.5f, 0.001f) << frame;
    EXPECT_EQ(instance->geometry_key.time_code, pxr::UsdTimeCode(double(frame))) << frame;
  }
  /* Still a single reference after full playback. */
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  /* Scrub-back: jumping back to an earlier (smaller) topology frame re-reads that frame's geometry
   * and recomputes its bounds. */
  instance = adopt_frame(5);
  ASSERT_NE(instance, nullptr);
  ASSERT_NE(instance->geometry, nullptr);
  EXPECT_EQ(instance->geometry->vertex_count, verts_for_quads(5));
  EXPECT_EQ(instance->geometry->index_count, indices_for_quads(5));
  EXPECT_NEAR(instance->geometry->bounds_center.x, 2.5f, 0.0001f);
  EXPECT_NEAR(instance->geometry->bounds_half_extent.x, 2.5f, 0.0001f);
  EXPECT_EQ(instance->geometry_key.time_code, pxr::UsdTimeCode(5.0));
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  /* Clean teardown: the single topology reference is released. */
  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_anim_topology_cache_grows_shrinks_and_keys_by_time)

static void test_usd_direct_anim_blendshape_only_deforms_without_joints()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_blendshape_only.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  const char *mesh_paths[] = {"/World/JointlessSkin", "/World/StaticJointSkin"};

  USDStageReader reader;

  /* Frame 1: blend-shape weight 0, both meshes at rest. */
  ASSERT_TRUE(reader.load_stage(stage_path, "/World", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load blend-shape-only fixture at frame 1";
  for (const char *mesh_path : mesh_paths) {
    const MeshData *mesh = reader_find_mesh_path(reader, mesh_path);
    ASSERT_NE(mesh, nullptr) << mesh_path;
    EXPECT_NE(mesh->animation_flags & USD_PRIM_ANIMATION_SKEL_DEFORMED, 0u) << mesh_path;
    ASSERT_EQ(mesh->positions.size(), 3) << mesh_path;
    EXPECT_NEAR(mesh->positions[2].x, 0.0f, 0.0001f) << mesh_path;
    EXPECT_NEAR(mesh->positions[2].y, 2.0f, 0.0001f) << mesh_path;
    EXPECT_NEAR(mesh->positions[2].z, 0.0f, 0.0001f) << mesh_path;
    /* Deform path drops authored normals so the processor recomputes them from positions. */
    EXPECT_TRUE(mesh->normals.is_empty()) << mesh_path;
    EXPECT_EQ(mesh->normal_domain, GeometryAttributeDomain::Point) << mesh_path;
  }

  /* Frame 2: blend-shape weight 1. Point index 2 lifts by (0,0,2), tilting the face. Joint motion
   * is absent (jointless skeleton) or identity (static joint), so the blend-shape result must
   * survive to the output for both meshes. */
  ASSERT_TRUE(reader.load_stage(stage_path, "/World", pxr::UsdTimeCode(2.0)))
      << "USDStageReader failed to load blend-shape-only fixture at frame 2";
  for (const char *mesh_path : mesh_paths) {
    const MeshData *mesh = reader_find_mesh_path(reader, mesh_path);
    ASSERT_NE(mesh, nullptr) << mesh_path;
    ASSERT_EQ(mesh->positions.size(), 3) << mesh_path;
    EXPECT_NEAR(mesh->positions[0].x, 0.0f, 0.0001f) << mesh_path;
    EXPECT_NEAR(mesh->positions[0].y, 0.0f, 0.0001f) << mesh_path;
    EXPECT_NEAR(mesh->positions[1].x, 2.0f, 0.0001f) << mesh_path;
    EXPECT_NEAR(mesh->positions[2].y, 2.0f, 0.0001f) << mesh_path;
    EXPECT_NEAR(mesh->positions[2].z, 2.0f, 0.0001f)
        << "Blend-shape offset must reach the output without joint motion: " << mesh_path;

    /* Stale authored normals are cleared so they are recomputed from the deformed positions. */
    EXPECT_TRUE(mesh->normals.is_empty()) << mesh_path;
    EXPECT_EQ(mesh->normal_domain, GeometryAttributeDomain::Point) << mesh_path;
  }
}
DRAW_TEST(usd_direct_anim_blendshape_only_deforms_without_joints)

static void test_usd_direct_anim_blendshape_skel_combined_follows_playhead()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_blendshape_skel.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  USDStageReader reader;

  /* Frame 1: blend-shape weight 0, joint at rest -> mesh sits at its bind pose. */
  ASSERT_TRUE(reader.load_stage(stage_path, "/World", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load combined blendshape+skel fixture at frame 1";
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/CombinedSkin");
  ASSERT_NE(mesh, nullptr);
  EXPECT_NE(mesh->animation_flags & USD_PRIM_ANIMATION_SKEL_DEFORMED, 0u);
  ASSERT_EQ(mesh->positions.size(), 3);
  EXPECT_NEAR(mesh->positions[0].x, 0.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[0].y, 0.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[0].z, 0.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[1].x, 2.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[2].x, 0.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[2].y, 2.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[2].z, 0.0f, 0.0001f);
  /* Deform path drops authored normals so the processor recomputes them from positions. */
  EXPECT_TRUE(mesh->normals.is_empty());
  EXPECT_EQ(mesh->normal_domain, GeometryAttributeDomain::Point);

  /* Frame 2: blend-shape weight 1 AND joint motion (90 deg about +X, translate +5 in X). The
   * blend shape lifts point 2 by (0,0,2) at the bind pose, then the skinning matrix transforms
   * the offset point. Predicted output (offset-then-skin):
   *   point 0: (0,0,0)            -> (5,0,0)
   *   point 1: (2,0,0)            -> (7,0,0)
   *   point 2: (0,2,0)+(0,0,2)    -> (0,2,2) --R_x90--> (0,-2,2) --+T--> (5,-2,2)
   * A swapped (skin-then-offset) order would land point 2 at (5,0,4); the z/y asserts pin it. */
  ASSERT_TRUE(reader.load_stage(stage_path, "/World", pxr::UsdTimeCode(2.0)))
      << "USDStageReader failed to load combined blendshape+skel fixture at frame 2";
  mesh = reader_find_mesh_path(reader, "/World/CombinedSkin");
  ASSERT_NE(mesh, nullptr);
  ASSERT_EQ(mesh->positions.size(), 3);
  EXPECT_NEAR(mesh->positions[0].x, 5.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[0].y, 0.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[0].z, 0.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[1].x, 7.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[1].y, 0.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[1].z, 0.0f, 0.0001f);
  /* The order-pinning assertion: offset-then-skin lands point 2 at (5,-2,2). */
  EXPECT_NEAR(mesh->positions[2].x, 5.0f, 0.0001f);
  EXPECT_NEAR(mesh->positions[2].y, -2.0f, 0.0001f)
      << "Combined deform must apply blend shape before skinning (offset-then-skin)";
  EXPECT_NEAR(mesh->positions[2].z, 2.0f, 0.0001f)
      << "Combined deform must apply blend shape before skinning (offset-then-skin)";
  /* Distinguish from the swapped order, which would place point 2 at (5,0,4). */
  EXPECT_GT(std::abs(mesh->positions[2].z - 4.0f), 0.5f)
      << "Skin-then-offset would lift point 2 to z=4; order is pinned to blend-before-skin";

  /* Authored bind-pose normals are dropped so they are recomputed from the deformed positions. */
  EXPECT_TRUE(mesh->normals.is_empty());
  EXPECT_EQ(mesh->normal_domain, GeometryAttributeDomain::Point);

  /* The combined deform must flow through the constant-topology fast path (time-keyed cache),
   * scrubbing to frame 2 updates the live GeometryData in place,
   * scrubbing back to frame 1 reuses the cached frame-1 skinned result. */
  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  const DrawInstance *combined = draw_instance_find_path(instances, "/World/CombinedSkin");
  ASSERT_NE(combined, nullptr);
  EXPECT_NE(combined->animation_flags & USD_PRIM_ANIMATION_SKEL_DEFORMED, 0u);
  ASSERT_NE(combined->geometry, nullptr);
  EXPECT_EQ(combined->geometry_key.time_code, pxr::UsdTimeCode(1.0));

  scene->r.cfra = 2;
  USDPerFrameDispatchStats stats = direct_draw.debug_resample_animated_for_frame(scene,
                                                                                 scene->r.cfra);
  EXPECT_FALSE(stats.skipped_unchanged_time);
  EXPECT_EQ(stats.async_count, 0)
      << "Constant-topology combined deform must use the sync fast path";
  EXPECT_GE(stats.sync_count, 1);
  EXPECT_TRUE(stats.content_changed);

  instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  combined = draw_instance_find_path(instances, "/World/CombinedSkin");
  ASSERT_NE(combined, nullptr);
  ASSERT_NE(combined->geometry, nullptr);
  EXPECT_EQ(combined->geometry_key.time_code, pxr::UsdTimeCode(2.0));

  scene->r.cfra = 1;
  stats = direct_draw.debug_resample_animated_for_frame(scene, scene->r.cfra);
  EXPECT_TRUE(stats.content_changed);
  instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  combined = draw_instance_find_path(instances, "/World/CombinedSkin");
  ASSERT_NE(combined, nullptr);
  ASSERT_NE(combined->geometry, nullptr);
  EXPECT_EQ(combined->geometry_key.time_code, pxr::UsdTimeCode(1.0))
      << "Scrubbing back should reuse the cached frame-1 combined-deform result";

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_anim_blendshape_skel_combined_follows_playhead)

static void test_usd_stage_reader_applies_stage_up_axis()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_y_up_stage("y_up_stage.usda");
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD Y-up test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path)) << "USDStageReader failed to load Y-up stage";

  const Vector<MeshData> &meshes = reader.get_meshes();
  ASSERT_EQ(meshes.size(), 1);
  expect_y_up_mesh_transform_corrected(meshes.first().transform);

  /* A sampled time code must correct the up axis too. */
  USDStageReader enumeration_reader;
  ASSERT_TRUE(enumeration_reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load Y-up stage";
  const Vector<MeshData> &enumerated_meshes = enumeration_reader.get_meshes();
  ASSERT_EQ(enumerated_meshes.size(), 1);
  expect_y_up_mesh_transform_corrected(enumerated_meshes.first().transform);

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_applies_stage_up_axis)

/* The reader stays in stage units: the importer's root scale is applied at draw time. */
static void test_usd_stage_reader_keeps_stage_units()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#else
  const std::string stage_path = usd_direct_temp_stage_path("centimeter_units.usda");
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }
  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    GTEST_SKIP() << "Unable to create USD centimeter test stage";
    return;
  }

  pxr::UsdGeomSetStageMetersPerUnit(stage, 0.01);
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());
  pxr::UsdGeomMesh mesh = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Mesh"), pxr::GfVec3f(0.2f, 0.6f, 0.9f));
  pxr::UsdGeomXformable(mesh.GetPrim()).AddTranslateOp().Set(pxr::GfVec3d(0.0, 0.0, 200.0));
  stage->GetRootLayer()->Save();

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path));
  ASSERT_EQ(reader.get_meshes().size(), 1);
  const float4x4 &transform = reader.get_meshes().first().transform;
  EXPECT_NEAR(transform.location().z, 200.0f, 0.0001f);
  EXPECT_NEAR(transform.x_axis().x, 1.0f, 0.0001f);
  EXPECT_NEAR(transform.y_axis().y, 1.0f, 0.0001f);
  EXPECT_NEAR(transform.z_axis().z, 1.0f, 0.0001f);
  EXPECT_DOUBLE_EQ(reader.stage_time_metadata().meters_per_unit, 0.01);

  BLI_delete(stage_path.c_str(), false, false);
#endif
}
DRAW_TEST(usd_stage_reader_keeps_stage_units)

static void test_usd_stage_reader_prim_index()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_stage_path();
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD test asset not found: " << stage_path;
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage_prim_index(stage_path)) << "USDStageReader failed to index stage";

  EXPECT_EQ(reader.get_default_prim_path(), "/World");
  EXPECT_GE(reader.get_prim_paths().size(), 7);
  ASSERT_FALSE(reader.get_prim_paths().is_empty());
  EXPECT_EQ(reader.get_prim_paths().first(), "/World");

  bool found_plane = false;
  bool found_nested_plane = false;
  bool found_pseudo_root = false;
  for (const std::string &path : reader.get_prim_paths()) {
    found_plane |= path == "/World/Plane/Plane";
    found_nested_plane |= path == "/World/Empty/Plane_002/Plane_002";
    found_pseudo_root |= path == "/";
  }

  EXPECT_TRUE(found_plane);
  EXPECT_TRUE(found_nested_plane);
  EXPECT_FALSE(found_pseudo_root);
}
DRAW_TEST(usd_stage_reader_prim_index)

static void test_usd_stage_reader_reports_load_errors()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  USDStageReader reader;
  const std::string missing_stage = usd_direct_temp_stage_path("missing_stage.usda");
  if (BLI_exists(missing_stage.c_str())) {
    BLI_delete(missing_stage.c_str(), false, false);
  }

  EXPECT_FALSE(reader.load_stage(missing_stage));
  EXPECT_EQ(reader.last_error_state(), USD_DIRECT_ERROR_FILE_NOT_FOUND);

  const std::string invalid_stage = create_parse_error_stage();
  ASSERT_FALSE(invalid_stage.empty());
  ASSERT_TRUE(BLI_is_file(invalid_stage.c_str()));

  EXPECT_FALSE(reader.load_stage(invalid_stage));
  EXPECT_EQ(reader.last_error_state(), USD_DIRECT_ERROR_PARSE_ERROR);

  const std::string valid_stage = test_usd_stage_path();
  if (!BLI_is_file(valid_stage.c_str())) {
    GTEST_SKIP() << "USD test asset not found: " << valid_stage;
    return;
  }

  ASSERT_TRUE(reader.load_stage(valid_stage));
  EXPECT_EQ(reader.last_error_state(), USD_DIRECT_ERROR_NONE);

  BLI_delete(invalid_stage.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_reports_load_errors)

static void test_usd_direct_missing_data_fallbacks()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_missing_data_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD missing-data test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load missing-data stage";
  EXPECT_EQ(reader.get_meshes().size(), 1);
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/NoNormalsOrUVs"));
  EXPECT_FALSE(reader_has_mesh_path(reader, "/World/MissingPositions"));

  const MeshData &mesh = reader.get_meshes().first();
  EXPECT_TRUE(mesh.normals.is_empty());
  EXPECT_TRUE(mesh.uvs.is_empty());

  USDGeometryProcessor processor;
  GeometryData *geom = processor.process_mesh(mesh.positions.as_span(),
                                              mesh.normals.as_span(),
                                              mesh.uvs.as_span(),
                                              mesh.indices.as_span(),
                                              mesh.normal_domain,
                                              mesh.uv_domain);
  ASSERT_NE(geom, nullptr);
  EXPECT_FALSE(geom->has_uv);
  EXPECT_EQ(geom->vertex_count, 3);
  EXPECT_EQ(geom->index_count, 3);
  delete geom;

  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0)))
      << "Repeated missing-data loads should keep skipping malformed prims without failing";
  EXPECT_EQ(reader.get_meshes().size(), 1);
  EXPECT_FALSE(reader_has_mesh_path(reader, "/World/MissingPositions"));

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_missing_data_fallbacks)

static void test_usd_direct_invisible_prims_are_not_drawn()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = usd_direct_temp_stage_path("invisible_prims.usda");
  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    GTEST_SKIP() << "Unable to create USD invisible-prims test stage";
    return;
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());
  define_triangle_mesh(stage, pxr::SdfPath("/World/Shown"), pxr::GfVec3f(0.8f));
  pxr::UsdGeomMesh hidden = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Hidden"), pxr::GfVec3f(0.8f));
  hidden.GetVisibilityAttr().Set(pxr::UsdGeomTokens->invisible);
  pxr::UsdGeomXform hidden_scope = pxr::UsdGeomXform::Define(stage,
                                                             pxr::SdfPath("/World/HiddenScope"));
  hidden_scope.GetVisibilityAttr().Set(pxr::UsdGeomTokens->invisible);
  define_triangle_mesh(stage, pxr::SdfPath("/World/HiddenScope/Child"), pxr::GfVec3f(0.8f));

  /* Point instancers with one triangle prototype in their `Prototypes` child. */
  auto define_instancer = [&](const char *path) {
    const pxr::SdfPath instancer_path(path);
    pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(stage,
                                                                              instancer_path);
    pxr::UsdGeomXform prototypes = pxr::UsdGeomXform::Define(
        stage, instancer_path.AppendChild(pxr::TfToken("Prototypes")));
    pxr::UsdGeomMesh prototype = define_triangle_mesh(
        stage, prototypes.GetPath().AppendChild(pxr::TfToken("Tri")), pxr::GfVec3f(0.8f));
    instancer.GetPrototypesRel().SetTargets({prototype.GetPath()});
    instancer.CreateProtoIndicesAttr().Set(pxr::VtArray<int>{0});
    instancer.CreatePositionsAttr().Set(pxr::VtArray<pxr::GfVec3f>{pxr::GfVec3f(0.0f)});
    return instancer;
  };
  define_instancer("/World/HiddenInstancer")
      .GetVisibilityAttr()
      .Set(pxr::UsdGeomTokens->invisible);
  define_instancer("/World/HiddenScope/Instancer");
  /* Prototypes are usually kept in an invisible scope, which does not hide the instances. */
  define_instancer("/World/ShownInstancer");
  pxr::UsdGeomImageable(stage->GetPrimAtPath(pxr::SdfPath("/World/ShownInstancer/Prototypes")))
      .GetVisibilityAttr()
      .Set(pxr::UsdGeomTokens->invisible);

  /* Native instances of one prototype: one shown, one invisible, one under an invisible Xform. */
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Asset"));
  define_triangle_mesh(stage, pxr::SdfPath("/Asset/Mesh"), pxr::GfVec3f(0.8f));
  auto define_instance = [&](const char *path, const double x) {
    pxr::UsdGeomXform instance = pxr::UsdGeomXform::Define(stage, pxr::SdfPath(path));
    instance.GetPrim().GetReferences().AddInternalReference(pxr::SdfPath("/Asset"));
    instance.GetPrim().SetInstanceable(true);
    instance.AddTranslateOp().Set(pxr::GfVec3d(x, 0.0, 0.0));
    return instance;
  };
  define_instance("/World/ShownInstance", 30.0);
  define_instance("/World/HiddenInstance", 40.0)
      .GetVisibilityAttr()
      .Set(pxr::UsdGeomTokens->invisible);
  define_instance("/World/HiddenScope/Instance", 50.0);
  stage->GetRootLayer()->Save();

  auto expect_only_shown_prims = [&](const USDStageReader &reader) {
    EXPECT_EQ(reader.get_meshes().size(), 3);
    EXPECT_TRUE(reader_has_mesh_path(reader, "/World/Shown"));
    EXPECT_FALSE(reader_has_mesh_path(reader, "/World/Hidden"));
    EXPECT_FALSE(reader_has_mesh_path(reader, "/World/HiddenScope/Child"));
    EXPECT_FALSE(reader_has_mesh_path(reader, "/World/HiddenInstancer/Prototypes/Tri"));
    EXPECT_FALSE(reader_has_mesh_path(reader, "/World/HiddenScope/Instancer/Prototypes/Tri"));
    EXPECT_TRUE(reader_has_mesh_path(reader, "/World/ShownInstancer/Prototypes/Tri"));
    int native_instances = 0;
    for (const MeshData &mesh : reader.get_meshes()) {
      if (mesh.prim_path.find("__Prototype") == std::string::npos) {
        continue;
      }
      native_instances += int(mesh.instance_transforms.size());
      for (const float4x4 &transform : mesh.instance_transforms) {
        EXPECT_NEAR(transform.location().x, 30.0f, 0.0001f);
      }
    }
    EXPECT_EQ(native_instances, 1);
  };

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path)) << "USDStageReader failed to load stage";
  expect_only_shown_prims(reader);

  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load stage at a time code";
  expect_only_shown_prims(reader);

  ASSERT_TRUE(reader.load_stage(
      stage_path, "/World", pxr::UsdTimeCode::Default(), USD_DIRECT_PURPOSE_BOUNDS))
      << "USDStageReader failed to load bounds-only stage";
  ASSERT_EQ(reader.get_bounds().size(), 1);
  EXPECT_EQ(reader.get_bounds().first().prim_path, "/World/Shown");

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_invisible_prims_are_not_drawn)

static void test_usd_direct_left_handed_mesh_has_outward_normals()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = usd_direct_temp_stage_path("left_handed_tetra.usda");
  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    GTEST_SKIP() << "Unable to create USD left-handed test stage";
    return;
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/Tetra"));
  mesh.CreateOrientationAttr().Set(pxr::UsdGeomTokens->leftHanded);
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  points.push_back(pxr::GfVec3f(0.0f, 0.0f, 1.0f));
  mesh.CreatePointsAttr().Set(points);
  pxr::VtArray<int> counts;
  for (int i = 0; i < 4; i++) {
    counts.push_back(3);
  }
  mesh.CreateFaceVertexCountsAttr().Set(counts);
  /* Each face is wound clockwise seen from outside, which is outward for a left-handed mesh. */
  const int tetra_indices[12] = {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2};
  pxr::VtArray<int> indices;
  for (const int index : tetra_indices) {
    indices.push_back(index);
  }
  mesh.CreateFaceVertexIndicesAttr().Set(indices);
  stage->GetRootLayer()->Save();

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path)) << "USDStageReader failed to load stage";
  const MeshData *tetra = reader_find_mesh_path(reader, "/World/Tetra");
  ASSERT_NE(tetra, nullptr);
  ASSERT_EQ(tetra->indices.size(), 12);

  const float3 center(0.25f);
  for (int tri = 0; tri < 4; tri++) {
    const float3 &a = tetra->positions[tetra->indices[tri * 3 + 0]];
    const float3 &b = tetra->positions[tetra->indices[tri * 3 + 1]];
    const float3 &c = tetra->positions[tetra->indices[tri * 3 + 2]];
    const float3 normal = math::cross(b - a, c - a);
    const float3 tri_center = (a + b + c) / 3.0f;
    EXPECT_GT(math::dot(normal, tri_center - center), 0.0f)
        << "Triangle " << tri << " faces inward";
  }

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_left_handed_mesh_has_outward_normals)

static void test_usd_stage_reader_filters_meshes_by_purpose()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_purpose_filter_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD purpose-filter test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0), 1 << 0))
      << "USDStageReader failed to load render-purpose stage";
  EXPECT_EQ(reader.get_meshes().size(), 2);
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/DefaultMesh"));
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/RenderMesh"));
  EXPECT_FALSE(reader_has_mesh_path(reader, "/World/ProxyMesh"));
  EXPECT_FALSE(reader_has_mesh_path(reader, "/World/GuideMesh"));

  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0), 1 << 1))
      << "USDStageReader failed to load proxy-purpose stage";
  EXPECT_EQ(reader.get_meshes().size(), 2);
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/ProxyMesh"));
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/ProxyScope/InheritedProxyMesh"));
  EXPECT_FALSE(reader_has_mesh_path(reader, "/World/DefaultMesh"));
  EXPECT_FALSE(reader_has_mesh_path(reader, "/World/RenderMesh"));

  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0), 1 << 2))
      << "USDStageReader failed to load guide-purpose stage";
  EXPECT_EQ(reader.get_meshes().size(), 1);
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/GuideMesh"));

  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0), (1 << 0) | (1 << 1)))
      << "USDStageReader failed to load render+proxy-purpose stage";
  EXPECT_EQ(reader.get_meshes().size(), 4);
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/DefaultMesh"));
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/RenderMesh"));
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/ProxyMesh"));
  EXPECT_TRUE(reader_has_mesh_path(reader, "/World/ProxyScope/InheritedProxyMesh"));
  EXPECT_FALSE(reader_has_mesh_path(reader, "/World/GuideMesh"));

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_filters_meshes_by_purpose)

static void test_usd_direct_bounds_mode_uses_local_point_bounds()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_point_bounds_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD point-bounds stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(
      stage_path, "/World", pxr::UsdTimeCode::Default(), USD_DIRECT_PURPOSE_BOUNDS))
      << "USDStageReader failed to load bounds-only stage";
  EXPECT_TRUE(reader.get_meshes().is_empty())
      << "Bounds-only display must not submit render/proxy/guide surfaces";
  ASSERT_EQ(reader.get_bounds().size(), 2);

  auto find_bounds = [&](const char *prim_path) -> const BoundsData * {
    for (const BoundsData &bounds : reader.get_bounds()) {
      if (bounds.prim_path == prim_path) {
        return &bounds;
      }
    }
    return nullptr;
  };

  const BoundsData *mesh_bounds = find_bounds("/World/Rotated/Mesh");
  ASSERT_NE(mesh_bounds, nullptr);
  EXPECT_FLOAT_EQ(mesh_bounds->center.x, 0.0f);
  EXPECT_FLOAT_EQ(mesh_bounds->center.y, 1.0f);
  EXPECT_FLOAT_EQ(mesh_bounds->center.z, 2.0f);
  EXPECT_FLOAT_EQ(mesh_bounds->half_extent.x, 2.0f);
  EXPECT_FLOAT_EQ(mesh_bounds->half_extent.y, 2.0f);
  EXPECT_FLOAT_EQ(mesh_bounds->half_extent.z, 2.0f);
  EXPECT_NEAR(mesh_bounds->transform.x_axis().x, 0.70710678f, 0.0001f);
  EXPECT_NEAR(std::abs(mesh_bounds->transform.x_axis().y), 0.70710678f, 0.0001f);

  const BoundsData *curve_bounds = find_bounds("/World/Curve");
  ASSERT_NE(curve_bounds, nullptr);
  EXPECT_FLOAT_EQ(curve_bounds->center.x, 12.0f);
  EXPECT_FLOAT_EQ(curve_bounds->center.y, 0.0f);
  EXPECT_FLOAT_EQ(curve_bounds->center.z, 2.0f);
  EXPECT_FLOAT_EQ(curve_bounds->half_extent.x, 2.0f);
  EXPECT_FLOAT_EQ(curve_bounds->half_extent.y, 0.0001f);
  EXPECT_FLOAT_EQ(curve_bounds->half_extent.z, 2.0f);

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;
  scene_source.importer->display_purpose = USD_DIRECT_PURPOSE_RENDER | USD_DIRECT_PURPOSE_BOUNDS;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  EXPECT_EQ(source_instances(direct_draw, scene).size(), 1);
  struct CountingBoundsContext : overlay::ExternalBoundsContext {
    int box_count = 0;
    void add_box(const float4x4 & /*object_to_world*/, const float4 & /*color*/) override
    {
      box_count++;
    }
  } bounds_context;
  Manager manager;
  direct_draw.sync_bounds(manager, scene, bounds_context);
  EXPECT_EQ(bounds_context.box_count, 2);
  EXPECT_EQ(scene_source.importer->runtime->load_state, USD_DIRECT_LOAD_LOADED);
  EXPECT_EQ(scene_source.importer->runtime->loaded_prims, 2);
  EXPECT_EQ(scene_source.importer->runtime->total_prims, 2);

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_bounds_mode_uses_local_point_bounds)

static void test_usd_direct_purpose_change_reloads_scene_cache()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_purpose_filter_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD purpose-filter test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;
  scene_source.importer->display_purpose = 1 << 0;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 2);
  EXPECT_TRUE(draw_instances_have_prim_path(instances, "/World/DefaultMesh"));
  EXPECT_TRUE(draw_instances_have_prim_path(instances, "/World/RenderMesh"));
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 2);

  scene_source.importer->display_purpose = 1 << 1;
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 2);
  EXPECT_TRUE(draw_instances_have_prim_path(instances, "/World/ProxyMesh"));
  EXPECT_TRUE(draw_instances_have_prim_path(instances, "/World/ProxyScope/InheritedProxyMesh"));
  EXPECT_FALSE(draw_instances_have_prim_path(instances, "/World/DefaultMesh"));
  EXPECT_FALSE(draw_instances_have_prim_path(instances, "/World/RenderMesh"));
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 2);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_purpose_change_reloads_scene_cache)

static void test_usd_direct_time_varying_xforms_update_matrices_only()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_time_varying_xform_matrix_stage();
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD time-varying xform test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 3);

  const DrawInstance *trs = draw_instance_find_path(instances, "/World/TRS");
  const DrawInstance *matrix = draw_instance_find_path(instances, "/World/MatrixOp");
  const DrawInstance *prototype = draw_instance_find_path(
      instances, "/World/AnimatedInstancerRoot/Prototypes/Triangle");
  ASSERT_NE(trs, nullptr);
  ASSERT_NE(matrix, nullptr);
  ASSERT_NE(prototype, nullptr);
  EXPECT_EQ(trs->animation_flags, USD_PRIM_ANIMATION_XFORM);
  EXPECT_EQ(matrix->animation_flags, USD_PRIM_ANIMATION_XFORM);
  EXPECT_EQ(prototype->animation_flags, USD_PRIM_ANIMATION_XFORM);

  ASSERT_NE(trs->geometry, nullptr);
  ASSERT_NE(matrix->geometry, nullptr);
  ASSERT_NE(prototype->geometry, nullptr);
  const GeometryCacheKey trs_key = trs->geometry_key;
  const GeometryCacheKey matrix_key = matrix->geometry_key;
  const GeometryCacheKey prototype_key = prototype->geometry_key;

  const GeometryCacheStats stats_before = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats_before.active_references, 3);

  pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(stage_path);
  ASSERT_TRUE(stage);
  pxr::UsdGeomXformCache xform_cache_frame_1(pxr::UsdTimeCode(1.0));
  expect_matrix_near(trs->transform,
                     xform_cache_frame_1.GetLocalToWorldTransform(
                         stage->GetPrimAtPath(pxr::SdfPath("/World/TRS"))));
  expect_matrix_near(matrix->transform,
                     xform_cache_frame_1.GetLocalToWorldTransform(
                         stage->GetPrimAtPath(pxr::SdfPath("/World/MatrixOp"))));

  scene->r.cfra = 2;
  const USDPerFrameDispatchStats dispatch_stats = direct_draw.debug_resample_animated_for_frame(
      scene, scene->r.cfra);
  EXPECT_FALSE(dispatch_stats.skipped_unchanged_time);
  EXPECT_EQ(dispatch_stats.static_skipped, 0);
  EXPECT_EQ(dispatch_stats.sync_count, 3);
  EXPECT_EQ(dispatch_stats.async_count, 0);
  EXPECT_TRUE(dispatch_stats.content_changed);

  const GeometryCacheStats stats_after = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats_after.active_references, stats_before.active_references);

  instances = direct_draw.debug_cached_stage_instances_for_scene(scene);
  ASSERT_EQ(instances.size(), 3);
  trs = draw_instance_find_path(instances, "/World/TRS");
  matrix = draw_instance_find_path(instances, "/World/MatrixOp");
  prototype = draw_instance_find_path(instances,
                                      "/World/AnimatedInstancerRoot/Prototypes/Triangle");
  ASSERT_NE(trs, nullptr);
  ASSERT_NE(matrix, nullptr);
  ASSERT_NE(prototype, nullptr);

  ASSERT_NE(trs->geometry, nullptr);
  ASSERT_NE(matrix->geometry, nullptr);
  ASSERT_NE(prototype->geometry, nullptr);
  EXPECT_EQ(trs->geometry_key, trs_key);
  EXPECT_EQ(matrix->geometry_key, matrix_key);
  EXPECT_EQ(prototype->geometry_key, prototype_key);

  pxr::UsdGeomXformCache xform_cache_frame_2(pxr::UsdTimeCode(2.0));
  expect_matrix_near(trs->transform,
                     xform_cache_frame_2.GetLocalToWorldTransform(
                         stage->GetPrimAtPath(pxr::SdfPath("/World/TRS"))));
  expect_matrix_near(matrix->transform,
                     xform_cache_frame_2.GetLocalToWorldTransform(
                         stage->GetPrimAtPath(pxr::SdfPath("/World/MatrixOp"))));

  ASSERT_EQ(prototype->instance_transforms.size(), 2);
  pxr::UsdGeomPointInstancer instancer(
      stage->GetPrimAtPath(pxr::SdfPath("/World/AnimatedInstancerRoot/Instancer")));
  ASSERT_TRUE(instancer);
  pxr::VtArray<pxr::GfMatrix4d> expected_instance_transforms;
  ASSERT_TRUE(
      instancer.ComputeInstanceTransformsAtTime(&expected_instance_transforms,
                                                pxr::UsdTimeCode(2.0),
                                                pxr::UsdTimeCode(2.0),
                                                pxr::UsdGeomPointInstancer::IncludeProtoXform,
                                                pxr::UsdGeomPointInstancer::IgnoreMask));
  ASSERT_EQ(expected_instance_transforms.size(), 2);
  const pxr::GfMatrix4d instancer_xform = xform_cache_frame_2.GetLocalToWorldTransform(
      instancer.GetPrim());
  expect_matrix_near(prototype->instance_transforms[0],
                     expected_instance_transforms[0] * instancer_xform);
  expect_matrix_near(prototype->instance_transforms[1],
                     expected_instance_transforms[1] * instancer_xform);

  const USDPerFrameDispatchStats repeated_stats = direct_draw.debug_resample_animated_for_frame(
      scene, scene->r.cfra);
  EXPECT_TRUE(repeated_stats.skipped_unchanged_time);
  EXPECT_EQ(repeated_stats.sync_count, 0);
  EXPECT_FALSE(repeated_stats.content_changed);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_time_varying_xforms_update_matrices_only)

#if defined(WITH_USD)
static void expect_mesh_geometry_equal(const MeshData &actual, const MeshData &expected)
{
  ASSERT_EQ(actual.positions.size(), expected.positions.size());
  for (const int i : actual.positions.index_range()) {
    EXPECT_FLOAT_EQ(actual.positions[i].x, expected.positions[i].x);
    EXPECT_FLOAT_EQ(actual.positions[i].y, expected.positions[i].y);
    EXPECT_FLOAT_EQ(actual.positions[i].z, expected.positions[i].z);
  }
  ASSERT_EQ(actual.indices.size(), expected.indices.size());
  for (const int i : actual.indices.index_range()) {
    EXPECT_EQ(actual.indices[i], expected.indices[i]);
  }
  EXPECT_EQ(actual.material_path, expected.material_path);
}
#endif

#if defined(WITH_USD)
/* A constant-topology deforming quad: animated `points` (frame 1 -> frame 2), static authored
 * normals (so the deformed-normals recompute path applies), and time-varying vertex UVs (so the UV
 * re-read path is exercised). Two faces ensure triangulation produces more than a single triangle.
 */
static std::string create_constant_topology_deforming_stage(const char *filename)
{
  const std::string stage_path = usd_direct_temp_stage_path(filename);
  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }
  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/World/DeformQuad"));

  /* Frame 1 points (flat quad in the XY plane); frame 2 lifts the far edge in +Z. */
  pxr::VtArray<pxr::GfVec3f> points_f1;
  points_f1.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  points_f1.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  points_f1.push_back(pxr::GfVec3f(1.0f, 1.0f, 0.0f));
  points_f1.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  pxr::VtArray<pxr::GfVec3f> points_f2;
  points_f2.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  points_f2.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  points_f2.push_back(pxr::GfVec3f(1.0f, 1.0f, 0.5f));
  points_f2.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.5f));
  mesh.CreatePointsAttr().Set(points_f1, pxr::UsdTimeCode(1.0));
  mesh.CreatePointsAttr().Set(points_f2, pxr::UsdTimeCode(2.0));

  pxr::VtArray<int> face_counts;
  face_counts.push_back(4);
  mesh.CreateFaceVertexCountsAttr().Set(face_counts);
  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(2);
  face_indices.push_back(3);
  mesh.CreateFaceVertexIndicesAttr().Set(face_indices);

  /* Static authored normals (vertex interp): the deforming-normals recompute path must drop these
   * so they do not become cached/frozen. */
  pxr::VtArray<pxr::GfVec3f> normals;
  for (int i = 0; i < 4; i++) {
    normals.push_back(pxr::GfVec3f(0.0f, 0.0f, 1.0f));
  }
  mesh.CreateNormalsAttr().Set(normals);
  mesh.SetNormalsInterpolation(pxr::UsdGeomTokens->vertex);

  /* Time-varying vertex UVs: must be re-read every frame from the cache fast path. */
  pxr::UsdGeomPrimvar st = pxr::UsdGeomPrimvarsAPI(mesh).CreatePrimvar(
      pxr::TfToken("st"), pxr::SdfValueTypeNames->TexCoord2fArray, pxr::UsdGeomTokens->vertex);
  pxr::VtArray<pxr::GfVec2f> uvs_f1;
  uvs_f1.push_back(pxr::GfVec2f(0.0f, 0.0f));
  uvs_f1.push_back(pxr::GfVec2f(1.0f, 0.0f));
  uvs_f1.push_back(pxr::GfVec2f(1.0f, 1.0f));
  uvs_f1.push_back(pxr::GfVec2f(0.0f, 1.0f));
  pxr::VtArray<pxr::GfVec2f> uvs_f2;
  uvs_f2.push_back(pxr::GfVec2f(0.1f, 0.2f));
  uvs_f2.push_back(pxr::GfVec2f(0.9f, 0.2f));
  uvs_f2.push_back(pxr::GfVec2f(0.9f, 0.8f));
  uvs_f2.push_back(pxr::GfVec2f(0.1f, 0.8f));
  st.Set(uvs_f1, pxr::UsdTimeCode(1.0));
  st.Set(uvs_f2, pxr::UsdTimeCode(2.0));

  stage->GetRootLayer()->Save();
  return stage_path;
}

#endif

#if defined(WITH_USD)
/* Re-authors the in-memory cached `UsdStage`'s topology for `/World/DeformQuad`, simulating a
 * value-clip topology swap (or animation-class misclassification): the composed topology changes
 * while the prim is still classified constant-topology. The single quad face (counts=[4]) becomes
 * two triangles (counts=[3,3]) over the same 4 points, authored as a default value so the prim
 * keeps its constant-topology classification (`faceVertexCounts`/`Indices` not time-varying). */
static void swap_deform_quad_topology_in_cached_stage(const std::string &stage_path)
{
  const UsdStageLease lease(stage_path);
  const pxr::UsdStageRefPtr stage = lease.stage();
  ASSERT_TRUE(stage);
  pxr::UsdGeomMesh mesh(stage->GetPrimAtPath(pxr::SdfPath("/World/DeformQuad")));
  ASSERT_TRUE(mesh);

  pxr::VtArray<int> face_counts;
  face_counts.push_back(3);
  face_counts.push_back(3);
  mesh.GetFaceVertexCountsAttr().Set(face_counts);

  /* A distinct triangulation of the same 4 points: the diagonal runs 1-3 instead of the quad's
   * fan diagonal 0-2, so the triangulated index layout differs from the stale cached one. */
  pxr::VtArray<int> face_indices;
  face_indices.push_back(0);
  face_indices.push_back(1);
  face_indices.push_back(3);
  face_indices.push_back(1);
  face_indices.push_back(2);
  face_indices.push_back(3);
  mesh.GetFaceVertexIndicesAttr().Set(face_indices);
}
#endif

/* Topology guard + clip-swap fallback. A prim classified constant-topology whose
 * composed topology actually changes at a frame boundary must be detected by the cheap per-frame
 * topology compare, fall back to a full re-triangulation that frame with correct output, and never
 * re-triangulate on stable frames. */
static void test_usd_direct_constant_topology_guard_detects_topology_swap()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#else
  const std::string stage_path = create_constant_topology_deforming_stage(
      "constant_topology_guard_swap.usda");
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD constant-topology deforming test stage";
    return;
  }

  /* Cold-cache reference for frame 2, taken before any cache is populated. */
  usd_stage_static_cache_clear();
  USDStageReader reference_f2_reader;
  ASSERT_TRUE(reference_f2_reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0)));
  const MeshData *reference_f2_mesh = reader_find_mesh_path(reference_f2_reader,
                                                            "/World/DeformQuad");
  ASSERT_NE(reference_f2_mesh, nullptr);
  const MeshData reference_f2 = *reference_f2_mesh;
  EXPECT_EQ(reference_f2.animation_flags, uint32_t(USD_PRIM_ANIMATION_POINTS));
  usd_stage_static_cache_clear();

  /* Frame 1: cold cache. */
  USDStageReader reader_cold;
  ASSERT_TRUE(reader_cold.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)));
  const MeshData *deform_f1 = reader_find_mesh_path(reader_cold, "/World/DeformQuad");
  ASSERT_NE(deform_f1, nullptr);
  /* Static authored normals are dropped for points-animated meshes (downstream recompute). */
  EXPECT_TRUE(deform_f1->normals.is_empty());
  ASSERT_EQ(deform_f1->positions.size(), 4);
  EXPECT_FLOAT_EQ(deform_f1->positions[2].z, 0.0f);
  const MeshData cold_f1 = *deform_f1;

  /* Frame 1 again: stable topology must give identical geometry. */
  USDStageReader reader_stable;
  ASSERT_TRUE(reader_stable.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)));
  const MeshData *stable_f1 = reader_find_mesh_path(reader_stable, "/World/DeformQuad");
  ASSERT_NE(stable_f1, nullptr);
  expect_mesh_geometry_equal(*stable_f1, cold_f1);

  /* Frame 2 on a warm cache: points and time-varying UVs are re-read, and the deformed geometry
   * matches the cold-cache reference. */
  USDStageReader reader_f2;
  ASSERT_TRUE(reader_f2.load_stage(stage_path, "", pxr::UsdTimeCode(2.0)));
  const MeshData *deform_f2 = reader_find_mesh_path(reader_f2, "/World/DeformQuad");
  ASSERT_NE(deform_f2, nullptr);
  expect_mesh_geometry_equal(*deform_f2, reference_f2);
  ASSERT_EQ(deform_f2->positions.size(), 4);
  EXPECT_FLOAT_EQ(deform_f2->positions[2].z, 0.5f);
  EXPECT_TRUE(deform_f2->normals.is_empty());
  ASSERT_EQ(deform_f2->uvs.size(), reference_f2.uvs.size());
  ASSERT_FALSE(deform_f2->uvs.is_empty());
  EXPECT_FLOAT_EQ(deform_f2->uvs[0].x, 0.1f);
  EXPECT_FLOAT_EQ(deform_f2->uvs[0].y, 0.2f);
  for (const int i : deform_f2->uvs.index_range()) {
    EXPECT_FLOAT_EQ(deform_f2->uvs[i].x, reference_f2.uvs[i].x);
    EXPECT_FLOAT_EQ(deform_f2->uvs[i].y, reference_f2.uvs[i].y);
  }

  /* Swap the composed topology in the cached stage without invalidating the static cache, so the
   * cached topology is now stale (value-clip-style topology swap / misclassification). */
  swap_deform_quad_topology_in_cached_stage(stage_path);

  /* Frame 1 with the swapped topology: the guard detects the mismatch and the output carries the
   * swapped index layout (diagonal 1-3), not the stale quad fan (diagonal 0-2). */
  USDStageReader reader_swapped;
  ASSERT_TRUE(reader_swapped.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)));
  const MeshData *swapped = reader_find_mesh_path(reader_swapped, "/World/DeformQuad");
  ASSERT_NE(swapped, nullptr);
  EXPECT_EQ(swapped->animation_flags, uint32_t(USD_PRIM_ANIMATION_POINTS));
  ASSERT_EQ(swapped->indices.size(), 6);
  EXPECT_EQ(swapped->indices[0], 0);
  EXPECT_EQ(swapped->indices[1], 1);
  EXPECT_EQ(swapped->indices[2], 3);
  EXPECT_EQ(swapped->indices[3], 1);
  EXPECT_EQ(swapped->indices[4], 2);
  EXPECT_EQ(swapped->indices[5], 3);

  /* The fallback output must equal a full re-extraction of the swapped topology from a cold cache.
   * Clearing the static cache and reloading the (still-swapped) cached stage gives the reference.
   */
  usd_stage_static_cache_clear();
  USDStageReader reference_reader;
  ASSERT_TRUE(reference_reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)));
  const MeshData *reference = reader_find_mesh_path(reference_reader, "/World/DeformQuad");
  ASSERT_NE(reference, nullptr);
  expect_mesh_geometry_equal(*swapped, *reference);

  /* After the refresh, a stable reload keeps the swapped index layout. */
  USDStageReader reader_after_refresh;
  ASSERT_TRUE(reader_after_refresh.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)));
  const MeshData *refreshed = reader_find_mesh_path(reader_after_refresh, "/World/DeformQuad");
  ASSERT_NE(refreshed, nullptr);
  ASSERT_EQ(refreshed->indices.size(), 6);
  EXPECT_EQ(refreshed->indices[2], 3);
  EXPECT_EQ(refreshed->indices[5], 3);

  usd_stage_static_cache_clear();
  cache_invalidate_stage(stage_path);
  BLI_delete(stage_path.c_str(), false, false);
#endif
}
DRAW_TEST(usd_direct_constant_topology_guard_detects_topology_swap)

static void configure_usd_direct_motion_test_scene(Scene *scene, const bool motion_blur_enabled)
{
  scene->r.cfra = 2;
  scene->r.motion_blur_shutter = 2.0f;
  scene->r.motion_blur_position = SCE_MB_CENTER;
  if (motion_blur_enabled) {
    scene->r.mode |= R_MBLUR;
  }
  else {
    scene->r.mode &= ~R_MBLUR;
  }
}

static void expect_usd_direct_motion_frame_2(const DrawInstance &instance)
{
  ASSERT_NE(instance.geometry, nullptr);
  EXPECT_TRUE(instance.has_transform_motion);
  EXPECT_TRUE(USDDirectDraw::debug_draw_instance_has_eevee_motion(instance));
  EXPECT_EQ(instance.geometry->motion_source, GeometryMotionSource::DerivedVelocity);
  EXPECT_EQ(instance.geometry->motion_diagnostic,
            GeometryMotionDiagnostic::AuthoredVelocityMissing);
  ASSERT_EQ(instance.geometry->previous_positions.size(), 3);
  ASSERT_EQ(instance.geometry->next_positions.size(), 3);

  EXPECT_NEAR(instance.previous_transform.location().x, 0.0f, 0.0001f);
  EXPECT_NEAR(instance.transform.location().x, 2.0f, 0.0001f);
  EXPECT_NEAR(instance.next_transform.location().x, 4.0f, 0.0001f);
  EXPECT_FLOAT_EQ(instance.geometry->previous_positions[0].x, -0.5f);
  EXPECT_FLOAT_EQ(instance.geometry->next_positions[0].x, 1.5f);
}

static void test_usd_direct_motion_blur_full_path_uses_transform_and_vertex_motion()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_motion_blur_stage_path();
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD motion-blur test asset not found: " << stage_path;
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 2);
  Scene *scene = scene_source.scene;
  configure_usd_direct_motion_test_scene(scene, true);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  EXPECT_STREQ(instances.first().geometry_key.prim_path.c_str(), "/World/AnimatedTriangle");
  expect_usd_direct_motion_frame_2(instances.first());
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);
  const float frame_2_previous_transform_x = instances.first().previous_transform.location().x;
  const float frame_2_current_transform_x = instances.first().transform.location().x;
  const float frame_2_next_transform_x = instances.first().next_transform.location().x;
  const float frame_2_previous_position_x = instances.first().geometry->previous_positions[0].x;
  const float frame_2_next_position_x = instances.first().geometry->next_positions[0].x;

  /* Visiting another frame and returning must reproduce the same motion samples. */
  scene->r.cfra = 3;
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  ASSERT_NE(instances.first().geometry, nullptr);
  EXPECT_TRUE(USDDirectDraw::debug_draw_instance_has_eevee_motion(instances.first()));
  EXPECT_EQ(instances.first().geometry->motion_source, GeometryMotionSource::DerivedVelocity);
  EXPECT_NEAR(instances.first().previous_transform.location().x, 2.0f, 0.0001f);
  EXPECT_NEAR(instances.first().transform.location().x, 4.0f, 0.0001f);
  EXPECT_NEAR(instances.first().next_transform.location().x, 6.0f, 0.0001f);

  scene->r.cfra = 2;
  instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  expect_usd_direct_motion_frame_2(instances.first());
  EXPECT_FLOAT_EQ(instances.first().previous_transform.location().x, frame_2_previous_transform_x);
  EXPECT_FLOAT_EQ(instances.first().transform.location().x, frame_2_current_transform_x);
  EXPECT_FLOAT_EQ(instances.first().next_transform.location().x, frame_2_next_transform_x);
  EXPECT_FLOAT_EQ(instances.first().geometry->previous_positions[0].x,
                  frame_2_previous_position_x);
  EXPECT_FLOAT_EQ(instances.first().geometry->next_positions[0].x, frame_2_next_position_x);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_motion_blur_full_path_uses_transform_and_vertex_motion)

static void test_usd_direct_motion_blur_disabled_loads_still_frame_without_motion()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_motion_blur_stage_path();
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD motion-blur test asset not found: " << stage_path;
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 2);
  Scene *scene = scene_source.scene;
  configure_usd_direct_motion_test_scene(scene, false);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  const Span<DrawInstance> instances = source_instances(direct_draw, scene);
  ASSERT_EQ(instances.size(), 1);
  const DrawInstance &instance = instances.first();
  ASSERT_NE(instance.geometry, nullptr);
  EXPECT_FALSE(instance.has_transform_motion);
  EXPECT_FALSE(USDDirectDraw::debug_draw_instance_has_eevee_motion(instance));
  EXPECT_EQ(instance.geometry->motion_source, GeometryMotionSource::None);
  EXPECT_TRUE(instance.geometry->previous_positions.is_empty());
  EXPECT_TRUE(instance.geometry->next_positions.is_empty());
  EXPECT_NEAR(instance.transform.location().x, 2.0f, 0.0001f);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_motion_blur_disabled_loads_still_frame_without_motion)

static void test_usd_direct_source_error_state_tracks_load_errors()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  SceneCollectionFixture scene_source("");
  Scene *scene = scene_source.scene;
  scene_source.importer->display_purpose = 1 << 0;
  bke::CollectionImportRuntime &status = *scene_source.importer->runtime;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  const std::string missing_stage = usd_direct_temp_stage_path("missing_scene_stage.usda");
  if (BLI_exists(missing_stage.c_str())) {
    BLI_delete(missing_stage.c_str(), false, false);
  }
  scene_source.set_stage_filepath(missing_stage.c_str());

  Span<DrawInstance> instances = source_instances(direct_draw, scene);
  EXPECT_TRUE(instances.is_empty());
  EXPECT_EQ(status.error_state, USD_DIRECT_ERROR_FILE_NOT_FOUND);
  EXPECT_EQ(status.load_state, USD_DIRECT_LOAD_IDLE);
  EXPECT_EQ(status.loaded_prims, 0);
  EXPECT_EQ(status.total_prims, 0);

  const std::string invalid_stage = create_parse_error_stage();
  ASSERT_FALSE(invalid_stage.empty());
  scene_source.set_stage_filepath(invalid_stage.c_str());

  instances = source_instances(direct_draw, scene);
  EXPECT_TRUE(instances.is_empty());
  EXPECT_EQ(status.error_state, USD_DIRECT_ERROR_PARSE_ERROR);
  EXPECT_EQ(status.load_state, USD_DIRECT_LOAD_IDLE);
  EXPECT_EQ(status.loaded_prims, 0);
  EXPECT_EQ(status.total_prims, 0);

  const std::string unsupported_stage = create_xform_only_stage();
  ASSERT_FALSE(unsupported_stage.empty());
  scene_source.set_stage_filepath(unsupported_stage.c_str());

  instances = source_instances(direct_draw, scene);
  EXPECT_TRUE(instances.is_empty());
  EXPECT_EQ(status.error_state, USD_DIRECT_ERROR_NONE);
  EXPECT_EQ(status.load_state, USD_DIRECT_LOAD_LOADED);
  EXPECT_EQ(status.loaded_prims, 0);
  EXPECT_EQ(status.total_prims, 0);

  direct_draw.clear_scene(scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(invalid_stage.c_str(), false, false);
  BLI_delete(unsupported_stage.c_str(), false, false);
}
DRAW_TEST(usd_direct_source_error_state_tracks_load_errors)

/* A scene whose master collection holds one Empty instancing a Collection with a USD importer
 * that points at \a stage_path. */
struct CollectionInstanceFixture {
  Main *bmain = nullptr;
  bool owns_main = false;
  Scene *scene = nullptr;
  Collection *collection = nullptr;
  CollectionImport *importer = nullptr;
  Object *empty = nullptr;

  explicit CollectionInstanceFixture(const std::string &stage_path)
  {
    owns_main = G_MAIN == nullptr;
    bmain = BKE_main_new();
    if (owns_main) {
      G_MAIN = bmain;
    }
    BKE_idtype_init();

    scene = MEM_new<Scene>(__func__);
    scene->r.cfra = 1;
    scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
    collection = BKE_id_new<Collection>(bmain, "Usd");
    importer = BKE_collection_importer_add(collection, "IO_FH_usd");
    IDP_AddToGroup(importer->import_properties,
                   IDP_NewStringMaxSize(stage_path.c_str(), 1024, "filepath"));
    IDP_AddToGroup(importer->import_properties,
                   IDP_NewStringMaxSize("/World", 1024, "prim_path_mask"));
    empty = BKE_object_add_only_object(bmain, OB_EMPTY, "Empty");
    empty->transflag |= OB_DUPLICOLLECTION;
    empty->instance_collection = collection;
    BKE_collection_object_add(bmain, scene->master_collection, empty);
  }

  ~CollectionInstanceFixture()
  {
    MEM_delete(scene);
    if (owns_main) {
      G_MAIN = nullptr;
    }
    BKE_main_free(bmain);
  }
};

/* A Collection instance that fails to load reports the error on its importer. */
static void test_usd_direct_collection_load_reports_error_on_importer()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string missing_stage = usd_direct_temp_stage_path("missing_collection_stage.usda");
  if (BLI_exists(missing_stage.c_str())) {
    BLI_delete(missing_stage.c_str(), false, false);
  }
  CollectionInstanceFixture fixture(missing_stage);
  fixture.importer->runtime->error_state = USD_DIRECT_ERROR_PARSE_ERROR;
  fixture.importer->runtime->load_state = USD_DIRECT_LOAD_LOADED;
  fixture.importer->runtime->loaded_prims = 5;
  fixture.importer->runtime->total_prims = 6;

  USDDirectDraw direct_draw;
  direct_draw.debug_sync_collection_instance_records(fixture.scene);

  EXPECT_EQ(fixture.importer->runtime->error_state, USD_DIRECT_ERROR_FILE_NOT_FOUND);
  EXPECT_EQ(fixture.importer->runtime->load_state, USD_DIRECT_LOAD_IDLE);
  EXPECT_EQ(fixture.importer->runtime->loaded_prims, 0);
  EXPECT_EQ(fixture.importer->runtime->total_prims, 0);

  direct_draw.clear_scene(fixture.scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_collection_load_reports_error_on_importer)

static void test_usd_direct_collection_load_reports_status_on_importer()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string stage_path = create_preview_surface_stage();
  ASSERT_FALSE(stage_path.empty());
  CollectionInstanceFixture fixture(stage_path);
  fixture.importer->runtime->error_state = USD_DIRECT_ERROR_PARSE_ERROR;

  USDDirectDraw direct_draw;
  direct_draw.debug_sync_collection_instance_records(fixture.scene);

  EXPECT_EQ(fixture.importer->runtime->error_state, USD_DIRECT_ERROR_NONE);
  EXPECT_EQ(fixture.importer->runtime->load_state, USD_DIRECT_LOAD_LOADED);
  EXPECT_EQ(fixture.importer->runtime->loaded_prims, 1);
  EXPECT_EQ(fixture.importer->runtime->total_prims, 1);

  direct_draw.clear_scene(fixture.scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_collection_load_reports_status_on_importer)

static void test_usd_direct_scene_collection_draws_at_identity_and_is_not_selectable()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_value_clip_xforms.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct value-clip fixture not found: " << stage_path;
    return;
  }

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  /* The same stage instanced by an Empty at the origin gives the untransformed result. */
  CollectionInstanceFixture reference_scene_source(stage_path);
  Scene *reference_scene = reference_scene_source.scene;
  reference_scene->r.cfra = 12;
  reference_scene->r.frs_sec = 24;
  reference_scene->r.frs_sec_base = 1.0f;
  USDDirectDraw reference_draw;
  Span<DrawInstance> reference = reference_draw.debug_reload_source(
      reference_scene, USDSourceKey{reference_scene_source.collection});
  ASSERT_EQ(reference.size(), 1);
  const float4x4 reference_transform = reference[0].transform;

  SceneCollectionFixture fixture(stage_path, 12);
  USDDirectDraw direct_draw;
  direct_draw.debug_sync_collection_instance_records(fixture.scene);

  EXPECT_EQ(direct_draw.debug_stage_record_count_for_source(fixture.scene,
                                                            USDSourceKey{fixture.collection}),
            1);
  const Span<DrawInstance> instances = direct_draw.debug_cached_stage_instances_for_scene(
      fixture.scene);
  ASSERT_EQ(instances.size(), 1);
  EXPECT_EQ(instances[0].transform, reference_transform);
  EXPECT_EQ(fixture.importer->runtime->load_state, USD_DIRECT_LOAD_LOADED);

  EXPECT_TRUE(direct_draw.selection_draws_for_scene(fixture.scene, nullptr).is_empty());
  EXPECT_TRUE(direct_draw.collection_instance_highlights_for_scene(fixture.scene, nullptr, nullptr)
                  .is_empty());

  /* Clearing the reference removes the placement and its record. */
  fixture.scene->usd_background_collection = nullptr;
  direct_draw.debug_sync_collection_instance_records(fixture.scene);
  EXPECT_EQ(direct_draw.debug_stage_record_count_for_scene(fixture.scene), 0);

  direct_draw.clear_scene(fixture.scene);
  reference_draw.clear_scene(reference_scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_scene_collection_draws_at_identity_and_is_not_selectable)

static void test_usd_direct_scene_collection_uses_importer_time_mapping()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_value_clip_xforms.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct value-clip fixture not found: " << stage_path;
    return;
  }

  /* Cube x at playhead 6: frame mode 1, seconds mode 10; at playhead 12: frame mode 10. */
  auto cube_x_with_mapping = [&](const int frame, const USDTimeMapping &mapping) {
    geometry_cache_clear_for_tests();
    material_cache_clear_for_tests();
    SceneCollectionFixture fixture(stage_path, frame);
    fixture.importer->time_mapping = mapping;
    USDDirectDraw direct_draw;
    direct_draw.debug_sync_collection_instance_records(fixture.scene);
    const Span<DrawInstance> instances = direct_draw.debug_cached_stage_instances_for_scene(
        fixture.scene);
    EXPECT_EQ(instances.size(), 1);
    const float x = instances.size() == 1 ? instances[0].transform.location().x : -1.0f;
    direct_draw.clear_scene(fixture.scene);
    return x;
  };

  USDTimeMapping mapping = {};
  mapping.mode = USD_TIME_MAPPING_MODE_FRAME;
  mapping.speed = 1.0f;
  EXPECT_NEAR(cube_x_with_mapping(6, mapping), 1.0f, 0.0001f);

  mapping.mode = USD_TIME_MAPPING_MODE_SECONDS;
  EXPECT_NEAR(cube_x_with_mapping(6, mapping), 10.0f, 0.0001f);

  mapping.mode = USD_TIME_MAPPING_MODE_FRAME;
  mapping.frame_offset = 6.0f;
  EXPECT_NEAR(cube_x_with_mapping(6, mapping), 10.0f, 0.0001f);

  mapping.frame_offset = 0.0f;
  mapping.speed = 2.0f;
  EXPECT_NEAR(cube_x_with_mapping(6, mapping), 10.0f, 0.0001f);

  mapping.speed = 1.0f;
  mapping.flag |= USD_TIME_MAPPING_USE_OVERRIDE;
  mapping.override_frame = 12.0f;
  EXPECT_NEAR(cube_x_with_mapping(6, mapping), 10.0f, 0.0001f);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_scene_collection_uses_importer_time_mapping)

/* With the system running, draw sync asks for a job for the placement's source and draws nothing
 * until chunks arrive; the stage is not read synchronously. */
static void test_usd_direct_collection_instance_requests_job_instead_of_sync_load()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string stage_path = create_preview_surface_stage();
  ASSERT_FALSE(stage_path.empty());
  CollectionInstanceFixture fixture(stage_path);
  const USDSourceKey source{fixture.collection};

  provider->debug_sync_collection_instance_records(fixture.scene);

  EXPECT_TRUE(system.has_pending_job_request(fixture.scene, source));
  EXPECT_EQ(provider->debug_stage_record_count_for_source(fixture.scene, source), 1);
  EXPECT_TRUE(provider->debug_cached_stage_instances_for_scene(fixture.scene).is_empty());
  EXPECT_NE(fixture.importer->runtime->load_state, USD_DIRECT_LOAD_LOADED);
  EXPECT_TRUE(BLI_listbase_is_empty(&fixture.importer->prim_paths));

  system.kill_all_jobs(nullptr);
  provider->clear_scene(fixture.scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_direct_collection_instance_requests_job_instead_of_sync_load)

/* One job result per source reaches every Empty instancing it, each at its own transform. */
static void test_usd_direct_collection_job_chunks_reach_every_placement()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string stage_path = create_preview_surface_stage();
  ASSERT_FALSE(stage_path.empty());
  CollectionInstanceFixture fixture(stage_path);
  Object *second = BKE_object_add_only_object(fixture.bmain, OB_EMPTY, "Empty2");
  second->transflag |= OB_DUPLICOLLECTION;
  second->instance_collection = fixture.collection;
  BKE_collection_object_add(fixture.bmain, fixture.scene->master_collection, second);

  bke::ObjectRuntime first_runtime;
  bke::ObjectRuntime second_runtime;
  first_runtime.select_id = 1;
  second_runtime.select_id = 2;
  first_runtime.object_to_world = math::from_location<float4x4>(float3(2.0f, 0.0f, 0.0f));
  second_runtime.object_to_world = math::from_location<float4x4>(float3(0.0f, 5.0f, 0.0f));
  bke::ObjectRuntime *first_original = fixture.empty->runtime;
  bke::ObjectRuntime *second_original = second->runtime;
  fixture.empty->runtime = &first_runtime;
  second->runtime = &second_runtime;
  fixture.empty->base_flag = BASE_SELECTABLE;
  second->base_flag = BASE_SELECTABLE;

  USDGeometryProcessor processor;
  USDDirectDraw direct_draw;
  const USDSourceKey source{fixture.collection};

  MeshData mesh;
  mesh.positions = {
      float3(-1.0f, -1.0f, 0.0f), float3(1.0f, -1.0f, 0.0f), float3(0.0f, 1.0f, 0.0f)};
  mesh.indices = {0, 1, 2};
  mesh.prim_path = "/World/Mesh";
  const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
      stage_path, "", "/World", pxr::UsdTimeCode::Default(), mesh);
  EXPECT_TRUE(direct_draw.adopt_mesh_for_source(
      fixture.scene,
      source,
      key,
      mesh,
      [&]() { return processor.process_mesh(mesh); },
      nullptr,
      []() { return MaterialData(); },
      1,
      pxr::UsdTimeCode::Default()));

  const Vector<SelectionDraw> draws = direct_draw.selection_draws_for_scene(fixture.scene,
                                                                            nullptr);
  ASSERT_EQ(draws.size(), 2);
  Vector<float3> locations;
  for (const SelectionDraw &draw : draws) {
    locations.append(draw.transform.location());
  }
  EXPECT_TRUE(locations.contains(float3(2.0f, 0.0f, 0.0f)));
  EXPECT_TRUE(locations.contains(float3(0.0f, 5.0f, 0.0f)));

  direct_draw.clear_scene(fixture.scene);
  fixture.empty->runtime = first_original;
  second->runtime = second_original;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_collection_job_chunks_reach_every_placement)

/* The importer's Scale, times the stage's meters per unit when Apply Unit Conversion Scale is on,
 * scales the drawn stage about its placement, and changes apply without reloading. */
static void test_usd_direct_collection_importer_scale_and_units()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string stage_path = create_preview_surface_stage();
  ASSERT_FALSE(stage_path.empty());
  CollectionInstanceFixture fixture(stage_path);

  bke::ObjectRuntime runtime;
  runtime.select_id = 1;
  runtime.object_to_world = math::from_location<float4x4>(float3(2.0f, 0.0f, 0.0f));
  bke::ObjectRuntime *original_runtime = fixture.empty->runtime;
  fixture.empty->runtime = &runtime;
  fixture.empty->base_flag = BASE_SELECTABLE;

  USDGeometryProcessor processor;
  USDDirectDraw direct_draw;
  const USDSourceKey source{fixture.collection};

  MeshData mesh;
  mesh.positions = {
      float3(-1.0f, -1.0f, 0.0f), float3(1.0f, -1.0f, 0.0f), float3(0.0f, 1.0f, 0.0f)};
  mesh.indices = {0, 1, 2};
  mesh.prim_path = "/World/Mesh";
  mesh.transform = math::from_location<float4x4>(float3(0.0f, 0.0f, 100.0f));
  const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
      stage_path, "", "/World", pxr::UsdTimeCode::Default(), mesh);
  ASSERT_TRUE(direct_draw.adopt_mesh_for_source(
      fixture.scene,
      source,
      key,
      mesh,
      [&]() { return processor.process_mesh(mesh); },
      nullptr,
      []() { return MaterialData(); },
      1,
      pxr::UsdTimeCode::Default()));

  auto drawn_transform = [&]() {
    direct_draw.debug_sync_collection_instance_records(fixture.scene);
    const Vector<SelectionDraw> draws = direct_draw.selection_draws_for_scene(fixture.scene,
                                                                              nullptr);
    EXPECT_EQ(draws.size(), 1);
    return draws.is_empty() ? float4x4::identity() : draws.first().transform;
  };
  auto expect_scale = [&](const float scale) {
    const float4x4 transform = drawn_transform();
    EXPECT_NEAR(transform.x_axis().x, scale, 1e-5f);
    EXPECT_NEAR(transform.z_axis().z, scale, 1e-5f);
    EXPECT_NEAR(transform.location().x, 2.0f, 1e-5f);
    EXPECT_NEAR(transform.location().z, 100.0f * scale, 1e-4f);
  };

  /* Stage units are unknown until the stage metadata arrives. */
  expect_scale(1.0f);
  EXPECT_EQ(fixture.importer->runtime->meters_per_unit, 0.0);

  USDStageTimeMetadata centimeters;
  centimeters.meters_per_unit = 0.01;
  direct_draw.set_stage_time_metadata_for_source(fixture.scene, source, centimeters);
  expect_scale(0.01f);
  EXPECT_EQ(fixture.importer->runtime->meters_per_unit, 0.01);

  IDPropertyTemplate scale_value{};
  scale_value.f = 2.0f;
  IDP_AddToGroup(fixture.importer->import_properties, IDP_New(IDP_FLOAT, &scale_value, "scale"));
  expect_scale(0.02f);

  IDPropertyTemplate apply_value{};
  apply_value.i = 0;
  IDP_AddToGroup(fixture.importer->import_properties,
                 IDP_New(IDP_BOOLEAN, &apply_value, "apply_unit_conversion_scale"));
  expect_scale(2.0f);

  direct_draw.clear_scene(fixture.scene);
  fixture.empty->runtime = original_runtime;
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
}
DRAW_TEST(usd_direct_collection_importer_scale_and_units)

/* A topology-animated mesh in a Collection instance asks its own source's job for the new
 * topology (no scene background involved), and the result lands in that placement's record. */
static void test_usd_direct_collection_instance_structural_animation_reloads_from_own_stage()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_topology.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  CollectionInstanceFixture fixture(stage_path);
  const USDSourceKey source{fixture.collection};
  USDGeometryProcessor processor;
  USDStageReader reader;

  const auto adopt_frame = [&](const int frame, const bool replace) {
    EXPECT_TRUE(reader.load_stage(stage_path, "/World", pxr::UsdTimeCode(double(frame))));
    EXPECT_EQ(reader.get_meshes().size(), 1);
    if (reader.get_meshes().size() != 1) {
      return false;
    }
    const MeshData &mesh = reader.get_meshes().first();
    const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
        stage_path, "", "/World", pxr::UsdTimeCode(double(frame)), mesh);
    return provider->adopt_mesh_for_source(
        fixture.scene,
        source,
        key,
        mesh,
        [&]() { return processor.process_mesh(mesh); },
        nullptr,
        []() { return MaterialData(); },
        frame,
        pxr::UsdTimeCode(double(frame)),
        replace);
  };

  ASSERT_TRUE(adopt_frame(1, false));
  Span<DrawInstance> instances = provider->debug_cached_stage_instances_for_scene(fixture.scene);
  ASSERT_EQ(instances.size(), 1);
  EXPECT_EQ(instances[0].animation_flags, USD_PRIM_ANIMATION_TOPOLOGY);
  ASSERT_NE(instances[0].geometry, nullptr);
  EXPECT_EQ(instances[0].geometry->vertex_count, 3);

  fixture.scene->r.cfra = 2;
  const USDPerFrameDispatchStats stats = provider->debug_resample_animated_for_frame(
      fixture.scene, fixture.scene->r.cfra);
  EXPECT_EQ(stats.async_count, 1);
  EXPECT_TRUE(system.has_pending_job_request(fixture.scene, source));
  EXPECT_TRUE(system.pending_job_request_is_targeted(fixture.scene, source));
  const Vector<std::string> target_paths = system.pending_job_request_prim_paths(fixture.scene,
                                                                                 source);
  EXPECT_TRUE(string_span_contains(target_paths.as_span(), "/World/TopologyChanging"));

  /* The job's targeted result replaces the geometry in the placement's record. */
  ASSERT_TRUE(adopt_frame(2, true));
  instances = provider->debug_cached_stage_instances_for_scene(fixture.scene);
  ASSERT_EQ(instances.size(), 1);
  ASSERT_NE(instances[0].geometry, nullptr);
  EXPECT_EQ(instances[0].geometry->vertex_count, 4);
  EXPECT_EQ(instances[0].geometry_key.time_code, pxr::UsdTimeCode(2.0));

  system.kill_all_jobs(nullptr);
  provider->clear_scene(fixture.scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_direct_collection_instance_structural_animation_reloads_from_own_stage)

/* Two Empties instance one topology-animated Collection, one with a frame offset. Each asks for
 * the topology at its own mapped time, and each targeted result lands only in the placement mapped
 * to that time. */
static void test_usd_direct_collection_instance_structural_offset_placements_keep_own_time()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = test_usd_direct_animation_fixture_path(
      "usd_direct_anim_topology.usda");
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct animation fixture not found: " << stage_path;
    return;
  }

  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  CollectionInstanceFixture fixture(stage_path);
  Object *offset_empty = BKE_object_add_only_object(fixture.bmain, OB_EMPTY, "Offset");
  offset_empty->transflag |= OB_DUPLICOLLECTION;
  offset_empty->instance_collection = fixture.collection;
  offset_empty->usd_time_mapping.frame_offset = 1.0f;
  BKE_collection_object_add(fixture.bmain, fixture.scene->master_collection, offset_empty);
  const USDSourceKey source{fixture.collection};
  USDGeometryProcessor processor;
  USDStageReader reader;

  /* Adopt the topology sampled at \a time the way a job result is adopted. */
  const auto adopt_time = [&](const double time, const bool replace) {
    EXPECT_TRUE(reader.load_stage(stage_path, "/World", pxr::UsdTimeCode(time)));
    EXPECT_EQ(reader.get_meshes().size(), 1);
    if (reader.get_meshes().size() != 1) {
      return false;
    }
    const MeshData &mesh = reader.get_meshes().first();
    const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
        stage_path, "", "/World", pxr::UsdTimeCode(time), mesh);
    return provider->adopt_mesh_for_source(
        fixture.scene,
        source,
        key,
        mesh,
        [&]() { return processor.process_mesh(mesh); },
        nullptr,
        []() { return MaterialData(); },
        fixture.scene->r.cfra,
        pxr::UsdTimeCode(time),
        replace);
  };
  const auto time_of = [&](const Object *owner) {
    const Span<DrawInstance> instances = provider->debug_cached_instances_for_owner(fixture.scene,
                                                                                    owner);
    EXPECT_EQ(instances.size(), 1);
    return instances.size() == 1 ? instances[0].geometry_key.time_code.GetValue() : -1.0;
  };

  ASSERT_TRUE(adopt_time(1.0, false));
  ASSERT_EQ(provider->debug_stage_record_count_for_source(fixture.scene, source), 2);

  /* At frame 2 each placement asks for the topology at its own mapped time. */
  fixture.scene->r.cfra = 2;
  USDPerFrameDispatchStats stats = provider->debug_resample_animated_for_frame(
      fixture.scene, fixture.scene->r.cfra);
  EXPECT_EQ(stats.async_count, 2);
  const Vector<double> time_codes = system.pending_job_request_time_codes(
      fixture.scene, source, "/World/TopologyChanging");
  EXPECT_EQ(time_codes.size(), 2);
  EXPECT_TRUE(time_codes.contains(2.0));
  EXPECT_TRUE(time_codes.contains(3.0));

  /* Each targeted result replaces only the placement mapped to its time. */
  EXPECT_TRUE(adopt_time(2.0, true));
  EXPECT_EQ(time_of(fixture.empty), 2.0);
  EXPECT_EQ(time_of(offset_empty), 1.0);
  EXPECT_TRUE(adopt_time(3.0, true));
  EXPECT_EQ(time_of(fixture.empty), 2.0);
  EXPECT_EQ(time_of(offset_empty), 3.0);

  /* Both placements are current, so the same frame asks for nothing more. */
  system.kill_all_jobs(nullptr);
  stats = provider->debug_resample_animated_for_frame(fixture.scene, fixture.scene->r.cfra);
  EXPECT_EQ(stats.async_count, 0);
  EXPECT_FALSE(system.has_pending_job_request(fixture.scene, source));

  provider->clear_scene(fixture.scene);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_direct_collection_instance_structural_offset_placements_keep_own_time)

static void test_usd_direct_point_instancer_skips_invalid_and_non_mesh_prototypes()
{
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_point_instancer_stage("point_instancer_invalid.usda",
                                                              true);
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD PointInstancer test stage";
    return;
  }

  SceneCollectionFixture scene_source(stage_path, 67);
  Scene *scene = scene_source.scene;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  USDDirectDraw direct_draw;
  const Span<DrawInstance> instances = source_instances(direct_draw, scene);

  ASSERT_EQ(instances.size(), 2);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 2);

  Manager manager;
  manager.begin_sync();
  direct_draw.debug_submit_scene_resource_handles(scene, manager, scene->r.cfra);

  ASSERT_EQ(manager.resource_handle_count(), 5u);
  for (uint i = 1; i < manager.resource_handle_count(); i++) {
    EXPECT_TRUE(drw_bounds_are_valid(manager.bounds_buf.current()[i]));
  }

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_point_instancer_skips_invalid_and_non_mesh_prototypes)

static void test_usd_stage_reader_scene_graph_instances_share_prototype_mesh()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_scene_graph_reference_stage("scene_graph_instances.usda",
                                                                    true);
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD scene-graph instance test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path)) << "USDStageReader failed to load native instances";

  const Vector<MeshData> &meshes = reader.get_meshes();
  ASSERT_EQ(meshes.size(), 1);
  const MeshData &mesh = meshes.first();
  EXPECT_NE(mesh.prim_path.find("__Prototype"), std::string::npos);
  EXPECT_EQ(mesh.instance_transforms.size(), 2);
  EXPECT_NEAR(mesh.base_color.z, 0.9f, 0.0001f);

  pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(stage_path);
  ASSERT_TRUE(stage);
  pxr::UsdGeomXformCache xform_cache(pxr::UsdTimeCode::Default());
  const pxr::UsdPrim instance_a_mesh = stage->GetPrimAtPath(pxr::SdfPath("/World/InstanceA/Mesh"));
  const pxr::UsdPrim instance_b_mesh = stage->GetPrimAtPath(pxr::SdfPath("/World/InstanceB/Mesh"));
  ASSERT_TRUE(instance_a_mesh);
  ASSERT_TRUE(instance_b_mesh);

  expect_matrix_near(mesh.instance_transforms[0],
                     xform_cache.GetLocalToWorldTransform(instance_a_mesh));
  expect_matrix_near(mesh.instance_transforms[1],
                     xform_cache.GetLocalToWorldTransform(instance_b_mesh));

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_scene_graph_instances_share_prototype_mesh)

static void test_usd_stage_reader_non_instanceable_references_are_plain_meshes()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = create_scene_graph_reference_stage(
      "scene_graph_non_instanceable_refs.usda", false);
  if (stage_path.empty() || !BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "Unable to create USD non-instanceable reference test stage";
    return;
  }

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path)) << "USDStageReader failed to load references";

  const Vector<MeshData> &meshes = reader.get_meshes();
  ASSERT_EQ(meshes.size(), 2);
  for (const MeshData &mesh : meshes) {
    EXPECT_TRUE(mesh.instance_transforms.is_empty());
  }

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_non_instanceable_references_are_plain_meshes)

static void test_usd_stage_reader_scene_graph_instances_keep_per_instance_material()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = usd_direct_temp_stage_path("scene_graph_instance_materials.usda");
  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    GTEST_SKIP() << "Unable to create USD per-instance material test stage";
    return;
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Asset"));
  define_triangle_mesh(stage, pxr::SdfPath("/Asset/Mesh"), pxr::GfVec3f(0.8f));
  const pxr::UsdShadeMaterial red = pxr::UsdShadeMaterial::Define(
      stage, pxr::SdfPath("/World/Looks/Red"));
  const pxr::UsdShadeMaterial blue = pxr::UsdShadeMaterial::Define(
      stage, pxr::SdfPath("/World/Looks/Blue"));

  /* Instances of one prototype that differ in the material, purpose and animation authored on
   * the instance prims. The first one has the guide purpose, so it is not drawn. */
  auto define_instance = [&](const char *path, const pxr::UsdShadeMaterial &material) {
    pxr::UsdGeomXform instance = pxr::UsdGeomXform::Define(stage, pxr::SdfPath(path));
    instance.GetPrim().GetReferences().AddInternalReference(pxr::SdfPath("/Asset"));
    instance.GetPrim().SetInstanceable(true);
    pxr::UsdShadeMaterialBindingAPI::Apply(instance.GetPrim()).Bind(material);
    return instance;
  };
  pxr::UsdGeomXform guide = define_instance("/World/GuideInstance", red);
  guide.CreatePurposeAttr().Set(pxr::UsdGeomTokens->guide);
  guide.AddTranslateOp().Set(pxr::GfVec3d(5.0, 0.0, 0.0));
  define_instance("/World/RedInstance", red).AddTranslateOp().Set(pxr::GfVec3d(10.0, 0.0, 0.0));
  pxr::UsdGeomXformOp blue_translate =
      define_instance("/World/BlueInstance", blue).AddTranslateOp();
  for (const double frame : {1.0, 2.0, 3.0}) {
    blue_translate.Set(pxr::GfVec3d(18.0 + frame, 0.0, 0.0), pxr::UsdTimeCode(frame));
  }
  stage->GetRootLayer()->Save();

  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood neighborhood = io::usd::resolve_time_neighborhood(
      samples.as_span(), pxr::UsdTimeCode(2.0), MotionShutter{-1.0, 1.0});

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood))
      << "USDStageReader failed to load native instances";

  ASSERT_EQ(reader.get_meshes().size(), 2);
  const MeshData *red_mesh = reader_find_mesh_material(reader, "/World/Looks/Red");
  const MeshData *blue_mesh = reader_find_mesh_material(reader, "/World/Looks/Blue");
  ASSERT_NE(red_mesh, nullptr);
  ASSERT_NE(blue_mesh, nullptr);
  ASSERT_EQ(red_mesh->instance_transforms.size(), 1);
  ASSERT_EQ(blue_mesh->instance_transforms.size(), 1);
  EXPECT_NEAR(red_mesh->instance_transforms[0].location().x, 10.0f, 0.0001f);
  EXPECT_NEAR(blue_mesh->instance_transforms[0].location().x, 20.0f, 0.0001f);

  EXPECT_FALSE(red_mesh->has_transform_motion);
  EXPECT_EQ(red_mesh->animation_flags & USD_PRIM_ANIMATION_XFORM, 0u);
  EXPECT_TRUE(blue_mesh->has_transform_motion);
  EXPECT_NE(blue_mesh->animation_flags & USD_PRIM_ANIMATION_XFORM, 0u);
  ASSERT_EQ(blue_mesh->previous_instance_transforms.size(), 1);
  ASSERT_EQ(blue_mesh->next_instance_transforms.size(), 1);
  EXPECT_NEAR(blue_mesh->previous_instance_transforms[0].location().x, 19.0f, 0.0001f);
  EXPECT_NEAR(blue_mesh->next_instance_transforms[0].location().x, 21.0f, 0.0001f);

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_scene_graph_instances_keep_per_instance_material)

static void test_usd_stage_reader_nested_point_instancer_with_external_prototypes_is_animated()
{
  UsdStageCacheGuard stage_cache_guard;
#if !defined(WITH_USD_DIRECT_VIEWPORT) || !defined(WITH_USD)
  GTEST_SKIP() << "WITH_USD_DIRECT_VIEWPORT and WITH_USD required";
  return;
#endif

  const std::string stage_path = usd_direct_temp_stage_path(
      "nested_point_instancer_external.usda");
  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    GTEST_SKIP() << "Unable to create USD nested PointInstancer test stage";
    return;
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());
  /* A static outer instancer of an inner instancer with animated positions, whose prototype is
   * outside the inner instancer. */
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World/Protos"));
  pxr::UsdGeomMesh leaf = define_triangle_mesh(
      stage, pxr::SdfPath("/World/Protos/Leaf"), pxr::GfVec3f(0.8f));
  pxr::UsdGeomPointInstancer inner = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/World/Protos/Inner"));
  inner.GetPrototypesRel().SetTargets({leaf.GetPath()});
  inner.CreateProtoIndicesAttr().Set(pxr::VtArray<int>{0});
  pxr::UsdAttribute inner_positions = inner.CreatePositionsAttr();
  for (const double frame : {1.0, 2.0}) {
    inner_positions.Set(pxr::VtArray<pxr::GfVec3f>{pxr::GfVec3f(float(frame), 0.0f, 0.0f)},
                        pxr::UsdTimeCode(frame));
  }
  pxr::UsdGeomPointInstancer outer = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/World/Outer"));
  outer.GetPrototypesRel().SetTargets({inner.GetPath()});
  outer.CreateProtoIndicesAttr().Set(pxr::VtArray<int>{0});
  outer.CreatePositionsAttr().Set(pxr::VtArray<pxr::GfVec3f>{pxr::GfVec3f(0.0f, 5.0f, 0.0f)});
  stage->GetRootLayer()->Save();

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(1.0)))
      << "USDStageReader failed to load nested instancers";
  ASSERT_EQ(reader.get_meshes().size(), 1);
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/Protos/Leaf");
  ASSERT_NE(mesh, nullptr);
  ASSERT_EQ(mesh->instance_transforms.size(), 1);
  EXPECT_NEAR(mesh->instance_transforms[0].location().x, 1.0f, 0.0001f);
  EXPECT_NEAR(mesh->instance_transforms[0].location().y, 5.0f, 0.0001f);
  EXPECT_NE(mesh->animation_flags & USD_PRIM_ANIMATION_INSTANCER, 0u);

  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_stage_reader_nested_point_instancer_with_external_prototypes_is_animated)

/* --------------------------------------------------------------------------------------------
 * Live-update regression coverage.
 *
 * These tests drive the whole live-update cycle through the USDDirectSystem singleton against a
 * real on-disk USD fixture: prime the draw output, mutate the authored stage on disk, run the
 * file-watch poll + dirty classification/invalidation, then re-load the scene synchronously and
 * assert the change reached the visible draw instances. They observe the same public state a
 * user-facing viewport refresh depends on (draw-instance transforms/materials and USD Direct
 * load/error state), not internal timing.
 *
 * POSIX-only: the deterministic mtime stamping uses utimes(), so the block is skipped on Windows
 * (matching the live-watch coverage in eevee_surface_provider_registry_test.cc).
 * ------------------------------------------------------------------------------------------ */
#if defined(WITH_USD_DIRECT_VIEWPORT) && defined(WITH_USD) && !defined(WIN32)

#  include <sys/time.h>

/* Author a single-triangle mesh under /World/Mesh with a translate op and a UsdPreviewSurface
 * material bound to it. Re-callable on the same path so a test can mutate the live fixture: the
 * file is removed first so the rewrite is a clean stage. */
static std::string write_live_mesh_stage(const std::string &stage_path,
                                         const pxr::GfVec3d &translate,
                                         const pxr::GfVec3f &diffuse_color)
{
  /* The USD Direct stage cache keeps opened stages (and thus their root SdfLayers) alive across
   * frames. Release any cached hold on this path before re-authoring so UsdStage::CreateNew can
   * recreate the layer; this mirrors an external editor replacing the file on disk, which the
   * live-watch invalidation path (cache_invalidate_stage) reloads in production. */
  cache_invalidate_stage(stage_path);

  if (BLI_exists(stage_path.c_str())) {
    BLI_delete(stage_path.c_str(), false, false);
  }

  pxr::UsdStageRefPtr stage = create_z_up_test_stage(stage_path);
  if (!stage) {
    return {};
  }

  pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/World"));
  stage->SetDefaultPrim(world.GetPrim());

  pxr::UsdGeomMesh mesh = define_triangle_mesh(stage, pxr::SdfPath("/World/Mesh"), diffuse_color);
  pxr::UsdGeomXformable(mesh.GetPrim()).AddTranslateOp().Set(translate);

  pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage,
                                                                 pxr::SdfPath("/World/Material"));
  pxr::UsdShadeShader shader = pxr::UsdShadeShader::Define(
      stage, pxr::SdfPath("/World/Material/PreviewSurface"));
  shader.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPreviewSurface")));
  shader.CreateInput(pxr::TfToken("diffuseColor"), pxr::SdfValueTypeNames->Color3f)
      .Set(diffuse_color);
  shader.CreateOutput(pxr::TfToken("surface"), pxr::SdfValueTypeNames->Token);
  material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), pxr::TfToken("surface"));
  pxr::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);

  stage->GetRootLayer()->Save();
  return stage_path;
}

/* Bump a fixture's on-disk modification time to a known value so the file-watch poll detects the
 * edit deterministically regardless of filesystem timestamp granularity. */
static bool stamp_mtime(const std::string &path, const time_t mtime)
{
  struct timeval times[2];
  times[0].tv_sec = mtime;
  times[0].tv_usec = 0;
  times[1].tv_sec = mtime;
  times[1].tv_usec = 0;
  return utimes(path.c_str(), times) == 0;
}

/* Run one live-update settle: invalidate caches and re-request the auto-refresh conversion for the
 * dirtied source, then synchronously re-load the stage from disk as the job would, so the rebuilt
 * draw instances can be inspected. Mirrors what the main-thread tick (poll ->
 * process_pending_dirty_scenes -> scheduled job) ultimately produces in the viewport. */
static Span<DrawInstance> settle_live_update(USDDirectSystem &system,
                                             USDDirectDraw *provider,
                                             Scene *scene,
                                             const USDSourceKey &source)
{
  system.process_pending_dirty_scenes();
  return provider->debug_reload_source(scene, source);
}

/* A Collection source with auto update, shown once in a scene. */
struct LiveSourceFixture : CollectionInstanceFixture {
  USDSourceKey source;

  LiveSourceFixture(const std::string &stage_path, const int draw_mode)
      : CollectionInstanceFixture(stage_path)
  {
    importer->flag |= IO_HANDLER_USD_AUTO_UPDATE;
    importer->draw_mode = draw_mode;
    source = {collection};
  }
};

static void test_usd_live_update_mesh_transform_reaches_viewport()
{
  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  system.set_live_refresh_debounce_seconds(0.0);
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string stage_path = usd_direct_temp_stage_path("live_transform.usda");
  ASSERT_FALSE(
      write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 2.0), pxr::GfVec3f(0.5f)).empty());
  ASSERT_TRUE(stamp_mtime(stage_path, 1000));

  {
    LiveSourceFixture fixture(stage_path, USD_DIRECT_DRAW_SOLID);
    Scene *scene = fixture.scene;
    const USDSourceKey source = fixture.source;

    /* Prime the viewport with the initial transform. */
    Span<DrawInstance> instances = provider->debug_reload_source(scene, source);
    ASSERT_EQ(instances.size(), 1);
    EXPECT_NEAR(instances.first().transform.location().z, 2.0f, 0.0001f);

    system.register_live_watch(scene, source);
    ASSERT_TRUE(system.has_live_watch(scene, source));

    /* Author a new transform on disk and bump the mtime: the poll flags the source dirty. */
    ASSERT_FALSE(write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 5.0), pxr::GfVec3f(0.5f))
                     .empty());
    ASSERT_TRUE(stamp_mtime(stage_path, 2000));
    EXPECT_EQ(system.poll_live_watches(), 1);
    ASSERT_TRUE(system.has_pending_dirty_scene(scene, source));

    /* The auto-update cycle rebuilds the draw output with the new transform. */
    instances = settle_live_update(system, provider, scene, source);
    ASSERT_EQ(instances.size(), 1);
    EXPECT_NEAR(instances.first().transform.location().z, 5.0f, 0.0001f);
    EXPECT_TRUE(system.has_pending_job_request(scene, source));

    system.kill_all_jobs(nullptr);
    system.clear_scene_data(scene);
  }
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_live_update_mesh_transform_reaches_viewport)

static void test_usd_live_update_material_change_rebuilds_draw_output()
{
  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  system.set_live_refresh_debounce_seconds(0.0);
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string stage_path = usd_direct_temp_stage_path("live_material.usda");
  ASSERT_FALSE(write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0), pxr::GfVec3f(0.1f, 0.2f, 0.3f))
                   .empty());
  ASSERT_TRUE(stamp_mtime(stage_path, 1000));

  {
    LiveSourceFixture fixture(stage_path, USD_DIRECT_DRAW_MATERIAL);
    Scene *scene = fixture.scene;
    const USDSourceKey source = fixture.source;

    /* Prime the viewport with the initial material color. */
    Span<DrawInstance> instances = provider->debug_reload_source(scene, source);
    ASSERT_EQ(instances.size(), 1);
    ASSERT_TRUE(instances.first().has_material_cache_reference);
    ASSERT_NE(instances.first().cached_material_data, nullptr);
    EXPECT_FLOAT_EQ(instances.first().cached_material_data->base_color.x, 0.1f);

    /* The material's shared cache entry is keyed by stage+material path. Without invalidation a
     * rewrite of the same material would return the stale cached color, so a passing assertion
     * below proves the live-update path drops the material cache entry and rebuilds it. */

    system.register_live_watch(scene, source);
    ASSERT_TRUE(system.has_live_watch(scene, source));

    /* Re-author the material with a new diffuse color on disk. */
    ASSERT_FALSE(
        write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0), pxr::GfVec3f(0.9f, 0.8f, 0.7f))
            .empty());
    ASSERT_TRUE(stamp_mtime(stage_path, 2000));
    EXPECT_EQ(system.poll_live_watches(), 1);
    ASSERT_TRUE(system.has_pending_dirty_scene(scene, source));

    instances = settle_live_update(system, provider, scene, source);
    ASSERT_EQ(instances.size(), 1);
    ASSERT_TRUE(instances.first().has_material_cache_reference);
    ASSERT_NE(instances.first().cached_material_data, nullptr);
    EXPECT_FLOAT_EQ(instances.first().cached_material_data->base_color.x, 0.9f);
    EXPECT_FLOAT_EQ(instances.first().cached_material_data->base_color.y, 0.8f);
    EXPECT_FLOAT_EQ(instances.first().cached_material_data->base_color.z, 0.7f);

    system.kill_all_jobs(nullptr);
    system.clear_scene_data(scene);
  }
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_live_update_material_change_rebuilds_draw_output)

static void test_usd_live_update_rapid_changes_coalesce_to_single_rebuild()
{
  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  /* Non-zero debounce so a burst of writes within the window coalesces. */
  system.set_live_refresh_debounce_seconds(0.5);

  const std::string stage_path = usd_direct_temp_stage_path("live_rapid.usda");
  ASSERT_FALSE(
      write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 1.0), pxr::GfVec3f(0.5f)).empty());
  ASSERT_TRUE(stamp_mtime(stage_path, 1000));

  {
    LiveSourceFixture fixture(stage_path, USD_DIRECT_DRAW_SOLID);
    Scene *scene = fixture.scene;
    const USDSourceKey source = fixture.source;
    provider->debug_reload_source(scene, source);
    system.register_live_watch(scene, source);
    ASSERT_TRUE(system.has_live_watch(scene, source));

    /* A burst of rapid on-disk edits, each within the debounce window of the previous one. None is
     * promoted to a rebuild while the file keeps changing. */
    ASSERT_FALSE(write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 2.0), pxr::GfVec3f(0.5f))
                     .empty());
    ASSERT_TRUE(stamp_mtime(stage_path, 2000));
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/10.0), 0);
    ASSERT_FALSE(write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 3.0), pxr::GfVec3f(0.5f))
                     .empty());
    ASSERT_TRUE(stamp_mtime(stage_path, 3000));
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/10.2), 0);
    ASSERT_FALSE(write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 7.0), pxr::GfVec3f(0.5f))
                     .empty());
    ASSERT_TRUE(stamp_mtime(stage_path, 4000));
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/10.4), 0);
    EXPECT_FALSE(system.has_pending_dirty_scene(scene, source));

    /* Once the file is stable for the whole window, the burst coalesces into exactly one
     * promotion. */
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/11.0), 1);
    ASSERT_TRUE(system.has_pending_dirty_scene(scene, source));
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/12.0), 0);

    /* The single rebuild reflects the final authored transform (z=7), not an intermediate one. */
    Span<DrawInstance> instances = settle_live_update(system, provider, scene, source);
    ASSERT_EQ(instances.size(), 1);
    EXPECT_NEAR(instances.first().transform.location().z, 7.0f, 0.0001f);

    system.kill_all_jobs(nullptr);
    system.clear_scene_data(scene);
  }
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_live_update_rapid_changes_coalesce_to_single_rebuild)

static void test_usd_live_update_missing_then_parse_error_recovers()
{
  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  system.set_live_refresh_debounce_seconds(0.5);

  const std::string stage_path = usd_direct_temp_stage_path("live_recover.usda");
  ASSERT_FALSE(
      write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 3.0), pxr::GfVec3f(0.5f)).empty());
  ASSERT_TRUE(stamp_mtime(stage_path, 1000));

  {
    LiveSourceFixture fixture(stage_path, USD_DIRECT_DRAW_SOLID);
    Scene *scene = fixture.scene;
    const USDSourceKey source = fixture.source;
    bke::CollectionImportRuntime *status = fixture.importer->runtime;

    /* Prime the viewport: a valid load. */
    Span<DrawInstance> instances = provider->debug_reload_source(scene, source);
    ASSERT_EQ(instances.size(), 1);
    EXPECT_EQ(status->load_state, USD_DIRECT_LOAD_LOADED);

    system.register_live_watch(scene, source);
    ASSERT_TRUE(system.has_live_watch(scene, source));

    /* The file disappears. A sustained absence flips the source to a recoverable missing-file
     * state rather than leaving stale loaded reporting. */
    BLI_delete(stage_path.c_str(), false, false);
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/20.0), 0);
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/21.0), 0);
    EXPECT_EQ(status->load_state, USD_DIRECT_LOAD_IDLE);
    EXPECT_EQ(status->error_state, USD_DIRECT_ERROR_FILE_NOT_FOUND);

    /* The file reappears but with invalid (unparseable) content. The poll promotes the change,
     * but the rebuild reports a recoverable parse error, not a crash or stale loaded state. */
    FILE *broken = BLI_fopen(stage_path.c_str(), "w");
    ASSERT_NE(broken, nullptr);
    fputs("this is not a valid usda layer\n", broken);
    fclose(broken);
    ASSERT_TRUE(stamp_mtime(stage_path, 5000));
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/22.0), 0);
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/22.6), 1);
    ASSERT_TRUE(system.has_pending_dirty_scene(scene, source));

    instances = settle_live_update(system, provider, scene, source);
    EXPECT_TRUE(instances.is_empty());
    EXPECT_NE(status->error_state, USD_DIRECT_ERROR_NONE);
    EXPECT_NE(status->load_state, USD_DIRECT_LOAD_LOADED);

    /* The source becomes valid again: live update recovers and the geometry is back in the
     * viewport without the user re-setting the filepath. */
    ASSERT_FALSE(write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 8.0), pxr::GfVec3f(0.5f))
                     .empty());
    ASSERT_TRUE(stamp_mtime(stage_path, 9000));
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/23.0), 0);
    EXPECT_EQ(system.poll_live_watches(/*now_seconds=*/23.6), 1);
    ASSERT_TRUE(system.has_pending_dirty_scene(scene, source));

    instances = settle_live_update(system, provider, scene, source);
    ASSERT_EQ(instances.size(), 1);
    EXPECT_NEAR(instances.first().transform.location().z, 8.0f, 0.0001f);
    EXPECT_EQ(status->load_state, USD_DIRECT_LOAD_LOADED);
    EXPECT_EQ(status->error_state, USD_DIRECT_ERROR_NONE);

    system.kill_all_jobs(nullptr);
    system.clear_scene_data(scene);
  }
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_live_update_missing_then_parse_error_recovers)

static void test_usd_live_update_disabled_is_manual_refresh_only()
{
  ASSERT_FALSE(USDDirectSystem::is_initialized());
  USDDirectSystem::initialize();
  USDDirectSystem &system = USDDirectSystem::get_instance();
  system.set_live_refresh_debounce_seconds(0.0);
  USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  const std::string stage_path = usd_direct_temp_stage_path("live_disabled.usda");
  ASSERT_FALSE(
      write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 2.0), pxr::GfVec3f(0.5f)).empty());
  ASSERT_TRUE(stamp_mtime(stage_path, 1000));

  {
    /* Auto-update OFF. */
    LiveSourceFixture fixture(stage_path, USD_DIRECT_DRAW_SOLID);
    fixture.importer->flag &= ~IO_HANDLER_USD_AUTO_UPDATE;
    Scene *scene = fixture.scene;
    const USDSourceKey source = fixture.source;

    Span<DrawInstance> instances = provider->debug_reload_source(scene, source);
    ASSERT_EQ(instances.size(), 1);
    EXPECT_NEAR(instances.first().transform.location().z, 2.0f, 0.0001f);

    /* Disabled auto-update must not subscribe to live changes. */
    system.register_live_watch(scene, source);
    EXPECT_FALSE(system.has_live_watch(scene, source));

    /* Even if the file changes on disk, with no watch the poll never flags the source dirty and
     * no auto-refresh job is requested. */
    ASSERT_FALSE(write_live_mesh_stage(stage_path, pxr::GfVec3d(0.0, 0.0, 9.0), pxr::GfVec3f(0.5f))
                     .empty());
    ASSERT_TRUE(stamp_mtime(stage_path, 2000));
    EXPECT_EQ(system.poll_live_watches(), 0);
    EXPECT_FALSE(system.has_pending_dirty_scene(scene, source));

    /* An auto-refresh request is gated off, so disabled mode cannot restart a job. */
    system.request_job_for_scene(
        scene, source, false, "test_auto", USDJobRequestSource::AutoRefresh);
    EXPECT_FALSE(system.has_pending_job_request(scene, source));

    /* A manual refresh is still honored: it re-loads and the new transform reaches the viewport.
     */
    system.request_job_for_scene(scene, source, false, "test_manual", USDJobRequestSource::Manual);
    EXPECT_TRUE(system.has_pending_job_request(scene, source));

    provider->clear_scene(scene);
    instances = provider->debug_reload_source(scene, source);
    ASSERT_EQ(instances.size(), 1);
    EXPECT_NEAR(instances.first().transform.location().z, 9.0f, 0.0001f);

    system.kill_all_jobs(nullptr);
    system.clear_scene_data(scene);
  }
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  BLI_delete(stage_path.c_str(), false, false);
  USDDirectSystem::shutdown();
}
DRAW_TEST(usd_live_update_disabled_is_manual_refresh_only)

#endif /* WITH_USD_DIRECT_VIEWPORT && WITH_USD && !WIN32 */

#if defined(WITH_USD)

/** Initializes the ID types needed to allocate standalone meshes. */
class usd_mesh_motion_data : public BlendfileLoadingBaseTest {};

/** Initializes the ID types needed to allocate standalone meshes. */
class usd_transform_motion_data : public BlendfileLoadingBaseTest {};

TEST_F(usd_mesh_motion_data, extracts_authored_velocities_and_accelerations)
{
  UsdStageCacheGuard stage_cache_guard;
  const std::string stage_path = create_authored_velocity_stage();
  ASSERT_FALSE(stage_path.empty());

  MotionTimeNeighborhood neighborhood;
  neighborhood.previous = pxr::UsdTimeCode(1.0);
  neighborhood.current = pxr::UsdTimeCode(2.0);
  neighborhood.next = pxr::UsdTimeCode(3.0);
  neighborhood.count = 3;

  USDStageReader reader;
  const Vector<double> authored_samples = reader.gather_authored_time_samples(stage_path);
  ASSERT_EQ(authored_samples.size(), 1);
  EXPECT_EQ(authored_samples[0], 2.0);

  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood));
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/Mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_EQ(mesh->motion_source, GeometryMotionSource::AuthoredVelocity);
  EXPECT_EQ(mesh->motion_diagnostic, GeometryMotionDiagnostic::None);
  ASSERT_EQ(mesh->velocities.size(), 3);
  EXPECT_FLOAT_EQ(mesh->velocities[0].x, 1.0f);
  EXPECT_FLOAT_EQ(mesh->velocities[1].y, 2.0f);
  EXPECT_FLOAT_EQ(mesh->velocities[2].z, 3.0f);
  ASSERT_EQ(mesh->accelerations.size(), 3);
  EXPECT_FLOAT_EQ(mesh->accelerations[0].x, 0.1f);
  EXPECT_FLOAT_EQ(mesh->accelerations[1].y, 0.2f);
  EXPECT_FLOAT_EQ(mesh->accelerations[2].z, 0.3f);

  BLI_delete(stage_path.c_str(), false, false);
}

TEST_F(usd_mesh_motion_data, derives_velocity_from_matching_position_samples)
{
  UsdStageCacheGuard stage_cache_guard;
  const std::string stage_path = create_derived_motion_stage(false);
  ASSERT_FALSE(stage_path.empty());

  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood neighborhood = io::usd::resolve_time_neighborhood(
      samples.as_span(), pxr::UsdTimeCode(2.0), MotionShutter{-1.0, 1.0});

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood));
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/Mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_EQ(mesh->motion_source, GeometryMotionSource::DerivedVelocity);
  EXPECT_EQ(mesh->motion_diagnostic, GeometryMotionDiagnostic::AuthoredVelocityMissing);
  ASSERT_EQ(mesh->velocities.size(), 3);
  for (const float3 &velocity : mesh->velocities) {
    EXPECT_FLOAT_EQ(velocity.x, 1.0f);
    EXPECT_FLOAT_EQ(velocity.y, 0.0f);
    EXPECT_FLOAT_EQ(velocity.z, 0.0f);
  }
  EXPECT_TRUE(mesh->accelerations.is_empty());

  BLI_delete(stage_path.c_str(), false, false);
}

TEST_F(usd_mesh_motion_data, drops_derived_velocity_when_topology_changes)
{
  UsdStageCacheGuard stage_cache_guard;
  const std::string stage_path = create_derived_motion_stage(true);
  ASSERT_FALSE(stage_path.empty());

  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood neighborhood = io::usd::resolve_time_neighborhood(
      samples.as_span(), pxr::UsdTimeCode(2.0), MotionShutter{-1.0, 1.0});

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood));
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/Mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_EQ(mesh->motion_source, GeometryMotionSource::None);
  EXPECT_EQ(mesh->motion_diagnostic, GeometryMotionDiagnostic::TopologyMismatch);
  EXPECT_TRUE(mesh->velocities.is_empty());
  EXPECT_TRUE(mesh->accelerations.is_empty());

  BLI_delete(stage_path.c_str(), false, false);
}

TEST_F(usd_transform_motion_data, samples_animated_object_transform)
{
  UsdStageCacheGuard stage_cache_guard;
  const std::string stage_path = create_transform_motion_stage("transform_motion.usda", true);
  ASSERT_FALSE(stage_path.empty());

  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood neighborhood = io::usd::resolve_time_neighborhood(
      samples.as_span(), pxr::UsdTimeCode(2.0), MotionShutter{-1.0, 1.0});

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood));
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/Mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_TRUE(mesh->has_transform_motion);
  EXPECT_TRUE(mesh->previous_instance_transforms.is_empty());
  EXPECT_TRUE(mesh->next_instance_transforms.is_empty());

  pxr::GfMatrix4d previous(1.0);
  previous.SetTranslate(pxr::GfVec3d(1.0, 0.0, 0.0));
  pxr::GfMatrix4d current(1.0);
  current.SetTranslate(pxr::GfVec3d(2.0, 0.0, 0.0));
  pxr::GfMatrix4d next(1.0);
  next.SetTranslate(pxr::GfVec3d(3.0, 0.0, 0.0));
  expect_matrix_near(mesh->previous_transform, previous);
  expect_matrix_near(mesh->transform, current);
  expect_matrix_near(mesh->next_transform, next);

  usd_stage_static_cache_clear();
  BLI_delete(stage_path.c_str(), false, false);
}

TEST_F(usd_transform_motion_data, skips_static_object_transform)
{
  UsdStageCacheGuard stage_cache_guard;
  const std::string stage_path = create_transform_motion_stage("static_transform_motion.usda",
                                                               false);
  ASSERT_FALSE(stage_path.empty());

  const MotionTimeNeighborhood neighborhood = io::usd::resolve_time_neighborhood(
      Span<double>(), pxr::UsdTimeCode(2.0), MotionShutter{-1.0, 1.0});

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood));
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/Mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_FALSE(mesh->has_transform_motion);
  EXPECT_TRUE(mesh->previous_instance_transforms.is_empty());
  EXPECT_TRUE(mesh->next_instance_transforms.is_empty());

  usd_stage_static_cache_clear();
  BLI_delete(stage_path.c_str(), false, false);
}

TEST_F(usd_transform_motion_data, samples_point_instancer_transforms_per_instance)
{
  UsdStageCacheGuard stage_cache_guard;
  const std::string stage_path = create_point_instancer_transform_motion_stage();
  ASSERT_FALSE(stage_path.empty());

  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood neighborhood = io::usd::resolve_time_neighborhood(
      samples.as_span(), pxr::UsdTimeCode(2.0), MotionShutter{-1.0, 1.0});

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood));
  const MeshData *mesh = reader_find_mesh_path(reader, "/World/Instancer/Prototypes/Triangle");
  ASSERT_NE(mesh, nullptr);
  EXPECT_TRUE(mesh->has_transform_motion);
  ASSERT_EQ(mesh->instance_transforms.size(), 2);
  ASSERT_EQ(mesh->previous_instance_transforms.size(), 2);
  ASSERT_EQ(mesh->next_instance_transforms.size(), 2);

  pxr::GfMatrix4d previous_0(1.0);
  previous_0.SetTranslate(pxr::GfVec3d(1.0, 0.0, 0.0));
  pxr::GfMatrix4d current_1(1.0);
  current_1.SetTranslate(pxr::GfVec3d(12.0, 0.0, 0.0));
  pxr::GfMatrix4d next_1(1.0);
  next_1.SetTranslate(pxr::GfVec3d(13.0, 0.0, 0.0));

  expect_matrix_near(mesh->previous_instance_transforms[0], previous_0);
  expect_matrix_near(mesh->instance_transforms[1], current_1);
  expect_matrix_near(mesh->next_instance_transforms[1], next_1);

  usd_stage_static_cache_clear();
  BLI_delete(stage_path.c_str(), false, false);
}

/* an animated mesh split into per-material chunks must still receive transform motion
 * on every chunk. The transform-only sampler emits one entry per source prim (un-chunked), so the
 * consumer keys motion samples by the base prim path; both `#material` chunks resolve to it. */
TEST_F(usd_transform_motion_data, multi_material_chunks_receive_transform_motion)
{
  UsdStageCacheGuard stage_cache_guard;
  const std::string stage_path = create_multi_material_transform_motion_stage(
      "multi_material_transform_motion.usda");
  ASSERT_FALSE(stage_path.empty());

  const Vector<double> samples = {1.0, 2.0, 3.0};
  const MotionTimeNeighborhood neighborhood = io::usd::resolve_time_neighborhood(
      samples.as_span(), pxr::UsdTimeCode(2.0), MotionShutter{-1.0, 1.0});

  USDStageReader reader;
  ASSERT_TRUE(reader.load_stage(stage_path, "", pxr::UsdTimeCode(2.0), 1 << 0, neighborhood));

  pxr::GfMatrix4d previous(1.0);
  previous.SetTranslate(pxr::GfVec3d(1.0, 0.0, 0.0));
  pxr::GfMatrix4d next(1.0);
  next.SetTranslate(pxr::GfVec3d(3.0, 0.0, 0.0));

  /* The mesh splits into two per-material chunks; both must carry the motion sample. */
  int chunk_count = 0;
  for (const MeshData &mesh : reader.get_meshes()) {
    if (mesh.prim_path.rfind("/World/Mesh", 0) != 0) {
      continue;
    }
    chunk_count++;
    EXPECT_TRUE(mesh.has_transform_motion) << "chunk: " << mesh.prim_path;
    expect_matrix_near(mesh.previous_transform, previous);
    expect_matrix_near(mesh.next_transform, next);
  }
  EXPECT_EQ(chunk_count, 2);

  usd_stage_static_cache_clear();
  BLI_delete(stage_path.c_str(), false, false);
}

TEST(usd_eevee_motion_submission, scene_shutter_respects_motion_blur_settings)
{
  Scene *scene = MEM_new<Scene>(__func__);

  scene->r.mode = 0;
  scene->r.motion_blur_shutter = 0.5f;
  MotionShutter shutter = USDDirectDraw::debug_motion_shutter_for_scene(scene);
  EXPECT_TRUE(shutter.is_still());

  scene->r.mode |= R_MBLUR;
  scene->r.motion_blur_position = SCE_MB_CENTER;
  shutter = USDDirectDraw::debug_motion_shutter_for_scene(scene);
  EXPECT_DOUBLE_EQ(shutter.open, -0.25);
  EXPECT_DOUBLE_EQ(shutter.close, 0.25);

  scene->r.motion_blur_position = SCE_MB_START;
  shutter = USDDirectDraw::debug_motion_shutter_for_scene(scene);
  EXPECT_DOUBLE_EQ(shutter.open, 0.0);
  EXPECT_DOUBLE_EQ(shutter.close, 0.5);

  scene->r.motion_blur_position = SCE_MB_END;
  shutter = USDDirectDraw::debug_motion_shutter_for_scene(scene);
  EXPECT_DOUBLE_EQ(shutter.open, -0.5);
  EXPECT_DOUBLE_EQ(shutter.close, 0.0);

  MEM_delete(scene);
}

#endif /* WITH_USD */

#if defined(WITH_USD_DIRECT_VIEWPORT) && defined(WITH_USD) && !defined(WIN32)

#endif /* WITH_USD_DIRECT_VIEWPORT && WITH_USD && !WIN32 */

}  // namespace blender::draw::usd_direct
