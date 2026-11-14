/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_eval.hh"

#include "usd_api_modifier.hh"
#include "usd_reader_geom.hh"
#include "usd_reader_stage.hh"

#include "BKE_geometry_set.hh"

#include "DNA_modifier_types.h"

#include "BLI_math_base.hh"
#include "BLI_math_matrix.hh"
#include "BLI_math_rotation_types.hh"
#include "BLI_set.hh"

#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdSkel/skeleton.h>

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

bool include_by_purpose(const pxr::UsdGeomImageable &imageable,
                        const uint8_t purposes,
                        const bool always_include_skeletons)
{
  if (always_include_skeletons && imageable.GetPrim().IsA<pxr::UsdSkelSkeleton>()) {
    return true;
  }

  if ((purposes & PURPOSE_ALL) == PURPOSE_ALL) {
    /* The options allow any purpose, so we trivially include the prim. */
    return true;
  }

  pxr::UsdAttribute purpose_attr = imageable.GetPurposeAttr();
  if (!purpose_attr) {
    return true;
  }

  pxr::TfToken purpose;
  purpose_attr.Get(&purpose);

  if (purpose == pxr::UsdGeomTokens->guide) {
    return purposes & PURPOSE_GUIDE;
  }
  if (purpose == pxr::UsdGeomTokens->proxy) {
    return purposes & PURPOSE_PROXY;
  }
  if (purpose == pxr::UsdGeomTokens->render) {
    return purposes & PURPOSE_RENDER;
  }

  return true;
}

bool include_by_visibility(const pxr::UsdGeomImageable &imageable,
                           const bool visible_only,
                           const bool include_animated,
                           const pxr::UsdTimeCode time)
{
  if (!visible_only) {
    return true;
  }

  pxr::UsdAttribute visibility_attr = imageable.GetVisibilityAttr();
  if (!visibility_attr) {
    return true;
  }

  if (include_animated && visibility_attr.ValueMightBeTimeVarying()) {
    return true;
  }

  pxr::TfToken visibility;
  visibility_attr.Get(&visibility, time);
  return visibility != pxr::UsdGeomTokens->invisible;
}

static void collect_instancer_prototypes(const pxr::UsdPrim &prim,
                                         Set<pxr::SdfPath> &r_prototype_paths)
{
  if (pxr::UsdGeomPointInstancer instancer = pxr::UsdGeomPointInstancer(prim)) {
    pxr::SdfPathVector targets;
    instancer.GetPrototypesRel().GetTargets(&targets);
    for (const pxr::SdfPath &target : targets) {
      r_prototype_paths.add(target);
    }
  }
  for (const pxr::UsdPrim &child : prim.GetChildren()) {
    collect_instancer_prototypes(child, r_prototype_paths);
  }
}

static void enumerate_mesh_prims_recursive(const pxr::UsdPrim &prim,
                                           const pxr::UsdTimeCode time,
                                           const uint8_t purposes,
                                           const bool visible_only,
                                           const Set<pxr::SdfPath> &prototype_paths,
                                           Vector<std::string> &r_paths)
{
  if (prototype_paths.contains(prim.GetPath())) {
    return;
  }

  if (prim.IsA<pxr::UsdGeomImageable>()) {
    const pxr::UsdGeomImageable imageable(prim);
    if (!include_by_purpose(imageable, purposes, false) ||
        !include_by_visibility(imageable, visible_only, false, time))
    {
      return;
    }
  }

  if (prim.IsA<pxr::UsdGeomMesh>()) {
    r_paths.append(prim.GetPath().GetString());
  }

  /* The default predicate skips inactive, unloaded, undefined and abstract children, and does
   * not traverse into instances. */
  for (const pxr::UsdPrim &child : prim.GetChildren()) {
    enumerate_mesh_prims_recursive(child, time, purposes, visible_only, prototype_paths, r_paths);
  }
}

Vector<std::string> enumerate_mesh_prims(const pxr::UsdPrim &root,
                                         const pxr::UsdTimeCode time,
                                         const uint8_t purposes,
                                         const bool visible_only)
{
  Vector<std::string> paths;
  if (!root || root.IsInPrototype()) {
    return paths;
  }

  Set<pxr::SdfPath> prototype_paths;
  collect_instancer_prototypes(root, prototype_paths);
  enumerate_mesh_prims_recursive(root, time, purposes, visible_only, prototype_paths, paths);
  return paths;
}

Mesh *read_mesh_at_time(USDStageReader &reader, const StringRef prim_path, const double time)
{
  if (!reader.stage()) {
    return nullptr;
  }
  const pxr::UsdPrim prim = reader.stage()->GetPrimAtPath(
      pxr::SdfPath(std::string(prim_path.data(), prim_path.size())));
  if (!prim || !prim.IsA<pxr::UsdGeomMesh>()) {
    return nullptr;
  }

  USDPrimReader *prim_reader = reader.create_reader_for_cache(prim);
  USDGeomReader *geom_reader = dynamic_cast<USDGeomReader *>(prim_reader);
  Mesh *mesh = nullptr;
  if (geom_reader && geom_reader->valid()) {
    bke::GeometrySet geometry_set;
    const char *error = nullptr;
    geom_reader->read_geometry(
        geometry_set, create_mesh_read_params(time, MOD_MESHSEQ_READ_ALL), &error);
    if (geometry_set.has_mesh()) {
      mesh = geometry_set.get_component_for_write<bke::MeshComponent>().release();
    }
  }
  delete prim_reader;
  return mesh;
}

}  // namespace blender::io::usd
