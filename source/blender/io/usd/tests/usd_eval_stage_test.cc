/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd_stage_eval.hh"

#include "BLI_math_matrix.hh"

#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/xform.h>

namespace blender::io::usd {

static pxr::UsdStageRefPtr make_stage()
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/A"));
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/A/B"));
  pxr::UsdGeomXform::Define(stage, pxr::SdfPath("/C"));
  return stage;
}

TEST(usd_eval_stage, root_prim_prefers_explicit_then_default_then_pseudo_root)
{
  pxr::UsdStageRefPtr stage = make_stage();

  RootPrimResult result = find_root_prim(stage, "");
  EXPECT_EQ(result.source, RootPrimSource::PseudoRoot);
  EXPECT_EQ(result.prim.GetPath(), pxr::SdfPath::AbsoluteRootPath());

  stage->SetDefaultPrim(stage->GetPrimAtPath(pxr::SdfPath("/C")));
  result = find_root_prim(stage, "");
  EXPECT_EQ(result.source, RootPrimSource::Default);
  EXPECT_EQ(result.prim.GetPath().GetString(), "/C");

  result = find_root_prim(stage, "/A/B");
  EXPECT_EQ(result.source, RootPrimSource::Explicit);
  EXPECT_EQ(result.prim.GetPath().GetString(), "/A/B");

  /* An explicit path that names no prim falls back to the default prim. */
  result = find_root_prim(stage, "/Missing");
  EXPECT_EQ(result.source, RootPrimSource::Default);

  EXPECT_EQ(find_root_prim(pxr::UsdStageRefPtr(), "/A").source, RootPrimSource::None);
}

TEST(usd_eval_stage, metadata_reads_units_up_axis_and_time_range)
{
  pxr::UsdStageRefPtr stage = make_stage();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
  pxr::UsdGeomSetStageMetersPerUnit(stage, 0.01);
  stage->SetTimeCodesPerSecond(30.0);
  stage->SetStartTimeCode(5.0);
  stage->SetEndTimeCode(42.0);

  const StageMetadata metadata = read_stage_metadata(stage);
  EXPECT_EQ(metadata.up_axis, StageUpAxis::Z);
  EXPECT_DOUBLE_EQ(metadata.meters_per_unit, 0.01);
  EXPECT_DOUBLE_EQ(metadata.time_codes_per_second, 30.0);
  EXPECT_DOUBLE_EQ(metadata.start_time_code, 5.0);
  EXPECT_DOUBLE_EQ(metadata.end_time_code, 42.0);
  EXPECT_TRUE(metadata.has_authored_time_range);
}

TEST(usd_eval_stage, metadata_without_authored_range_reports_no_range)
{
  pxr::UsdStageRefPtr stage = make_stage();
  /* Only one end of the range is authored. */
  stage->SetStartTimeCode(3.0);

  const StageMetadata metadata = read_stage_metadata(stage);
  EXPECT_FALSE(metadata.has_authored_time_range);

  EXPECT_FALSE(read_stage_metadata(make_stage()).has_authored_time_range);
}

TEST(usd_eval_stage, conversion_matrix_rotates_y_up_and_scales_units)
{
  pxr::UsdStageRefPtr stage = make_stage();
  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->y);
  pxr::UsdGeomSetStageMetersPerUnit(stage, 0.5);

  /* Y-up maps stage +Y to Blender +Z. */
  float3 up = math::transform_point(stage_to_blender_matrix(stage, false), float3(0, 1, 0));
  EXPECT_NEAR(up.x, 0.0f, 1e-6f);
  EXPECT_NEAR(up.y, 0.0f, 1e-6f);
  EXPECT_NEAR(up.z, 1.0f, 1e-6f);

  up = math::transform_point(stage_to_blender_matrix(stage, true), float3(0, 1, 0));
  EXPECT_NEAR(up.z, 0.5f, 1e-6f);

  pxr::UsdGeomSetStageUpAxis(stage, pxr::UsdGeomTokens->z);
  EXPECT_EQ(stage_to_blender_matrix(stage, false), float4x4::identity());
}

TEST(usd_eval_stage, prim_index_lists_paths_and_default_prim)
{
  pxr::UsdStageRefPtr stage = make_stage();
  PrimIndex index = gather_prim_index(stage);
  ASSERT_EQ(index.prim_paths.size(), 3);
  EXPECT_EQ(index.prim_paths[0], "/A");
  EXPECT_EQ(index.prim_paths[1], "/A/B");
  EXPECT_EQ(index.prim_paths[2], "/C");
  EXPECT_TRUE(index.default_prim_path.empty());

  stage->SetDefaultPrim(stage->GetPrimAtPath(pxr::SdfPath("/A")));
  index = gather_prim_index(stage);
  EXPECT_EQ(index.default_prim_path, "/A");
}

}  // namespace blender::io::usd
