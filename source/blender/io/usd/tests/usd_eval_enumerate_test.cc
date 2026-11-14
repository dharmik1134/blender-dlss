/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd_stage_eval.hh"

#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>

namespace blender::io::usd {

static pxr::UsdPrim define_mesh(const pxr::UsdStageRefPtr &stage, const char *path)
{
  return pxr::UsdGeomMesh::Define(stage, pxr::SdfPath(path)).GetPrim();
}

static void set_purpose(const pxr::UsdPrim &prim, const pxr::TfToken &purpose)
{
  pxr::UsdGeomImageable(prim).GetPurposeAttr().Set(purpose);
}

static Vector<std::string> enumerate(const pxr::UsdStageRefPtr &stage,
                                     const uint8_t purposes,
                                     const bool visible_only,
                                     const double time = 0.0)
{
  return enumerate_mesh_prims(
      stage->GetPseudoRoot(), pxr::UsdTimeCode(time), purposes, visible_only);
}

TEST(usd_eval_enumerate, filters_by_purpose_bitmask)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  define_mesh(stage, "/Default");
  set_purpose(define_mesh(stage, "/Render"), pxr::UsdGeomTokens->render);
  set_purpose(define_mesh(stage, "/Proxy"), pxr::UsdGeomTokens->proxy);
  set_purpose(define_mesh(stage, "/Guide"), pxr::UsdGeomTokens->guide);

  Vector<std::string> paths = enumerate(stage, PURPOSE_ALL, false);
  ASSERT_EQ(paths.size(), 4);
  EXPECT_EQ(paths[0], "/Default");
  EXPECT_EQ(paths[1], "/Render");
  EXPECT_EQ(paths[2], "/Proxy");
  EXPECT_EQ(paths[3], "/Guide");

  /* The default purpose always passes, even with an empty mask. */
  paths = enumerate(stage, 0, false);
  ASSERT_EQ(paths.size(), 1);
  EXPECT_EQ(paths[0], "/Default");

  paths = enumerate(stage, PURPOSE_RENDER, false);
  ASSERT_EQ(paths.size(), 2);
  EXPECT_EQ(paths[1], "/Render");

  paths = enumerate(stage, PURPOSE_PROXY | PURPOSE_GUIDE, false);
  ASSERT_EQ(paths.size(), 3);
  EXPECT_EQ(paths[1], "/Proxy");
  EXPECT_EQ(paths[2], "/Guide");
}

TEST(usd_eval_enumerate, skips_invisible_prims_when_visible_only)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  define_mesh(stage, "/Shown");
  pxr::UsdGeomImageable(define_mesh(stage, "/Hidden"))
      .GetVisibilityAttr()
      .Set(pxr::UsdGeomTokens->invisible);
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/HiddenGroup"));
  pxr::UsdGeomImageable(stage->GetPrimAtPath(pxr::SdfPath("/HiddenGroup")))
      .GetVisibilityAttr()
      .Set(pxr::UsdGeomTokens->invisible);
  define_mesh(stage, "/HiddenGroup/Child");

  EXPECT_EQ(enumerate(stage, PURPOSE_ALL, false).size(), 3);

  Vector<std::string> paths = enumerate(stage, PURPOSE_ALL, true);
  ASSERT_EQ(paths.size(), 1);
  EXPECT_EQ(paths[0], "/Shown");
}

TEST(usd_eval_enumerate, animated_visibility_follows_time_code)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomImageable mesh(define_mesh(stage, "/Blink"));
  mesh.GetVisibilityAttr().Set(pxr::UsdGeomTokens->inherited, pxr::UsdTimeCode(1.0));
  mesh.GetVisibilityAttr().Set(pxr::UsdGeomTokens->invisible, pxr::UsdTimeCode(10.0));

  EXPECT_EQ(enumerate(stage, PURPOSE_ALL, true, 1.0).size(), 1);
  EXPECT_EQ(enumerate(stage, PURPOSE_ALL, true, 10.0).size(), 0);
  EXPECT_EQ(enumerate(stage, PURPOSE_ALL, true, 5.0).size(), 1);
  EXPECT_EQ(enumerate(stage, PURPOSE_ALL, false, 10.0).size(), 1);
}

TEST(usd_eval_enumerate, skips_inactive_and_prototype_prims)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  define_mesh(stage, "/Kept");
  define_mesh(stage, "/Inactive").SetActive(false);
  stage->OverridePrim(pxr::SdfPath("/Over"));
  stage->DefinePrim(pxr::SdfPath("/Class"), pxr::TfToken("Mesh"));
  stage->GetPrimAtPath(pxr::SdfPath("/Class")).SetSpecifier(pxr::SdfSpecifierClass);

  pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer::Define(
      stage, pxr::SdfPath("/Instancer"));
  define_mesh(stage, "/Instancer/Protos/Proto");
  instancer.GetPrototypesRel().AddTarget(pxr::SdfPath("/Instancer/Protos/Proto"));

  /* An instanceable prim's contents are instance proxies. */
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Source"));
  define_mesh(stage, "/Source/Mesh");
  pxr::UsdPrim instance = pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/Instance")).GetPrim();
  instance.GetReferences().AddInternalReference(pxr::SdfPath("/Source"));
  instance.SetInstanceable(true);

  Vector<std::string> paths = enumerate(stage, PURPOSE_ALL, false);
  /* "/Source/Mesh" is a regular mesh; "/Instance" contributes no proxy meshes. */
  ASSERT_EQ(paths.size(), 2);
  EXPECT_EQ(paths[0], "/Kept");
  EXPECT_EQ(paths[1], "/Source/Mesh");
}

}  // namespace blender::io::usd
