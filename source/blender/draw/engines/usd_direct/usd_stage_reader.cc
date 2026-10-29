/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_reader.hh"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "CLG_log.h"

#ifdef WITH_USD

#  include <pxr/base/gf/matrix4d.h>
#  include <pxr/base/gf/vec2f.h>
#  include <pxr/base/gf/vec3f.h>
#  include <pxr/base/tf/span.h>
#  include <pxr/base/tf/token.h>
#  include <pxr/base/vt/array.h>
#  include <pxr/base/vt/value.h>
#  include <pxr/usd/sdf/path.h>
#  include <pxr/usd/usd/attribute.h>
#  include <pxr/usd/usd/prim.h>
#  include <pxr/usd/usd/stage.h>
#  include <pxr/usd/usdGeom/imageable.h>
#  include <pxr/usd/usdGeom/mesh.h>
#  include <pxr/usd/usdGeom/metrics.h>
#  include <pxr/usd/usdGeom/pointBased.h>
#  include <pxr/usd/usdGeom/primvarsAPI.h>
#  include <pxr/usd/usdGeom/tokens.h>
#  include <pxr/usd/usdGeom/xform.h>
#  include <pxr/usd/usdGeom/xformable.h>

#  include "BKE_attribute.hh"
#  include "BKE_lib_id.hh"
#  include "BKE_mesh.hh"

#  include "BLI_fileops.hh"
#  include "BLI_index_range.hh"
#  include "BLI_map.hh"
#  include "BLI_math_base_c.hh"
#  include "BLI_math_matrix.hh"
#  include "BLI_math_matrix_c.hh"
#  include "BLI_math_rotation_c.hh"
#  include "BLI_math_vector_c.hh"
#  include "BLI_memory_utils.hh"
#  include "BLI_task.hh"

#  include "DNA_mesh_types.h"
#  include "DNA_scene_types.h"

#  include "intern/usd_reader_stage.hh"

#  include "usd_mesh_convert.hh"
#  include "usd_resource_cache.hh"
#  include "usd_stage_static_cache.hh"

namespace blender::draw::usd_direct {

static CLG_LogRef LOG = {"draw.usd_direct"};

/* World matrices stay in stage units: the importer's Scale and unit conversion are applied at draw
 * time as part of the stage record's root transform. */
static constexpr bool apply_unit_scale = false;

namespace {

namespace usdtokens {
static const pxr::TfToken normals("normals", pxr::TfToken::Immortal);
static const pxr::TfToken st("st", pxr::TfToken::Immortal);
static const pxr::TfToken st0("st0", pxr::TfToken::Immortal);
static const pxr::TfToken uv("uv", pxr::TfToken::Immortal);
}  // namespace usdtokens

static bool transform_matrices_equal(const float4x4 &a, const float4x4 &b)
{
  for (int column = 0; column < 4; column++) {
    for (int row = 0; row < 4; row++) {
      if (a[column][row] != b[column][row]) {
        return false;
      }
    }
  }
  return true;
}

static bool transform_motion_differs(const Span<float4x4> previous,
                                     const Span<float4x4> current,
                                     const Span<float4x4> next)
{
  if (previous.size() != current.size() || next.size() != current.size()) {
    return false;
  }

  for (const int64_t i : current.index_range()) {
    if (!transform_matrices_equal(previous[i], current[i]) ||
        !transform_matrices_equal(next[i], current[i]))
    {
      return true;
    }
  }
  return false;
}

static void set_mesh_transform_motion(MeshData &mesh,
                                      const Span<float4x4> previous,
                                      const Span<float4x4> next)
{
  const Span<float4x4> current = transforms_for_mesh(mesh);
  if (!transform_motion_differs(previous, current, next)) {
    mesh.has_transform_motion = false;
    mesh.previous_instance_transforms.clear();
    mesh.next_instance_transforms.clear();
    return;
  }

  mesh.has_transform_motion = true;
  mesh.previous_transform = previous.first();
  mesh.next_transform = next.first();
  mesh.previous_instance_transforms.clear();
  mesh.next_instance_transforms.clear();
  if (!mesh.instance_transforms.is_empty()) {
    mesh.previous_instance_transforms.extend(previous.data(), previous.size());
    mesh.next_instance_transforms.extend(next.data(), next.size());
  }
}

static int normalized_purpose_bits(const int purpose_bits)
{
  /* Treat zero as Render for memset-initialized tests and unversioned scene data. */
  return purpose_bits == 0 ? USD_DIRECT_PURPOSE_RENDER : purpose_bits;
}

static int surface_purpose_bits(const int purpose_bits)
{
  return normalized_purpose_bits(purpose_bits) &
         (USD_DIRECT_PURPOSE_RENDER | USD_DIRECT_PURPOSE_PROXY | USD_DIRECT_PURPOSE_GUIDE);
}

static bool bounds_purpose_enabled(const int purpose_bits)
{
  return (normalized_purpose_bits(purpose_bits) & USD_DIRECT_PURPOSE_BOUNDS) != 0;
}

static uint8_t io_purpose_mask(const int purpose_bits)
{
  const int bits = normalized_purpose_bits(purpose_bits);
  uint8_t mask = 0;
  if (bits & USD_DIRECT_PURPOSE_RENDER) {
    mask |= io::usd::PURPOSE_RENDER;
  }
  if (bits & USD_DIRECT_PURPOSE_PROXY) {
    mask |= io::usd::PURPOSE_PROXY;
  }
  if (bits & USD_DIRECT_PURPOSE_GUIDE) {
    mask |= io::usd::PURPOSE_GUIDE;
  }
  return mask;
}

static bool prim_passes_purpose(const pxr::UsdPrim &prim, const int purpose_bits)
{
  if (!prim) {
    return false;
  }

  const pxr::UsdGeomImageable imageable(prim);
  if (!imageable) {
    return true;
  }

  const uint8_t mask = io_purpose_mask(purpose_bits);
  if (!io::usd::include_by_purpose(imageable, mask, false)) {
    return false;
  }
  /* The io/usd filter always keeps prims with the default purpose, the viewport only shows them
   * together with the render purpose. */
  return (mask & io::usd::PURPOSE_RENDER) != 0 ||
         imageable.ComputePurpose() != pxr::UsdGeomTokens->default_;
}

/**
 * #prim_passes_purpose for a prim that is not reached by a traversal pruned by purpose, like an
 * instancer or an instance proxy: its ancestors pass the purpose filter too.
 */
static bool prim_and_ancestors_pass_purpose(const pxr::UsdPrim &prim, const int purpose_bits)
{
  if (!prim_passes_purpose(prim, purpose_bits)) {
    return false;
  }
  const uint8_t mask = io_purpose_mask(purpose_bits);
  for (pxr::UsdPrim ancestor = prim.GetParent(); ancestor && !ancestor.IsPseudoRoot();
       ancestor = ancestor.GetParent())
  {
    const pxr::UsdGeomImageable imageable(ancestor);
    if (imageable && !io::usd::include_by_purpose(imageable, mask, false)) {
      return false;
    }
  }
  return true;
}

static bool prim_matches_bounds_filter(const pxr::UsdPrim &prim, const int purpose_bits)
{
  const int filter_bits = surface_purpose_bits(purpose_bits);
  if (filter_bits == 0) {
    return true;
  }
  return prim_passes_purpose(prim, filter_bits);
}

/**
 * True when neither \a prim nor any of its ancestors is invisible at \a time. Pass an instancer or
 * an instance proxy: the visibility above a point instancer prototype does not apply to the
 * instances.
 */
static bool prim_is_visible(const pxr::UsdPrim &prim, const pxr::UsdTimeCode time)
{
  for (pxr::UsdPrim ancestor = prim; ancestor && !ancestor.IsPseudoRoot();
       ancestor = ancestor.GetParent())
  {
    const pxr::UsdGeomImageable imageable(ancestor);
    if (imageable && !io::usd::include_by_visibility(imageable, true, false, time)) {
      return false;
    }
  }
  return true;
}

/** The xform bit of the animation flags of \a prim: set when its transform or an ancestor's varies
 * over time. */
static uint32_t xform_animation_flags_for_prim(const pxr::UsdPrim &prim)
{
  return (io::usd::classify_mesh_animation(prim) & io::usd::PRIM_ANIMATION_XFORM) ?
             uint32_t(USD_PRIM_ANIMATION_XFORM) :
             uint32_t(USD_PRIM_ANIMATION_STATIC);
}

static bool is_point_instancer(const pxr::UsdPrim &prim)
{
  return prim && prim.GetTypeName() == pxr::UsdGeomTokens->PointInstancer;
}

static bool point_instancer_attrs_might_be_time_varying(const pxr::UsdPrim &prim)
{
  const pxr::TfToken names[] = {pxr::UsdGeomTokens->positions,
                                pxr::UsdGeomTokens->orientations,
                                pxr::UsdGeomTokens->scales,
                                pxr::UsdGeomTokens->protoIndices,
                                pxr::UsdGeomTokens->ids,
                                pxr::UsdGeomTokens->invisibleIds};
  for (const pxr::TfToken &name : names) {
    const pxr::UsdAttribute attr = prim.GetAttribute(name);
    if (attr && attr.ValueMightBeTimeVarying()) {
      return true;
    }
  }
  return false;
}

/** The animation flags a point instancer contributes to the meshes it instances. */
static uint32_t point_instancer_animation_flags_for_prim(const pxr::UsdPrim &prim)
{
  uint32_t flags = xform_animation_flags_for_prim(prim);
  if (point_instancer_attrs_might_be_time_varying(prim)) {
    flags |= USD_PRIM_ANIMATION_INSTANCER;
  }
  return flags;
}

/** Return true if \a path is \a prefix or below it, for any of \a prefixes. */
static bool path_has_any_prefix(const pxr::SdfPath &path, const Span<pxr::SdfPath> prefixes)
{
  for (const pxr::SdfPath &prefix : prefixes) {
    if (!prefix.IsEmpty() && path.HasPrefix(prefix)) {
      return true;
    }
  }
  return false;
}

static uint32_t mesh_animation_flags_for_prim(const pxr::UsdPrim &prim,
                                              const io::usd::SkelEvalContext *skel_context)
{
  const uint8_t io_flags = io::usd::classify_mesh_animation(prim);
  uint32_t flags = USD_PRIM_ANIMATION_STATIC;
  if (io_flags & io::usd::PRIM_ANIMATION_XFORM) {
    flags |= USD_PRIM_ANIMATION_XFORM;
  }
  if (io_flags & io::usd::PRIM_ANIMATION_TOPOLOGY) {
    flags |= USD_PRIM_ANIMATION_TOPOLOGY;
  }
  else if (io_flags & io::usd::PRIM_ANIMATION_POINTS) {
    flags |= USD_PRIM_ANIMATION_POINTS;
  }
  if (skel_context != nullptr && (io::usd::is_skinned_mesh(*skel_context, prim) ||
                                  io::usd::has_blend_shapes(*skel_context, prim)))
  {
    flags |= USD_PRIM_ANIMATION_SKEL_DEFORMED;
  }
  return flags;
}

/** True for a mesh that only its transform can animate and that authors no motion vectors. */
static bool mesh_is_static(const pxr::UsdPrim &prim, const io::usd::SkelEvalContext *skel_context)
{
  if ((mesh_animation_flags_for_prim(prim, skel_context) & ~uint32_t(USD_PRIM_ANIMATION_XFORM)) !=
      0)
  {
    return false;
  }
  const pxr::UsdGeomPointBased point_based(prim);
  return !point_based || (!point_based.GetVelocitiesAttr().HasAuthoredValue() &&
                          !point_based.GetAccelerationsAttr().HasAuthoredValue());
}

static std::string mesh_base_prim_path(const std::string &prim_path)
{
  const size_t material_chunk_pos = prim_path.find('#');
  if (material_chunk_pos == std::string::npos) {
    return prim_path;
  }
  return prim_path.substr(0, material_chunk_pos);
}

/**
 * Collect the point instancers at or below \a prim and the prototype paths they target, following
 * the prototypes to the instancers nested in them. Does not descend into the children of an
 * instancer other than through its prototypes.
 */
static void gather_point_instancers(const pxr::UsdPrim &prim,
                                    Vector<pxr::UsdPrim> &r_instancers,
                                    Vector<pxr::SdfPath> &r_prototype_paths,
                                    Set<std::string> &visited)
{
  if (!prim) {
    return;
  }
  if (!is_point_instancer(prim)) {
    for (const pxr::UsdPrim &child_prim : prim.GetChildren()) {
      gather_point_instancers(child_prim, r_instancers, r_prototype_paths, visited);
    }
    return;
  }
  if (!visited.add(prim.GetPath().GetString())) {
    return;
  }
  r_instancers.append(prim);
  pxr::SdfPathVector targets;
  if (const pxr::UsdRelationship prototypes = prim.GetRelationship(pxr::UsdGeomTokens->prototypes))
  {
    prototypes.GetTargets(&targets);
  }
  for (const pxr::SdfPath &target : targets) {
    r_prototype_paths.append(target);
    gather_point_instancers(
        prim.GetStage()->GetPrimAtPath(target), r_instancers, r_prototype_paths, visited);
  }
}

/** Velocities, accelerations and the diagnostics of a mesh prim's motion data. */
struct MeshMotionResult {
  Vector<float3> velocities;
  Vector<float3> accelerations;
  GeometryMotionSource source = GeometryMotionSource::None;
  GeometryMotionDiagnostic diagnostic = GeometryMotionDiagnostic::None;
};

static MeshMotionResult evaluate_mesh_motion_data(const pxr::UsdPrim &mesh_prim,
                                                  const MotionTimeNeighborhood &neighborhood,
                                                  const int point_count)
{
  MeshMotionResult result;

  io::usd::MeshMotion motion = io::usd::evaluate_mesh_motion(mesh_prim, neighborhood);

  const pxr::UsdGeomPointBased point_based(mesh_prim);
  if (point_based.GetVelocitiesAttr().HasAuthoredValue()) {
    /* Authored velocities are never replaced by finite differences. */
    if (motion.source != io::usd::MeshMotionSource::Authored ||
        motion.velocities.size() != point_count)
    {
      result.diagnostic = GeometryMotionDiagnostic::AuthoredVelocitySizeMismatch;
      return result;
    }
    result.velocities = std::move(motion.velocities);
    result.source = GeometryMotionSource::AuthoredVelocity;
    if (point_based.GetAccelerationsAttr().HasAuthoredValue()) {
      if (motion.accelerations.size() == point_count) {
        result.accelerations = std::move(motion.accelerations);
      }
      else {
        result.diagnostic = GeometryMotionDiagnostic::AuthoredAccelerationSizeMismatch;
      }
    }
    return result;
  }

  result.diagnostic = GeometryMotionDiagnostic::AuthoredVelocityMissing;
  switch (motion.missing) {
    case io::usd::MeshMotionMissing::None:
      if (motion.velocities.size() == point_count) {
        result.velocities = std::move(motion.velocities);
        result.source = GeometryMotionSource::DerivedVelocity;
      }
      break;
    case io::usd::MeshMotionMissing::NoSamples:
      result.diagnostic = GeometryMotionDiagnostic::SparsePositionSamples;
      break;
    case io::usd::MeshMotionMissing::TopologyDiffers:
      result.diagnostic = GeometryMotionDiagnostic::TopologyMismatch;
      break;
  }
  return result;
}

static void apply_mesh_motion_data(const MeshMotionResult &motion, MeshData &mesh_data)
{
  mesh_data.velocities = motion.velocities;
  mesh_data.accelerations = motion.accelerations;
  mesh_data.motion_source = motion.source;
  mesh_data.motion_diagnostic = motion.diagnostic;
}

/* Whether the authored normals a mesh actually reads from might be time-varying. Mirrors the
 * source resolution in `usd_mesh_normal_values`: the `primvars:normals` primvar takes priority
 * over `UsdGeomMesh::GetNormalsAttr()`. Used to decide, for points-animated meshes, whether
 * authored normals follow the deformation (time-varying: keep them) or are static (recompute
 * from the deformed positions). */
static bool usd_mesh_normals_might_be_time_varying(const pxr::UsdGeomMesh &usd_mesh)
{
  pxr::UsdGeomPrimvarsAPI primvars(usd_mesh);
  pxr::UsdGeomPrimvar normal_primvar = primvars.GetPrimvar(usdtokens::normals);
  if (normal_primvar && normal_primvar.HasAuthoredValue()) {
    return normal_primvar.ValueMightBeTimeVarying();
  }
  return usd_mesh.GetNormalsAttr().ValueMightBeTimeVarying();
}

/** Whether \a mesh has the topology the groups of \a cached were converted from. */
static bool mesh_topology_matches(const StageStaticData::CachedDeformingMesh &cached,
                                  const Mesh &mesh)
{
  return cached.verts_num == mesh.verts_num &&
         cached.face_offsets.as_span() == mesh.face_offsets() &&
         cached.corner_verts.as_span() == mesh.corner_verts();
}

/**
 * Per-face material bindings of \a mesh, which io/usd read from \a topology_prim. The material
 * bindings are read from \a material_prim, which is \a topology_prim or the instance proxy of it.
 * Faces the mesh read dropped as malformed shift the face indices of the face subsets, so the
 * subsets cannot be mapped and every face gets the material bound to the mesh itself.
 */
static io::usd::FaceMaterialBindings read_mesh_face_material_bindings(
    const pxr::UsdPrim &topology_prim,
    const pxr::UsdPrim &material_prim,
    const Mesh &mesh,
    const pxr::UsdTimeCode time)
{
  io::usd::FaceMaterialBindings bindings = io::usd::read_face_material_bindings(
      material_prim, mesh.faces_num, io::usd::MtlPurpose::Preview, time);
  if (int(pxr::UsdGeomMesh(topology_prim).GetFaceCount(time)) != mesh.faces_num) {
    CLOG_WARN(&LOG,
              "USD Direct Viewport: mesh prim '%s' has malformed faces; material subsets were "
              "ignored",
              topology_prim.GetPath().GetText());
    bindings.face_indices.fill(bindings.mesh_level_index);
  }
  return bindings;
}

static std::string mesh_chunk_prim_path(const std::string &prim_path,
                                        const std::string &material_path,
                                        const int group_index,
                                        const int group_count)
{
  if (group_count == 1) {
    return prim_path;
  }

  return prim_path + "#material" + std::to_string(group_index) + ":" +
         (material_path.empty() ? "default" : material_path);
}

}  // namespace

void USDStageReader::clear()
{
  meshes_.clear();
  bounds_.clear();
  prim_paths_.clear();
  default_prim_path_.clear();
  stage_time_metadata_ = {};
  motion_neighborhood_ = {};
  static_data_ = nullptr;
  io_reader_ = nullptr;
  skel_context_ = nullptr;
  last_error_state_ = USD_DIRECT_ERROR_NONE;
}

UsdStageLease USDStageReader::acquire_stage(const StringRef filepath)
{
  UsdStageLease lease(filepath);
  if (!lease.stage()) {
    last_error_state_ = lease.status() == io::usd::StageOpenStatus::Missing ?
                            USD_DIRECT_ERROR_FILE_NOT_FOUND :
                            USD_DIRECT_ERROR_PARSE_ERROR;
  }
  return lease;
}

void USDStageReader::set_prim_index(const pxr::UsdStageRefPtr &stage)
{
  io::usd::PrimIndex index = io::usd::gather_prim_index(stage);
  prim_paths_ = std::move(index.prim_paths);
  default_prim_path_ = std::move(index.default_prim_path);
}

bool USDStageReader::load_stage_prim_index(const StringRef filepath)
{
  clear();

  const UsdStageLease lease = acquire_stage(filepath);
  const pxr::UsdStageRefPtr &stage = lease.stage();
  if (!stage) {
    return false;
  }

  stage_time_metadata_ = io::usd::read_stage_metadata(stage);
  set_prim_index(stage);
  return true;
}

Vector<double> USDStageReader::gather_authored_time_samples(const StringRef filepath,
                                                            const StringRef prim_path)
{
  Vector<double> result;

  const std::string filepath_str(filepath.data(), filepath.size());
  const UsdStageLease lease = acquire_stage(filepath);
  const pxr::UsdStageRefPtr &stage = lease.stage();
  if (!stage) {
    return result;
  }

  const pxr::UsdPrim root_prim = io::usd::find_root_prim(stage, prim_path).prim;
  if (!root_prim) {
    return result;
  }

  /* The authored-sample union for a subtree is frame-invariant, so it is gathered once per
   * (stage, root) and reused on later frames from the per-stage static cache. This is the
   * motion-blur neighborhood path, which otherwise re-walks every prim every frame. */
  const std::string root_path = root_prim.GetPath().GetString();
  StageStaticData &static_data = usd_stage_static_cache_acquire(filepath_str);
  if (const Vector<double> *cached = static_data.authored_time_samples(root_path)) {
    return *cached;
  }

  result = io::usd::gather_authored_time_samples(root_prim);
  static_data.set_authored_time_samples(root_path, result);
  return result;
}

MotionTimeNeighborhood USDStageReader::resolve_time_neighborhood_for_stage(
    const StringRef filepath,
    const pxr::UsdTimeCode current,
    const MotionShutter &shutter,
    const StringRef prim_path)
{
  const Vector<double> samples = gather_authored_time_samples(filepath, prim_path);
  return io::usd::resolve_time_neighborhood(samples.as_span(), current, shutter);
}

bool USDStageReader::load_stage(const StringRef filepath,
                                const StringRef prim_path,
                                const pxr::UsdTimeCode time_code,
                                const int purpose_bits,
                                const MotionTimeNeighborhood &motion_neighborhood,
                                const bool build_prim_index)
{
  clear();
  time_code_ = time_code;
  motion_neighborhood_ = motion_neighborhood;
  if (motion_neighborhood_.current.IsDefault() && !time_code_.IsDefault()) {
    motion_neighborhood_.previous = time_code_;
    motion_neighborhood_.current = time_code_;
    motion_neighborhood_.next = time_code_;
    motion_neighborhood_.count = 1;
  }
  purpose_bits_ = normalized_purpose_bits(purpose_bits);

  const std::string filepath_str(filepath.data(), filepath.size());
  const UsdStageLease lease = acquire_stage(filepath);
  const pxr::UsdStageRefPtr &stage = lease.stage();
  if (!stage) {
    return false;
  }

  /* Acquire the per-stage static-analysis cache so fully-static / xform-only meshes can be
   * extracted/triangulated once and reused on later frames. Keyed by the same filepath as the
   * stage cache and invalidated in lockstep with it. */
  static_data_ = &usd_stage_static_cache_acquire(filepath_str);

  stage_time_metadata_ = io::usd::read_stage_metadata(stage);
  /* The prim-index walk is frame-invariant and only consumed by initial load / the synchronous
   * collection-instance load paths / prim-index requests; the background job worker reads the
   * published index from `load_stage_prim_index` instead, so per-frame resample jobs skip it.
   */
  if (build_prim_index) {
    set_prim_index(stage);
  }

  const pxr::UsdPrim root_prim = io::usd::find_root_prim(stage, prim_path).prim;
  if (!root_prim) {
    return false;
  }

  Vector<pxr::UsdPrim> instancers;
  Vector<pxr::SdfPath> prototype_paths;
  {
    Set<std::string> visited;
    gather_point_instancers(root_prim, instancers, prototype_paths, visited);
  }
  /* Instancers nested in a prototype are expanded through their outer instancer. */
  Vector<pxr::UsdPrim> top_level_instancers;
  Vector<pxr::SdfPath> top_level_instancer_paths;
  for (const pxr::UsdPrim &instancer : instancers) {
    if (!path_has_any_prefix(instancer.GetPath(), prototype_paths.as_span())) {
      top_level_instancers.append(instancer);
      top_level_instancer_paths.append(instancer.GetPath());
    }
  }

  if (bounds_purpose_enabled(purpose_bits_)) {
    extract_bounds_recursive(root_prim, prototype_paths.as_span());
  }

  const int surface_bits = surface_purpose_bits(purpose_bits_);
  if (surface_bits == 0) {
    return true;
  }

  io::usd::USDImportParams import_params{};
  import_params.scale = 1.0f;
  import_params.mtl_purpose = io::usd::MtlPurpose::Preview;
  io::usd::USDStageReader io_reader(stage, import_params);
  io_reader_ = &io_reader;
  prepare_skel_context(root_prim);

  const uint8_t purposes = io_purpose_mask(surface_bits);
  for (const std::string &mesh_path :
       io::usd::enumerate_mesh_prims(root_prim, time_code_, purposes, true))
  {
    const pxr::UsdPrim mesh_prim = stage->GetPrimAtPath(pxr::SdfPath(mesh_path));
    if (!prim_passes_purpose(mesh_prim, purpose_bits_) ||
        path_has_any_prefix(mesh_prim.GetPath(), top_level_instancer_paths.as_span()))
    {
      continue;
    }
    const int first_mesh_index = int(meshes_.size());
    extract_mesh_prim(mesh_prim, mesh_prim, Span<float4x4>(), "", USD_PRIM_ANIMATION_STATIC);
    attach_transform_motion(mesh_prim, first_mesh_index);
  }
  for (const pxr::UsdPrim &instancer : top_level_instancers) {
    if (prim_and_ancestors_pass_purpose(instancer, purpose_bits_) &&
        prim_is_visible(instancer, time_code_))
    {
      extract_point_instancer(instancer);
    }
  }
  extract_scene_graph_instances(root_prim);
  io_reader_ = nullptr;
  apply_skel_deformation_to_meshes(stage);
  skel_context_ = nullptr;
  return true;
}

void USDStageReader::prepare_skel_context(const pxr::UsdPrim &root_prim)
{
  /* The skel context is frame-invariant, so it is built once per (stage, root) in the per-stage
   * static cache. Without one (the motion-sample sub-reader) a one-shot context is built. */
  if (static_data_ != nullptr) {
    StageStaticData::CachedSkelContext &cached = static_data_->skel_context_for_build(
        root_prim.GetPath().GetString());
    if (!cached.built) {
      io::usd::build_skel_eval_context(root_prim, cached.context);
      cached.built = true;
    }
    skel_context_ = &cached.context;
    return;
  }
  local_skel_context_ = io::usd::SkelEvalContext();
  io::usd::build_skel_eval_context(root_prim, local_skel_context_);
  skel_context_ = &local_skel_context_;
}

void USDStageReader::apply_skel_deformation_to_meshes(const pxr::UsdStageRefPtr &stage)
{
  if (skel_context_ == nullptr || skel_context_->bindings.is_empty() || meshes_.is_empty()) {
    return;
  }

  /* The deformed points are in the mesh's local space, so the mesh transform stays as it is. */
  threading::parallel_for(meshes_.index_range(), 8, [&](const IndexRange range) {
    for (const int i : range) {
      MeshData &mesh = meshes_[i];
      if (!mesh.instance_transforms.is_empty() || mesh.positions.is_empty()) {
        continue;
      }
      const pxr::UsdPrim prim = stage->GetPrimAtPath(
          pxr::SdfPath(mesh_base_prim_path(mesh.prim_path)));
      Vector<float3> deformed;
      if (!prim || !io::usd::evaluate_deformed_points(
                       *skel_context_, prim, time_code_, mesh.positions, deformed))
      {
        continue;
      }
      mesh.positions = std::move(deformed);

      /* Authored normals (read at the bind pose) go stale once points move, and blend shape
       * normal offsets are not evaluated. Clear them so the geometry processor recomputes them
       * from the deformed positions. */
      mesh.normals.clear();
      mesh.normal_domain = GeometryAttributeDomain::Point;
    }
  });
}

void USDStageReader::attach_transform_motion(const pxr::UsdPrim &prim, const int first_mesh_index)
{
  if (motion_neighborhood_.count <= 1 ||
      (!motion_neighborhood_.has_previous() && !motion_neighborhood_.has_next()) ||
      first_mesh_index >= meshes_.size())
  {
    return;
  }

  const io::usd::TransformMotion motion = io::usd::evaluate_transform_motion(
      prim, motion_neighborhood_, apply_unit_scale);
  if (motion.is_static) {
    return;
  }
  for (const int i : IndexRange(first_mesh_index, meshes_.size() - first_mesh_index)) {
    meshes_[i].has_transform_motion = true;
    meshes_[i].previous_transform = motion.previous;
    meshes_[i].next_transform = motion.next;
  }
}

static Map<std::string, Span<float4x4>> matrices_by_mesh_path(
    const Span<io::usd::InstancedMesh> meshes)
{
  Map<std::string, Span<float4x4>> result;
  for (const io::usd::InstancedMesh &mesh : meshes) {
    result.add_overwrite(mesh.mesh_path, mesh.matrices.as_span());
  }
  return result;
}

bool USDStageReader::has_motion_neighborhood() const
{
  return motion_neighborhood_.count > 1 &&
         (motion_neighborhood_.has_previous() || motion_neighborhood_.has_next());
}

void USDStageReader::attach_instance_motion(
    const int first_mesh_index,
    const Map<std::string, Span<float4x4>> &previous_matrices,
    const Map<std::string, Span<float4x4>> &next_matrices)
{
  /* Key by the base prim path: a mesh split into per-material chunks has the same per-instance
   * transforms on every chunk. */
  for (const int i : IndexRange(first_mesh_index, meshes_.size() - first_mesh_index)) {
    MeshData &mesh = meshes_[i];
    if (mesh.instance_transforms.is_empty()) {
      continue;
    }
    const std::string base_path = mesh_base_prim_path(mesh.prim_path);
    const Span<float4x4> *previous = previous_matrices.lookup_ptr(base_path);
    const Span<float4x4> *next = next_matrices.lookup_ptr(base_path);
    if (previous != nullptr && next != nullptr) {
      set_mesh_transform_motion(mesh, *previous, *next);
    }
  }
}
void USDStageReader::extract_bounds_recursive(
    const pxr::UsdPrim &prim, const Span<pxr::SdfPath> point_instancer_prototype_paths)
{
  if (!prim) {
    return;
  }

  if (path_has_any_prefix(prim.GetPath(), point_instancer_prototype_paths)) {
    return;
  }
  const pxr::UsdGeomImageable imageable(prim);
  if (imageable && !io::usd::include_by_visibility(imageable, true, false, time_code_)) {
    return;
  }

  if (prim.IsA<pxr::UsdGeomPointBased>() && prim_matches_bounds_filter(prim, purpose_bits_)) {
    extract_bounds_from_prim(prim,
                             io::usd::evaluate_world_matrix(prim, time_code_, apply_unit_scale));
  }

  for (const pxr::UsdPrim &child_prim : prim.GetChildren()) {
    extract_bounds_recursive(child_prim, point_instancer_prototype_paths);
  }
}

void USDStageReader::extract_bounds_from_prim(const pxr::UsdPrim &prim, const float4x4 &transform)
{
  pxr::UsdGeomPointBased point_based(prim);
  if (!point_based) {
    return;
  }

  const std::string prim_path = prim.GetPath().GetString();

  /* A prim whose `points` do not time-vary has a frame-invariant local box; only the per-frame
   * world `transform` changes. When backed by the static cache, compute that box once and reuse it
   * on later frames, skipping the full points read and min/max scan. The cached box is
   * the LOCAL box only; the current `transform` (and the later stage-transform composition) are
   * always applied fresh, so xform-animated static-points prims stay correct. */
  const bool points_are_static = static_data_ != nullptr &&
                                 !point_based.GetPointsAttr().ValueMightBeTimeVarying();

  if (points_are_static) {
    if (const StageStaticData::CachedBounds *cached = static_data_->static_bounds(prim_path)) {
      BoundsData bounds;
      bounds.center = cached->center;
      bounds.half_extent = cached->half_extent;
      bounds.transform = transform;
      bounds.prim_path = prim_path;
      bounds_.append(std::move(bounds));
      return;
    }
  }

  pxr::VtArray<pxr::GfVec3f> points;
  if (!point_based.GetPointsAttr().Get(&points, time_code_) || points.empty()) {
    return;
  }

  float3 min = float3(std::numeric_limits<float>::max());
  float3 max = float3(std::numeric_limits<float>::lowest());
  for (const pxr::GfVec3f &point : points) {
    const float3 pos = float3(point[0], point[1], point[2]);
    if (!is_finite_v3(pos)) {
      log_warning_once(prim_path + ":invalid_bounds_points",
                       "USD Direct Viewport: point-based prim '" + prim_path +
                           "' has non-finite points; skipping bounds");
      return;
    }
    min = math::min(min, pos);
    max = math::max(max, pos);
  }

  BoundsData bounds;
  bounds.center = (min + max) * 0.5f;
  bounds.half_extent = math::max((max - min) * 0.5f, float3(0.0001f));
  bounds.transform = transform;
  bounds.prim_path = prim_path;

  /* Cache the local box for static-points prims (only finite boxes reach here, so a later cache
   * hit is always valid). Point-animated prims fall through and recompute every frame. */
  if (points_are_static) {
    static_data_->set_static_bounds(
        prim_path, StageStaticData::CachedBounds{bounds.center, bounds.half_extent});
  }

  bounds_.append(std::move(bounds));
}

void USDStageReader::extract_mesh_prim(const pxr::UsdPrim &prim,
                                       const pxr::UsdPrim &material_prim,
                                       const Span<float4x4> instance_transforms,
                                       const StringRef async_update_prim_path,
                                       const uint32_t inherited_animation_flags)
{
  if (mesh_is_static(prim, skel_context_)) {
    extract_static_mesh(prim,
                        material_prim,
                        instance_transforms,
                        async_update_prim_path,
                        inherited_animation_flags);
    return;
  }
  const float4x4 transform = instance_transforms.is_empty() ?
                                 io::usd::evaluate_world_matrix(
                                     prim, time_code_, apply_unit_scale) :
                                 instance_transforms.first();
  extract_mesh(prim,
               material_prim,
               transform,
               instance_transforms,
               async_update_prim_path,
               inherited_animation_flags);
}

void USDStageReader::extract_point_instancer(const pxr::UsdPrim &prim)
{
  const std::string instancer_path = prim.GetPath().GetString();
  const Vector<io::usd::InstancedMesh> instanced = io::usd::flatten_point_instancer(
      prim, time_code_, apply_unit_scale);
  if (instanced.is_empty()) {
    log_warning_once(instancer_path + ":no_instanced_meshes",
                     "USD Direct Viewport: PointInstancer '" + instancer_path +
                         "' instances no supported mesh; skipping");
    return;
  }

  /* Animated instancers nested in the prototypes also drive the instance transforms, wherever
   * their own prototypes are. */
  uint32_t flags = USD_PRIM_ANIMATION_STATIC;
  {
    Vector<pxr::UsdPrim> instancers;
    Vector<pxr::SdfPath> prototype_paths;
    Set<std::string> visited;
    gather_point_instancers(prim, instancers, prototype_paths, visited);
    for (const pxr::UsdPrim &instancer : instancers) {
      flags |= point_instancer_animation_flags_for_prim(instancer);
    }
  }
  const int first_mesh_index = int(meshes_.size());
  for (const io::usd::InstancedMesh &entry : instanced) {
    const pxr::UsdPrim mesh_prim = io_reader_->stage()->GetPrimAtPath(
        pxr::SdfPath(entry.mesh_path));
    extract_mesh_prim(mesh_prim, mesh_prim, entry.matrices, instancer_path, flags);
  }

  if (has_motion_neighborhood()) {
    const Vector<io::usd::InstancedMesh> previous = io::usd::flatten_point_instancer(
        prim, motion_neighborhood_.previous, apply_unit_scale);
    const Vector<io::usd::InstancedMesh> next = io::usd::flatten_point_instancer(
        prim, motion_neighborhood_.next, apply_unit_scale);
    attach_instance_motion(
        first_mesh_index, matrices_by_mesh_path(previous), matrices_by_mesh_path(next));
  }
}

/** The matrix of each instance of the meshes in \a meshes, by the path of its instance proxy. */
static Map<std::string, float4x4> matrices_by_proxy_path(
    const Span<io::usd::SceneGraphInstancedMesh> meshes)
{
  Map<std::string, float4x4> result;
  for (const io::usd::SceneGraphInstancedMesh &mesh : meshes) {
    for (const int i : mesh.matrices.index_range()) {
      result.add_overwrite(mesh.proxy_mesh_paths[i], mesh.matrices[i]);
    }
  }
  return result;
}

void USDStageReader::extract_scene_graph_instances(const pxr::UsdPrim &root_prim)
{
  const Vector<io::usd::SceneGraphInstancedMesh> instanced =
      io::usd::flatten_scene_graph_instances(root_prim, time_code_, apply_unit_scale);
  if (instanced.is_empty()) {
    return;
  }

  const bool has_motion = has_motion_neighborhood();
  Map<std::string, float4x4> previous_matrices;
  Map<std::string, float4x4> next_matrices;
  if (has_motion) {
    const Vector<io::usd::SceneGraphInstancedMesh> previous =
        io::usd::flatten_scene_graph_instances(
            root_prim, motion_neighborhood_.previous, apply_unit_scale);
    const Vector<io::usd::SceneGraphInstancedMesh> next = io::usd::flatten_scene_graph_instances(
        root_prim, motion_neighborhood_.next, apply_unit_scale);
    previous_matrices = matrices_by_proxy_path(previous);
    next_matrices = matrices_by_proxy_path(next);
  }

  /* Instances of one prototype mesh drawn with the same materials. */
  struct InstanceGroup {
    /** The proxy of the first instance, which the materials are read from. */
    pxr::UsdPrim proxy_prim;
    uint32_t animation_flags = USD_PRIM_ANIMATION_STATIC;
    Vector<float4x4> matrices;
    Vector<float4x4> previous_matrices;
    Vector<float4x4> next_matrices;
  };

  const pxr::UsdStageRefPtr &stage = io_reader_->stage();
  for (const io::usd::SceneGraphInstancedMesh &entry : instanced) {
    const pxr::UsdPrim mesh_prim = stage->GetPrimAtPath(pxr::SdfPath(entry.prototype_mesh_path));
    if (!mesh_prim) {
      continue;
    }
    const int faces_num = int(pxr::UsdGeomMesh(mesh_prim).GetFaceCount(time_code_));

    /* The purpose, visibility, materials and xforms authored on an instance or above it are only
     * visible through its own proxy, so the instances are filtered and grouped per proxy. */
    Vector<InstanceGroup> groups;
    Map<std::string, int> group_by_materials;
    for (const int i : entry.matrices.index_range()) {
      const std::string &proxy_path = entry.proxy_mesh_paths[i];
      const pxr::UsdPrim proxy_prim = stage->GetPrimAtPath(pxr::SdfPath(proxy_path));
      if (!proxy_prim || !prim_and_ancestors_pass_purpose(proxy_prim, purpose_bits_) ||
          !prim_is_visible(proxy_prim, time_code_))
      {
        continue;
      }
      const io::usd::FaceMaterialBindings bindings = io::usd::read_face_material_bindings(
          proxy_prim, faces_num, io::usd::MtlPurpose::Preview, time_code_);
      std::string materials_key = std::to_string(bindings.mesh_level_index);
      for (const std::string &material_path : bindings.material_paths) {
        materials_key += '\n' + material_path;
      }
      const int group_index = group_by_materials.lookup_or_add_cb(materials_key, [&]() {
        groups.append({proxy_prim});
        return int(groups.size() - 1);
      });
      /* Instances that only differ in their xform animation are merged into one chunk anyway, so
       * the flags of a group combine those of all its instances. */
      InstanceGroup &group = groups[group_index];
      group.animation_flags |= xform_animation_flags_for_prim(proxy_prim);
      group.matrices.append(entry.matrices[i]);
      if (has_motion) {
        group.previous_matrices.append(
            previous_matrices.lookup_default(proxy_path, entry.matrices[i]));
        group.next_matrices.append(next_matrices.lookup_default(proxy_path, entry.matrices[i]));
      }
    }

    /* Groups can share chunks, for example a face subset with the same material, which then
     * collect the instances of every group in order. Collect the motion matrices the same way. */
    const int first_mesh_index = int(meshes_.size());
    Vector<Vector<float4x4>> chunk_previous_matrices;
    Vector<Vector<float4x4>> chunk_next_matrices;
    for (const InstanceGroup &group : groups) {
      Vector<int64_t> instance_counts;
      for (const int mesh_i : IndexRange(first_mesh_index, meshes_.size() - first_mesh_index)) {
        instance_counts.append(meshes_[mesh_i].instance_transforms.size());
      }
      extract_mesh_prim(mesh_prim, group.proxy_prim, group.matrices, "", group.animation_flags);
      if (!has_motion) {
        continue;
      }
      chunk_previous_matrices.resize(meshes_.size() - first_mesh_index);
      chunk_next_matrices.resize(meshes_.size() - first_mesh_index);
      for (const int chunk_i : chunk_previous_matrices.index_range()) {
        const int64_t count_before = chunk_i < instance_counts.size() ? instance_counts[chunk_i] :
                                                                        0;
        if (meshes_[first_mesh_index + chunk_i].instance_transforms.size() == count_before) {
          continue;
        }
        chunk_previous_matrices[chunk_i].extend(group.previous_matrices);
        chunk_next_matrices[chunk_i].extend(group.next_matrices);
      }
    }
    for (const int chunk_i : chunk_previous_matrices.index_range()) {
      set_mesh_transform_motion(meshes_[first_mesh_index + chunk_i],
                                chunk_previous_matrices[chunk_i],
                                chunk_next_matrices[chunk_i]);
    }
  }
}

void USDStageReader::extract_static_mesh(const pxr::UsdPrim &prim,
                                         const pxr::UsdPrim &material_prim,
                                         const Span<float4x4> instance_transforms,
                                         const StringRef async_update_prim_path,
                                         const uint32_t inherited_animation_flags)
{
  const std::string prim_path = prim.GetPath().GetString();
  /* Instances of one prototype mesh can bind other materials through their proxies. */
  const std::string cache_key = material_prim && material_prim != prim ?
                                    prim_path + "\n" + material_prim.GetPath().GetString() :
                                    prim_path;
  const float4x4 world = instance_transforms.is_empty() ?
                             io::usd::evaluate_world_matrix(prim, time_code_, apply_unit_scale) :
                             instance_transforms.first();
  const uint32_t animation_flags = mesh_animation_flags_for_prim(prim, skel_context_);

  /* Finish a group for the draw list: the world transform or the instances, and the owner that
   * background updates map the mesh back to. */
  auto append_group = [&](MeshData group) {
    group.transform = world;
    group.animation_flags |= inherited_animation_flags;
    if (instance_transforms.is_empty()) {
      meshes_.append(std::move(group));
      return;
    }
    group.instance_transforms = Vector<float4x4>(instance_transforms);
    group.async_update_prim_path = async_update_prim_path.is_empty() ?
                                       prim_path :
                                       std::string(async_update_prim_path);
    append_or_merge_mesh(std::move(group));
  };

  /* The geometry of a static mesh is the same on every frame, only the transforms change. */
  if (static_data_ != nullptr) {
    if (const Vector<MeshData> *cached_groups = static_data_->static_mesh(cache_key)) {
      for (const MeshData &cached_group : *cached_groups) {
        append_group(cached_group);
      }
      return;
    }
  }

  Mesh *mesh = io::usd::read_mesh_at_time(*io_reader_, prim_path, time_code_.GetValue());
  if (mesh == nullptr || mesh->faces_num == 0) {
    if (mesh != nullptr) {
      BKE_id_free(nullptr, mesh);
    }
    log_warning_once(prim_path + ":no_faces",
                     "USD Direct Viewport: mesh prim '" + prim_path +
                         "' has no renderable faces; skipping");
    return;
  }

  const io::usd::FaceMaterialBindings bindings = read_mesh_face_material_bindings(
      prim, material_prim ? material_prim : prim, *mesh, time_code_);
  Vector<MeshData> groups = convert_mesh_to_mesh_data(
      *mesh, bindings.face_indices, bindings.material_paths, prim_path);
  /* Without authored normals the geometry processor computes flat normals. */
  const bool has_authored_normals = mesh->attributes().contains("custom_normal");
  BKE_id_free(nullptr, mesh);

  Vector<MeshData> cached_groups;
  for (const int group_i : groups.index_range()) {
    MeshData &group = groups[group_i];
    if (group.indices.is_empty()) {
      continue;
    }
    if (!has_authored_normals) {
      group.normals.clear();
      group.normal_domain = MeshData().normal_domain;
    }
    group.prim_path = mesh_chunk_prim_path(
        prim_path, group.material_path, group_i, int(groups.size()));
    group.async_update_prim_path = prim_path;
    group.animation_flags = animation_flags;
    if (static_data_ != nullptr) {
      cached_groups.append(group);
    }
    append_group(std::move(group));
  }
  if (static_data_ != nullptr && !cached_groups.is_empty()) {
    static_data_->set_static_mesh(cache_key, std::move(cached_groups));
  }
}

void USDStageReader::append_or_merge_mesh(MeshData &&new_mesh)
{
  /* Instanced prototype meshes are extracted once per instance group and merged onto a single
   * `MeshData` keyed by (prim_path, material_path, async_update_prim_path), accumulating their
   * per-instance transforms. Non-instanced meshes always append. */
  if (!new_mesh.instance_transforms.is_empty()) {
    for (MeshData &existing_mesh : meshes_) {
      if (existing_mesh.prim_path == new_mesh.prim_path &&
          existing_mesh.material_path == new_mesh.material_path &&
          existing_mesh.async_update_prim_path == new_mesh.async_update_prim_path)
      {
        existing_mesh.instance_transforms.extend(new_mesh.instance_transforms.data(),
                                                 new_mesh.instance_transforms.size());
        existing_mesh.animation_flags |= new_mesh.animation_flags;
        return;
      }
    }
  }
  meshes_.append(std::move(new_mesh));
}

void USDStageReader::extract_mesh(const pxr::UsdPrim &prim,
                                  const pxr::UsdPrim &material_prim,
                                  const float4x4 &parent_transform,
                                  const Span<float4x4> instance_transforms,
                                  const StringRef async_update_prim_path,
                                  const uint32_t inherited_animation_flags)
{
  if (!prim.IsA<pxr::UsdGeomMesh>()) {
    return;
  }

  MeshData mesh_data;
  mesh_data.transform = parent_transform;
  if (!instance_transforms.is_empty()) {
    mesh_data.transform = instance_transforms.first();
    mesh_data.instance_transforms.extend(instance_transforms.data(), instance_transforms.size());
  }
  mesh_data.prim_path = prim.GetPath().GetString();
  mesh_data.async_update_prim_path = async_update_prim_path.is_empty() ?
                                         mesh_data.prim_path :
                                         std::string(async_update_prim_path);
  mesh_data.animation_flags = inherited_animation_flags |
                              mesh_animation_flags_for_prim(prim, skel_context_);

  if (io_reader_ == nullptr) {
    return;
  }

  /* A mesh whose topology is constant but whose points deform keeps its converted chunks between
   * frames: while the topology is unchanged only the points and the motion data are refreshed.
   * Meshes with animated primvars are converted every frame. */
  const bool topology_is_constant_deforming =
      (mesh_data.animation_flags &
       (USD_PRIM_ANIMATION_POINTS | USD_PRIM_ANIMATION_SKEL_DEFORMED)) != 0 &&
      (mesh_data.animation_flags & USD_PRIM_ANIMATION_TOPOLOGY) == 0;
  const bool cache_eligible = static_data_ != nullptr && instance_transforms.is_empty() &&
                              topology_is_constant_deforming;
  const bool primvars_animated = cache_eligible && (io::usd::classify_mesh_animation(prim) &
                                                    io::usd::PRIM_ANIMATION_PRIMVARS) != 0;

  Mesh *mesh = io::usd::read_mesh_at_time(*io_reader_, mesh_data.prim_path, time_code_.GetValue());
  if (mesh == nullptr || mesh->faces_num == 0) {
    if (mesh != nullptr) {
      BKE_id_free(nullptr, mesh);
    }
    log_warning_once(mesh_data.prim_path + ":no_faces",
                     "USD Direct Viewport: mesh prim '" + mesh_data.prim_path +
                         "' has no renderable faces; skipping");
    return;
  }

  const MeshMotionResult motion = evaluate_mesh_motion_data(
      prim, motion_neighborhood_, mesh->verts_num);

  if (cache_eligible && !primvars_animated) {
    if (const StageStaticData::CachedDeformingMesh *cached = static_data_->deforming_mesh(
            mesh_data.prim_path))
    {
      if (mesh_topology_matches(*cached, *mesh)) {
        const Span<float3> positions = mesh->vert_positions();
        for (const MeshData &cached_group : cached->groups) {
          MeshData group = cached_group;
          group.transform = parent_transform;
          group.positions = Vector<float3>(positions);
          apply_mesh_motion_data(motion, group);
          meshes_.append(std::move(group));
        }
        BKE_id_free(nullptr, mesh);
        return;
      }
      log_warning_once(mesh_data.prim_path + ":constant_topology_changed",
                       "USD Direct Viewport: prim '" + mesh_data.prim_path +
                           "' was classified constant-topology but its topology changed; "
                           "re-extracting (value-clip swap or upstream misclassification)");
    }
  }

  const io::usd::FaceMaterialBindings bindings = read_mesh_face_material_bindings(
      prim, material_prim ? material_prim : prim, *mesh, time_code_);
  /* Skinning and blend shapes need every point of the mesh in its original order. */
  Vector<MeshData> groups = convert_mesh_to_mesh_data(
      *mesh, bindings.face_indices, bindings.material_paths, mesh_data.prim_path, true);

  /* Without authored normals the geometry processor computes flat normals. Authored normals of a
   * mesh whose points deform would light the deformed surface with stale normals, unless they are
   * animated too. */
  const bool has_authored_normals = mesh->attributes().contains("custom_normal");
  const bool recompute_deformed_normals =
      (mesh_data.animation_flags & USD_PRIM_ANIMATION_POINTS) != 0 &&
      (mesh_data.animation_flags & USD_PRIM_ANIMATION_SKEL_DEFORMED) == 0 &&
      !usd_mesh_normals_might_be_time_varying(pxr::UsdGeomMesh(prim));
  const bool keep_normals = has_authored_normals && !recompute_deformed_normals;

  StageStaticData::CachedDeformingMesh cached_groups;
  if (cache_eligible) {
    cached_groups.face_offsets = Vector<int>(mesh->face_offsets());
    cached_groups.corner_verts = Vector<int>(mesh->corner_verts());
    cached_groups.verts_num = mesh->verts_num;
  }
  BKE_id_free(nullptr, mesh);

  for (const int group_i : groups.index_range()) {
    MeshData &group = groups[group_i];
    if (group.indices.is_empty()) {
      continue;
    }
    if (!keep_normals) {
      group.normals.clear();
      group.normal_domain = MeshData().normal_domain;
    }
    group.prim_path = mesh_chunk_prim_path(
        mesh_data.prim_path, group.material_path, group_i, int(groups.size()));
    group.async_update_prim_path = mesh_data.async_update_prim_path;
    group.animation_flags = mesh_data.animation_flags;
    group.transform = mesh_data.transform;
    group.instance_transforms = mesh_data.instance_transforms;
    apply_mesh_motion_data(motion, group);
    if (cache_eligible) {
      cached_groups.groups.append(group);
    }
    append_or_merge_mesh(std::move(group));
  }

  if (cache_eligible && !cached_groups.groups.is_empty()) {
    static_data_->set_deforming_mesh(mesh_data.prim_path, std::move(cached_groups));
  }
}

void USDStageReader::log_warning_once(const std::string &key, const std::string &message)
{
  if (!logged_warnings_.add(key)) {
    return;
  }
  CLOG_WARN(&LOG, "%s", message.c_str());
}

}  // namespace blender::draw::usd_direct

#else

namespace blender::draw::usd_direct {

void USDStageReader::clear()
{
  meshes_.clear();
  bounds_.clear();
  prim_paths_.clear();
  default_prim_path_.clear();
}

bool USDStageReader::load_stage_prim_index(const StringRef /*filepath*/)
{
  clear();
  return false;
}

bool USDStageReader::load_stage(const StringRef /*filepath*/, const StringRef /*prim_path*/)
{
  clear();
  return false;
}

void USDStageReader::extract_mesh(const void * /*prim*/,
                                  const float4x4 & /*parent_transform*/,
                                  const Span<float4x4> /*instance_transforms*/)
{
}

}  // namespace blender::draw::usd_direct

#endif
