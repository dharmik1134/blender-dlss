/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_eval.hh"

#include "BLI_math_base.hh"
#include "BLI_math_matrix.hh"
#include "BLI_math_rotation_types.hh"

#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdGeom/metrics.h>

namespace blender::io::usd {

RootPrimResult find_root_prim(const pxr::UsdStageRefPtr &stage, const StringRef prim_path)
{
  RootPrimResult result;
  if (!stage) {
    return result;
  }

  if (!prim_path.is_empty()) {
    const pxr::SdfPath sdf_path(std::string(prim_path.data(), prim_path.size()));
    if (!sdf_path.IsEmpty()) {
      result.prim = stage->GetPrimAtPath(sdf_path);
      if (result.prim) {
        result.source = RootPrimSource::Explicit;
        return result;
      }
    }
  }

  result.prim = stage->GetDefaultPrim();
  if (result.prim) {
    result.source = RootPrimSource::Default;
    return result;
  }

  result.prim = stage->GetPseudoRoot();
  result.source = RootPrimSource::PseudoRoot;
  return result;
}

StageMetadata read_stage_metadata(const pxr::UsdStageRefPtr &stage)
{
  StageMetadata metadata;
  if (!stage) {
    return metadata;
  }

  metadata.up_axis = pxr::UsdGeomGetStageUpAxis(stage) == pxr::UsdGeomTokens->z ? StageUpAxis::Z :
                                                                                  StageUpAxis::Y;
  metadata.meters_per_unit = pxr::UsdGeomGetStageMetersPerUnit(stage);
  metadata.time_codes_per_second = stage->GetTimeCodesPerSecond();
  metadata.start_time_code = stage->GetStartTimeCode();
  metadata.end_time_code = stage->GetEndTimeCode();
  metadata.has_authored_time_range = stage->HasAuthoredMetadata(
                                         pxr::SdfFieldKeys->StartTimeCode) &&
                                     stage->HasAuthoredMetadata(pxr::SdfFieldKeys->EndTimeCode);
  return metadata;
}

float4x4 stage_to_blender_matrix(const pxr::UsdStageRefPtr &stage, const bool apply_unit_scale)
{
  const StageMetadata metadata = read_stage_metadata(stage);

  float4x4 mat = float4x4::identity();
  if (metadata.up_axis != StageUpAxis::Z) {
    /* Rotate 90 degrees about the X-axis. */
    mat = math::from_rotation<float4x4>(math::EulerXYZ(M_PI_2, 0.0f, 0.0f));
  }
  if (apply_unit_scale) {
    mat = mat * math::from_scale<float4x4>(float3(float(metadata.meters_per_unit)));
  }
  return mat;
}

static void gather_prim_paths_recursive(const pxr::UsdPrim &prim, Vector<std::string> &r_paths)
{
  r_paths.append(prim.GetPrimPath().GetString());
  for (const pxr::UsdPrim &child : prim.GetChildren()) {
    gather_prim_paths_recursive(child, r_paths);
  }
}

PrimIndex gather_prim_index(const pxr::UsdStageRefPtr &stage)
{
  PrimIndex index;
  if (!stage) {
    return index;
  }

  const pxr::UsdPrim default_prim = stage->GetDefaultPrim();
  if (default_prim) {
    index.default_prim_path = default_prim.GetPath().GetString();
  }
  for (const pxr::UsdPrim &prim : stage->GetPseudoRoot().GetChildren()) {
    gather_prim_paths_recursive(prim, index.prim_paths);
  }
  return index;
}

}  // namespace blender::io::usd
