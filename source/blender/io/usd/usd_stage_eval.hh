/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 *
 * Process-wide, reference counted cache of opened USD stages, and Main-free queries about a
 * stage: root prim, metadata, conversion matrix and prim index.
 */

#include "usd.hh"

#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_span.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include <cstdint>
#include <string>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdSkel/animMapper.h>
#include <pxr/usd/usdSkel/animQuery.h>
#include <pxr/usd/usdSkel/blendShapeQuery.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/usd/usdSkel/skeletonQuery.h>
#include <pxr/usd/usdSkel/skinningQuery.h>

namespace blender {
struct ImBuf;
struct Material;
struct Mesh;
}  // namespace blender

namespace blender::io::usd {

class USDStageReader;

enum class StageOpenStatus {
  Ok,
  /** The file does not exist. */
  Missing,
  /** The file exists but USD could not open it. */
  Unparsable,
};

struct StageAcquireResult {
  pxr::UsdStageRefPtr stage;
  StageOpenStatus status = StageOpenStatus::Missing;
};

/**
 * Return the shared stage for \a absolute_filepath, opening it on first use. Every successful
 * call adds one user that must be balanced with #stage_cache_release.
 */
StageAcquireResult stage_cache_acquire(StringRefNull absolute_filepath);

/** Remove one user of \a stage. The entry is dropped when the last user releases it. */
void stage_cache_release(const pxr::UsdStageRefPtr &stage);

/** Reload the cached stage for \a absolute_filepath from disk, keeping the entry. */
void stage_cache_reload(StringRefNull absolute_filepath);

/**
 * Drop the entry for \a absolute_filepath once it is unreferenced. Later acquires open a fresh
 * stage; current users keep the old one.
 */
void stage_cache_invalidate(StringRefNull absolute_filepath);

/** Drop every entry. Current users keep their stages. */
void stage_cache_clear();

enum class RootPrimSource {
  /** The requested prim path resolved to a valid prim. */
  Explicit,
  /** The stage's default prim. */
  Default,
  /** Neither of the above applied; the pseudo-root is used. */
  PseudoRoot,
  /** There is no stage. */
  None,
};

struct RootPrimResult {
  pxr::UsdPrim prim;
  RootPrimSource source = RootPrimSource::None;
};

/**
 * Resolve the prim to evaluate: \a prim_path when it names a valid prim, else the default prim,
 * else the pseudo-root.
 */
RootPrimResult find_root_prim(const pxr::UsdStageRefPtr &stage, StringRef prim_path);

enum class StageUpAxis {
  Y,
  Z,
};

struct StageMetadata {
  StageUpAxis up_axis = StageUpAxis::Y;
  double meters_per_unit = 1.0;
  double time_codes_per_second = 24.0;
  double start_time_code = 0.0;
  double end_time_code = 0.0;
  /** True when both the start and the end time code are authored. */
  bool has_authored_time_range = false;
};

StageMetadata read_stage_metadata(const pxr::UsdStageRefPtr &stage);

enum class TimeMappingMode {
  /** Scene frames map to time codes directly. */
  Frame,
  /** Scene seconds map to stage seconds, so the stage's time codes per second apply. */
  Seconds,
};

struct TimeMappingParams {
  TimeMappingMode mode = TimeMappingMode::Frame;
  double offset = 0.0;
  double speed = 1.0;
  bool use_override = false;
  double override_frame = 0.0;
};

/**
 * Time code to evaluate a stage at for \a scene_frame (including any subframe) at \a scene_fps.
 * With an override the override frame is used instead of the scene frame and offset and speed are
 * skipped. Otherwise the frame is `frame * speed + offset`. In seconds mode the result is scaled
 * by the stage's time codes per second over \a scene_fps. The result is clamped to the authored
 * time range of \a metadata, if it has one.
 */
pxr::UsdTimeCode time_code_for_frame(double scene_frame,
                                     double scene_fps,
                                     const StageMetadata &metadata,
                                     const TimeMappingParams &params);

/**
 * Matrix taking stage space to Blender space: the rotation for a Y-up stage and, when
 * \a apply_unit_scale is set, a uniform scale by the stage's meters per unit.
 */
float4x4 stage_to_blender_matrix(const pxr::UsdStageRefPtr &stage, bool apply_unit_scale);

struct PrimIndex {
  /** Every prim path below the pseudo-root, parents before their children. */
  Vector<std::string> prim_paths;
  /** Empty when the stage has no default prim. */
  std::string default_prim_path;
};

PrimIndex gather_prim_index(const pxr::UsdStageRefPtr &stage);

/** Bits of the purpose filter. Prims with the default purpose are always included. */
enum PurposeMask : uint8_t {
  PURPOSE_RENDER = 1 << 0,
  PURPOSE_PROXY = 1 << 1,
  PURPOSE_GUIDE = 1 << 2,
  PURPOSE_ALL = PURPOSE_RENDER | PURPOSE_PROXY | PURPOSE_GUIDE,
};

/**
 * Return true if \a imageable passes the purpose filter \a purposes (a #PurposeMask). Prims
 * without an authored purpose, or with the default purpose, always pass. Skeletons pass
 * regardless of purpose when \a always_include_skeletons is set.
 */
bool include_by_purpose(const pxr::UsdGeomImageable &imageable,
                        uint8_t purposes,
                        bool always_include_skeletons);

/**
 * Return true if \a imageable passes the visibility filter. Everything passes unless
 * \a visible_only is set. Prims with animated visibility pass when \a include_animated is set,
 * otherwise their visibility is read at \a time.
 */
bool include_by_visibility(const pxr::UsdGeomImageable &imageable,
                           bool visible_only,
                           bool include_animated,
                           pxr::UsdTimeCode time);

/**
 * Paths of the mesh prims below (and including) \a root, in traversal order. Inactive,
 * abstract and undefined prims, point instancer prototypes and instance prototypes (and their
 * descendants) are skipped, as are subtrees whose root fails the \a purposes (a #PurposeMask)
 * or, when \a visible_only is set, the visibility at \a time.
 */
Vector<std::string> enumerate_mesh_prims(const pxr::UsdPrim &root,
                                         pxr::UsdTimeCode time,
                                         uint8_t purposes,
                                         bool visible_only);

/**
 * Read the mesh prim at \a prim_path as a standalone mesh at \a time, without #Main. Returns
 * null if the prim is not a mesh. Faces that are degenerate or reference missing points are
 * dropped. The caller owns the result and frees it with `BKE_id_free(nullptr, mesh)`.
 *
 * Mesh readers keep mutable state and are not thread-safe: use one #USDStageReader per thread.
 */
Mesh *read_mesh_at_time(USDStageReader &reader, StringRef prim_path, double time);

struct FaceMaterialBindings {
  /** Bound material prim paths, in order of first use. */
  Vector<std::string> material_paths;
  /** Per face: an index into #material_paths, or -1 when the face has no bound material. */
  Vector<int> face_indices;
  /**
   * Index into #material_paths of the material bound to the mesh itself, or -1 if there is none.
   * Faces not covered by a face subset map to it.
   */
  int mesh_level_index = -1;
  /**
   * Per face-element subset with a bound material, in #pxr::UsdGeomSubset::GetAllGeomSubsets
   * order: the index into #material_paths of its material.
   */
  Vector<int> subset_material_indices;
  /** Per face: whether a face-element subset with a bound material covers it. */
  Vector<bool> face_in_subset;
};

/**
 * Resolve the material bound to each of the \a faces_num faces of \a mesh_prim at \a time, for
 * the material \a purpose, without creating any datablocks. Face-element GeomSubsets of any
 * family take precedence over the binding on the mesh. Works on instance proxies.
 */
FaceMaterialBindings read_face_material_bindings(const pxr::UsdPrim &mesh_prim,
                                                 int faces_num,
                                                 MtlPurpose purpose,
                                                 pxr::UsdTimeCode time);

/** Bits describing which parts of a mesh prim vary over time. */
enum PrimAnimationFlag : uint8_t {
  PRIM_ANIMATION_STATIC = 0,
  /** Any xform on the prim or an ancestor is time-varying. */
  PRIM_ANIMATION_XFORM = 1 << 0,
  PRIM_ANIMATION_POINTS = 1 << 1,
  /** Face counts or indices are time-varying, or the point count differs between samples. */
  PRIM_ANIMATION_TOPOLOGY = 1 << 2,
  PRIM_ANIMATION_PRIMVARS = 1 << 3,
  /** The visibility of the prim or an ancestor is time-varying. */
  PRIM_ANIMATION_VISIBILITY = 1 << 4,
};

/**
 * Convert \a mat to a Blender matrix by copying its elements. The result composes in the
 * opposite order to the USD row-vector product: `A * B` corresponds to USD `B * A`.
 */
float4x4 to_float4x4(const pxr::GfMatrix4d &mat);

/**
 * Local-to-world matrix of \a prim at \a time in Blender space: the composed xforms of the prim
 * and its ancestors with #stage_to_blender_matrix applied.
 */
float4x4 evaluate_world_matrix(const pxr::UsdPrim &prim,
                               pxr::UsdTimeCode time,
                               bool apply_unit_scale);

/** Return the #PrimAnimationFlag bits of the mesh prim \a mesh_prim. */
uint8_t classify_mesh_animation(const pxr::UsdPrim &mesh_prim);

/** Bits describing which inputs of a PointInstancer vary over time. */
enum PointInstancerAnimationFlag : uint8_t {
  POINT_INSTANCER_STATIC = 0,
  POINT_INSTANCER_POSITIONS = 1 << 0,
  POINT_INSTANCER_ORIENTATIONS = 1 << 1,
  POINT_INSTANCER_SCALES = 1 << 2,
  POINT_INSTANCER_PROTO_INDICES = 1 << 3,
  /** The ids or invisibleIds, which drive the instance mask, are time-varying. */
  POINT_INSTANCER_MASK = 1 << 4,
};

struct PointInstancerEvaluation {
  /** Prototype prim paths, in the order of the instancer's prototypes relationship. */
  Vector<std::string> prototype_paths;
  /**
   * Per prototype, the Blender-space world matrix of each visible instance. Empty for a
   * prototype with no visible instances or whose prim is missing.
   */
  Vector<Vector<float4x4>> instance_matrices;
  /** A #PointInstancerAnimationFlag mask. */
  uint8_t animation = POINT_INSTANCER_STATIC;
};

/**
 * Evaluate the PointInstancer \a instancer_prim at \a time. Instances hidden by invisibleIds or
 * inactive ids and instances with an out of range prototype index are dropped. Each matrix is
 * the instancer's #evaluate_world_matrix composed with the instance transform and the
 * prototype's transform relative to the instancer. A prototype that is itself an instancer is
 * returned as a path and is not expanded. The result is empty if \a instancer_prim is not a
 * PointInstancer.
 */
PointInstancerEvaluation evaluate_point_instancer(const pxr::UsdPrim &instancer_prim,
                                                  pxr::UsdTimeCode time,
                                                  bool apply_unit_scale);

/** Nesting levels of PointInstancers #flatten_point_instancer follows before it gives up. */
constexpr int MAX_POINT_INSTANCER_NESTING_DEPTH = 8;

/** A mesh prim reached through a PointInstancer, with the world matrix of each of its instances.
 */
struct InstancedMesh {
  std::string mesh_path;
  Vector<float4x4> matrices;
};

/**
 * Expand the PointInstancer \a instancer_prim to the mesh prims it instances at \a time. A
 * prototype with several meshes yields one entry per mesh, with the mesh's transform relative to
 * the prototype applied. Instancers nested in a prototype are expanded recursively, composing
 * the outer instance matrix with the inner one. An instancer that instances itself, directly or
 * not, or that nests deeper than #MAX_POINT_INSTANCER_NESTING_DEPTH, contributes nothing for the
 * offending branch, which is reported once per call. Prototypes without meshes yield nothing.
 */
Vector<InstancedMesh> flatten_point_instancer(const pxr::UsdPrim &instancer_prim,
                                              pxr::UsdTimeCode time,
                                              bool apply_unit_scale);

/** A prototype mesh of native USD instances with the world matrix of each instance. */
struct SceneGraphInstancedMesh {
  /** Path of the mesh prim in its instance prototype. */
  std::string prototype_mesh_path;
  /**
   * Path of the same mesh seen through the first instance, for example `/Instance/Mesh`. Use it
   * for material binding queries, which the prototype prim cannot answer correctly.
   */
  std::string proxy_mesh_path;
  /** Blender-space world matrix of each instance of the mesh. */
  Vector<float4x4> matrices;
  /**
   * Path of the mesh seen through each instance, parallel to #matrices. Purpose, visibility and
   * material bindings authored on an instance are only visible through its own proxy.
   */
  Vector<std::string> proxy_mesh_paths;
};

/** Nesting levels of instances #flatten_scene_graph_instances follows before it gives up. */
constexpr int MAX_SCENE_GRAPH_INSTANCE_NESTING_DEPTH = 8;

/**
 * Expand the native USD instances (instanceable prims) at or below \a root to the mesh prims of
 * their prototypes at \a time. Instances of one prototype share one entry per mesh, with a matrix
 * per instance. Instances nested in a prototype are expanded with composed matrices. Prims that
 * are not instances, including ordinary references, are not visited as instances. Instances below
 * point instancer prototypes are skipped.
 */
Vector<SceneGraphInstancedMesh> flatten_scene_graph_instances(const pxr::UsdPrim &root,
                                                              pxr::UsdTimeCode time,
                                                              bool apply_unit_scale);

/** A mesh prim bound to a skeleton, with the queries needed to skin it. */
struct SkelMeshBinding {
  pxr::UsdSkelSkeletonQuery skel_query;
  pxr::UsdSkelSkinningQuery skinning_query;
  /** Used when the skeleton has no bound animation source. */
  pxr::UsdSkelAnimQuery fallback_anim_query;
  pxr::UsdSkelAnimMapper fallback_anim_mapper;
  /** Frame-invariant blend shape tables, valid if the mesh declares blend shapes. */
  pxr::UsdSkelBlendShapeQuery blend_shape_query;
  std::vector<pxr::VtIntArray> blend_shape_point_indices;
  std::vector<pxr::VtVec3fArray> sub_shape_point_offsets;
};

/**
 * Frame-invariant UsdSkel data of a stage subtree: the populated #pxr::UsdSkelCache and the
 * resolved binding of every skinned mesh. Build it once with #build_skel_eval_context and reuse
 * it for every time code. It is read-only after construction.
 */
struct SkelEvalContext {
  pxr::UsdSkelCache skel_cache;
  Vector<SkelMeshBinding> bindings;
  /** Index into #bindings by mesh prim path. */
  Map<std::string, int> binding_index_by_path;
};

/**
 * Resolve the skeleton bindings of every SkelRoot at, below or above \a root. Several skeletons
 * may be present. A skeleton without a bound animation source falls back to the only
 * SkelAnimation below its SkelRoot whose joints match, if there is exactly one.
 */
void build_skel_eval_context(const pxr::UsdPrim &root, SkelEvalContext &r_context);

/** Return true if \a mesh_prim is bound to a skeleton and has joint influences. */
bool is_skinned_mesh(const SkelEvalContext &context, const pxr::UsdPrim &mesh_prim);

/** Return true if \a mesh_prim is bound to a skeleton and has blend shape targets. */
bool has_blend_shapes(const SkelEvalContext &context, const pxr::UsdPrim &mesh_prim);

/**
 * Skin \a rest_points (mesh local space, one per point of \a mesh_prim) with linear blend
 * skinning at \a time, without blend shapes. The result is in the mesh's local space, so it
 * composes with #evaluate_world_matrix of the mesh. Returns false and leaves \a r_points
 * untouched if the mesh is not skinned, the point count does not match the influences, or the
 * skeleton cannot be evaluated.
 */
bool evaluate_skinned_points(const SkelEvalContext &context,
                             const pxr::UsdPrim &mesh_prim,
                             pxr::UsdTimeCode time,
                             Span<float3> rest_points,
                             Vector<float3> &r_points);

/**
 * Offset \a rest_points (mesh local space) by the blend shapes of \a mesh_prim, weighted by the
 * skeleton animation at \a time. In-between shapes are honoured. The result is in the mesh's
 * local space. Returns false and leaves \a r_points untouched if the mesh has no blend shapes,
 * the point count does not match, or the weights cannot be evaluated.
 */
bool evaluate_blend_shape_points(const SkelEvalContext &context,
                                 const pxr::UsdPrim &mesh_prim,
                                 pxr::UsdTimeCode time,
                                 Span<float3> rest_points,
                                 Vector<float3> &r_points);

/**
 * Final deformed points of \a mesh_prim at \a time: blend shapes first, then skinning. A mesh
 * with blend shapes and no joint influences is only blend shaped, and a skinned mesh without blend
 * shapes is only skinned. Returns false and leaves \a r_points untouched if the mesh has neither.
 */
bool evaluate_deformed_points(const SkelEvalContext &context,
                              const pxr::UsdPrim &mesh_prim,
                              pxr::UsdTimeCode time,
                              Span<float3> rest_points,
                              Vector<float3> &r_points);

/**
 * Motion window around a frame, as offsets in time codes from the current time code. Open is the
 * (usually negative) offset of the window start, close the offset of its end. A zero-width window
 * means no motion.
 */
struct MotionShutter {
  double open = 0.0;
  double close = 0.0;

  bool is_still() const
  {
    return open == 0.0 && close == 0.0;
  }
};

/** Time codes to sample for a motion request. */
struct MotionTimeNeighborhood {
  pxr::UsdTimeCode previous = pxr::UsdTimeCode::Default();
  pxr::UsdTimeCode current = pxr::UsdTimeCode::Default();
  pxr::UsdTimeCode next = pxr::UsdTimeCode::Default();
  /** Number of distinct time codes among previous, current and next. */
  int count = 1;

  bool has_previous() const
  {
    return count >= 2 && previous != current;
  }
  bool has_next() const
  {
    return count >= 2 && next != current;
  }
};

/**
 * Sorted, ascending union of the authored time samples of the xform ops, points, velocities,
 * accelerations, topology, normals and PointInstancer attributes of \a root and its descendants,
 * plus every attribute of its skeletons, skeleton animations, blend shapes, SkelRoots and meshes
 * bound to a skeleton. Empty if nothing under \a root is animated.
 */
Vector<double> gather_authored_time_samples(const pxr::UsdPrim &root);

/**
 * Resolve the time codes around \a current for the motion window \a shutter. \a authored_samples
 * is the sorted union from #gather_authored_time_samples.
 *
 * - A still shutter or the default time code yields \a current alone.
 * - With authored samples, the window ends snap to the authored samples (the earlier end to the
 *   one at or before it, the later end to the one at or after it) and clamp to the authored range.
 * - Without authored samples the shutter offsets are used as they are.
 * - The result is ordered `previous <= current <= next`, and an end that collapses onto
 *   \a current is not counted.
 */
MotionTimeNeighborhood resolve_time_neighborhood(Span<double> authored_samples,
                                                 pxr::UsdTimeCode current,
                                                 const MotionShutter &shutter);

/** Why #evaluate_mesh_motion returned no velocities. */
enum class MeshMotionMissing {
  /** Velocities are present. */
  None,
  /** The neighbourhood has no distinct previous and next time, or a sample is not authored. */
  NoSamples,
  /** The point count or face topology differs between the neighbourhood's time codes. */
  TopologyDiffers,
};

enum class MeshMotionSource {
  None,
  /** The velocities (and accelerations, if any) attributes of the mesh. */
  Authored,
  /** Finite differences of the points at the previous and next time codes. */
  Derived,
};

struct MeshMotion {
  /** Per point, in mesh local space, in units per time code. Empty if #source is None. */
  Vector<float3> velocities;
  /** Per point, only for authored velocities with a matching authored acceleration. */
  Vector<float3> accelerations;
  MeshMotionSource source = MeshMotionSource::None;
  MeshMotionMissing missing = MeshMotionMissing::NoSamples;
};

/**
 * Motion data of \a mesh_prim for \a neighborhood. Authored velocities and accelerations at the
 * current time code are used when present and sized like the points. Otherwise velocities are
 * derived from the points at the previous and next time codes, if their topology matches the
 * current one. Otherwise there is no motion, and #MeshMotion::missing says why.
 */
MeshMotion evaluate_mesh_motion(const pxr::UsdPrim &mesh_prim,
                                const MotionTimeNeighborhood &neighborhood);

/** World matrices of a prim at the time codes of a #MotionTimeNeighborhood. */
struct TransformMotion {
  float4x4 previous;
  float4x4 current;
  float4x4 next;
  /** True when all three matrices are equal. */
  bool is_static = true;
};

/** Blender-space world matrices of \a prim around \a neighborhood. Does not read any geometry. */
TransformMotion evaluate_transform_motion(const pxr::UsdPrim &prim,
                                          const MotionTimeNeighborhood &neighborhood,
                                          bool apply_unit_scale);

struct PointInstancerMotion {
  /** Prototype prim paths, as in #PointInstancerEvaluation. */
  Vector<std::string> prototype_paths;
  /**
   * Per prototype, the world matrix of each visible instance at the previous, current and next
   * time code. A prototype whose visible instance count differs between the time codes has its
   * previous and next matrices set to the current ones.
   */
  Vector<Vector<float4x4>> previous_matrices;
  Vector<Vector<float4x4>> current_matrices;
  Vector<Vector<float4x4>> next_matrices;
  /** True when every instance has equal matrices at all three time codes. */
  bool is_static = true;
};

/** Per instance world matrices of the PointInstancer \a instancer_prim around \a neighborhood. */
PointInstancerMotion evaluate_point_instancer_motion(const pxr::UsdPrim &instancer_prim,
                                                     const MotionTimeNeighborhood &neighborhood,
                                                     bool apply_unit_scale);

/**
 * Build a Material with a UsdPreviewSurface -> Principled BSDF network from the stage-resolved
 * \a usd_material, using the importer's node builder. The material and the images it references
 * are not in any Main; the caller frees the material. Textures are loaded from plain files or,
 * for assets inside packages such as usdz, from memory. A texture that cannot be loaded is
 * reported once per asset path and leaves its input unlinked at the input's authored value.
 * Returns null when \a usd_material is invalid.
 */
Material *build_preview_material_nomain(const pxr::UsdShadeMaterial &usd_material,
                                        const USDImportParams &params);

/** As above, for the prim \a material_prim. Returns null when it is not a valid Material prim. */
Material *build_preview_material_nomain(const pxr::UsdPrim &material_prim,
                                        const USDImportParams &params);

/**
 * Resolve the texture \a asset_path, authored in \a layer, to an identifier the asset resolver
 * can open. Absolute and package-relative (`archive.usdz[inner.png]`) paths are returned as is,
 * relative paths are resolved against the directory of \a layer and other asset identifiers by
 * the asset resolver. Returns an empty string when the asset cannot be resolved.
 */
std::string resolve_texture_asset_path(const pxr::SdfAssetPath &asset_path,
                                       const pxr::SdfLayerHandle &layer);

/**
 * Load the pixels of the asset \a resolved_path through the asset resolver, so that assets inside
 * packages are read without extracting them. The caller frees the result with #IMB_freeImBuf.
 * Returns null when the asset cannot be opened or decoded.
 */
ImBuf *load_image_from_asset(const std::string &resolved_path);

}  // namespace blender::io::usd
