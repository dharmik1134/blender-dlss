/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_eval.hh"

#include "usd_api_modifier.hh"
#include "usd_reader_geom.hh"
#include "usd_reader_stage.hh"

#include "BKE_geometry_set.hh"

#include "CLG_log.h"

#include "DNA_modifier_types.h"

#include "BLI_map.hh"
#include "BLI_math_base.hh"
#include "BLI_math_matrix.hh"
#include "BLI_math_rotation_types.hh"
#include "BLI_set.hh"

#include <algorithm>

#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdSkel/skeleton.h>

namespace blender::io::usd {

static CLG_LogRef LOG = {"io.usd"};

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

namespace blender::io::usd {

static pxr::SdfPath compute_bound_material_path(const pxr::UsdPrim &prim, const MtlPurpose purpose)
{
  const pxr::UsdShadeMaterialBindingAPI api = pxr::UsdShadeMaterialBindingAPI(prim);

  /* See the following documentation for material resolution behavior:
   * https://openusd.org/release/api/class_usd_shade_material_binding_a_p_i.html#UsdShadeMaterialBindingAPI_MaterialResolution
   */
  pxr::UsdShadeMaterial mtl;
  switch (purpose) {
    case MtlPurpose::Full:
      mtl = api.ComputeBoundMaterial(pxr::UsdShadeTokens->full);
      if (!mtl) {
        /* Add an additional Blender-specific fallback to help with oddly authored USD files. */
        mtl = api.ComputeBoundMaterial(pxr::UsdShadeTokens->preview);
      }
      break;
    case MtlPurpose::Preview:
      mtl = api.ComputeBoundMaterial(pxr::UsdShadeTokens->preview);
      break;
    case MtlPurpose::All:
      mtl = api.ComputeBoundMaterial(pxr::UsdShadeTokens->allPurpose);
      break;
  }
  return mtl ? mtl.GetPath() : pxr::SdfPath();
}

FaceMaterialBindings read_face_material_bindings(const pxr::UsdPrim &mesh_prim,
                                                 const int faces_num,
                                                 const MtlPurpose purpose,
                                                 const pxr::UsdTimeCode time)
{
  FaceMaterialBindings result;
  result.face_indices.resize(faces_num, -1);
  result.face_in_subset.resize(faces_num, false);

  auto material_index = [&](const pxr::SdfPath &path) {
    const std::string path_str = path.GetAsString();
    for (const int64_t i : result.material_paths.index_range()) {
      if (result.material_paths[i] == path_str) {
        return int(i);
      }
    }
    result.material_paths.append(path_str);
    return int(result.material_paths.size() - 1);
  };

  /* Subsets are not limited to the 'materialBind' family (as
   * #pxr::UsdShadeMaterialBindingAPI::GetMaterialBindSubsets() would be) because applications
   * like Houdini export bound subsets in other families. */
  for (const pxr::UsdGeomSubset &subset :
       pxr::UsdGeomSubset::GetAllGeomSubsets(pxr::UsdGeomImageable(mesh_prim)))
  {
    const pxr::UsdPrim subset_prim = subset.GetPrim();
    const pxr::SdfPath subset_mtl_path = compute_bound_material_path(subset_prim, purpose);
    if (subset_mtl_path.IsEmpty()) {
      continue;
    }

    pxr::TfToken element_type;
    subset.GetElementTypeAttr().Get(&element_type, time);
    if (element_type != pxr::UsdGeomTokens->face) {
      CLOG_WARN(&LOG,
                "UsdGeomSubset '%s' uses unsupported elementType: %s",
                subset_prim.GetName().GetText(),
                element_type.GetText());
      continue;
    }

    const int mat_idx = material_index(subset_mtl_path);
    result.subset_material_indices.append(mat_idx);
    const int max_element_idx = std::max(0, faces_num - 1);

    pxr::VtIntArray indices;
    subset.GetIndicesAttr().Get(&indices, time);

    int bad_element_count = 0;
    for (const int element_idx : indices.AsConst()) {
      const int safe_element_idx = std::clamp(element_idx, 0, max_element_idx);
      bad_element_count += (safe_element_idx != element_idx) ? 1 : 0;
      if (faces_num > 0) {
        result.face_indices[safe_element_idx] = mat_idx;
        result.face_in_subset[safe_element_idx] = true;
      }
    }

    if (bad_element_count > 0) {
      CLOG_WARN(&LOG,
                "UsdGeomSubset '%s' contains invalid indices; material assignment may be "
                "incorrect (%d were out of range)",
                subset_prim.GetName().GetText(),
                bad_element_count);
    }
  }

  const pxr::SdfPath mesh_mtl_path = compute_bound_material_path(mesh_prim, purpose);
  if (!mesh_mtl_path.IsEmpty()) {
    result.mesh_level_index = material_index(mesh_mtl_path);
    for (int &face_index : result.face_indices) {
      if (face_index == -1) {
        face_index = result.mesh_level_index;
      }
    }
  }

  return result;
}

float4x4 to_float4x4(const pxr::GfMatrix4d &mat)
{
  float4x4 result;
  for (int i = 0; i < 4; i++) {
    for (int j = 0; j < 4; j++) {
      result[i][j] = float(mat[i][j]);
    }
  }
  return result;
}

float4x4 evaluate_world_matrix(const pxr::UsdPrim &prim,
                               const pxr::UsdTimeCode time,
                               const bool apply_unit_scale)
{
  pxr::UsdGeomXformCache cache(time);
  const float4x4 world = to_float4x4(cache.GetLocalToWorldTransform(prim));
  return stage_to_blender_matrix(prim.GetStage(), apply_unit_scale) * world;
}

uint8_t classify_mesh_animation(const pxr::UsdPrim &mesh_prim)
{
  uint8_t flags = PRIM_ANIMATION_STATIC;

  for (pxr::UsdPrim current = mesh_prim; current; current = current.GetParent()) {
    const pxr::UsdGeomXformable xformable(current);
    if (xformable && xformable.TransformMightBeTimeVarying()) {
      flags |= PRIM_ANIMATION_XFORM;
    }
    const pxr::UsdGeomImageable imageable(current);
    if (imageable && imageable.GetVisibilityAttr().ValueMightBeTimeVarying()) {
      flags |= PRIM_ANIMATION_VISIBILITY;
    }
  }

  const pxr::UsdGeomMesh mesh(mesh_prim);
  if (!mesh) {
    return flags;
  }

  const pxr::UsdAttribute points = mesh.GetPointsAttr();
  if (points.ValueMightBeTimeVarying()) {
    flags |= PRIM_ANIMATION_POINTS;
    std::vector<double> times;
    points.GetTimeSamples(&times);
    size_t first_size = 0;
    bool have_first = false;
    for (const double sample_time : times) {
      pxr::VtVec3fArray values;
      if (!points.Get(&values, sample_time)) {
        continue;
      }
      if (have_first && values.size() != first_size) {
        flags |= PRIM_ANIMATION_TOPOLOGY;
        break;
      }
      first_size = values.size();
      have_first = true;
    }
  }

  if (mesh.GetFaceVertexCountsAttr().ValueMightBeTimeVarying() ||
      mesh.GetFaceVertexIndicesAttr().ValueMightBeTimeVarying())
  {
    flags |= PRIM_ANIMATION_TOPOLOGY;
  }

  if (mesh.GetNormalsAttr().ValueMightBeTimeVarying()) {
    flags |= PRIM_ANIMATION_PRIMVARS;
  }
  for (const pxr::UsdGeomPrimvar &primvar :
       pxr::UsdGeomPrimvarsAPI(mesh_prim).GetPrimvarsWithAuthoredValues())
  {
    if (primvar.GetAttr().ValueMightBeTimeVarying() ||
        (primvar.IsIndexed() && primvar.GetIndicesAttr().ValueMightBeTimeVarying()))
    {
      flags |= PRIM_ANIMATION_PRIMVARS;
      break;
    }
  }

  return flags;
}

}  // namespace blender::io::usd

namespace blender::io::usd {

namespace {

struct InstanceFlattenContext {
  pxr::UsdTimeCode time;
  bool apply_unit_scale;
  pxr::UsdGeomXformCache xform_cache;
  Map<std::string, int64_t> index_by_mesh;
  Vector<SceneGraphInstancedMesh> result;
};

}  // namespace

static void flatten_instance(InstanceFlattenContext &ctx,
                             const pxr::UsdPrim &instance_prim,
                             const float4x4 &instance_matrix,
                             const pxr::SdfPath &proxy_path,
                             const int depth);

static void flatten_prototype_prim(InstanceFlattenContext &ctx,
                                   const pxr::UsdPrim &prim,
                                   const pxr::UsdPrim &prototype_root,
                                   const float4x4 &instance_matrix,
                                   const pxr::SdfPath &proxy_root,
                                   const int depth)
{
  const bool is_mesh = prim.IsA<pxr::UsdGeomMesh>();
  const bool is_nested_instance = prim != prototype_root && prim.IsInstance();
  if (!is_mesh && !is_nested_instance && prim.GetChildren().empty()) {
    return;
  }

  float4x4 matrix = instance_matrix;
  if (prim != prototype_root) {
    bool reset_xform_stack = false;
    matrix = instance_matrix * to_float4x4(ctx.xform_cache.ComputeRelativeTransform(
                                   prim, prototype_root, &reset_xform_stack));
  }
  const pxr::SdfPath proxy_path = prim.GetPath().ReplacePrefix(prototype_root.GetPath(),
                                                               proxy_root);

  if (is_nested_instance) {
    flatten_instance(ctx, prim, matrix, proxy_path, depth + 1);
    return;
  }

  if (is_mesh) {
    const std::string mesh_path = prim.GetPath().GetString();
    const int64_t index = ctx.index_by_mesh.lookup_or_add_cb(mesh_path, [&]() {
      ctx.result.append({mesh_path, proxy_path.GetString(), {}, {}});
      return ctx.result.size() - 1;
    });
    ctx.result[index].matrices.append(matrix);
    ctx.result[index].proxy_mesh_paths.append(proxy_path.GetString());
  }

  for (const pxr::UsdPrim &child : prim.GetChildren()) {
    flatten_prototype_prim(ctx, child, prototype_root, instance_matrix, proxy_root, depth);
  }
}

static void flatten_instance(InstanceFlattenContext &ctx,
                             const pxr::UsdPrim &instance_prim,
                             const float4x4 &instance_matrix,
                             const pxr::SdfPath &proxy_path,
                             const int depth)
{
  const pxr::UsdPrim prototype = instance_prim.GetPrototype();
  if (!prototype) {
    return;
  }
  if (depth >= MAX_SCENE_GRAPH_INSTANCE_NESTING_DEPTH) {
    CLOG_WARN(&LOG,
              "Instance '%s' nests deeper than %d levels, skipping",
              instance_prim.GetPath().GetText(),
              MAX_SCENE_GRAPH_INSTANCE_NESTING_DEPTH);
    return;
  }
  flatten_prototype_prim(ctx, prototype, prototype, instance_matrix, proxy_path, depth);
}

static void flatten_instances_below(InstanceFlattenContext &ctx,
                                    const pxr::UsdPrim &prim,
                                    const Set<pxr::SdfPath> &instancer_prototypes)
{
  if (instancer_prototypes.contains(prim.GetPath())) {
    return;
  }
  if (prim.IsInstance()) {
    flatten_instance(
        ctx, prim, evaluate_world_matrix(prim, ctx.time, ctx.apply_unit_scale), prim.GetPath(), 0);
    return;
  }
  for (const pxr::UsdPrim &child : prim.GetChildren()) {
    flatten_instances_below(ctx, child, instancer_prototypes);
  }
}

Vector<SceneGraphInstancedMesh> flatten_scene_graph_instances(const pxr::UsdPrim &root,
                                                              const pxr::UsdTimeCode time,
                                                              const bool apply_unit_scale)
{
  if (!root || root.IsInPrototype()) {
    return {};
  }
  Set<pxr::SdfPath> instancer_prototypes;
  collect_instancer_prototypes(root, instancer_prototypes);
  InstanceFlattenContext ctx{time, apply_unit_scale, pxr::UsdGeomXformCache(time), {}, {}};
  flatten_instances_below(ctx, root, instancer_prototypes);
  return std::move(ctx.result);
}

}  // namespace blender::io::usd
