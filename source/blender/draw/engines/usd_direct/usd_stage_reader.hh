/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cstdint>
#include <string>

#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_set.hh"
#include "BLI_span.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include "usd_geometry_processor.hh"
#include "usd_resource_cache.hh"
#include "usd_time_mapping.hh"

#ifdef WITH_USD
#  include <pxr/base/gf/matrix4d.h>
#  include <pxr/usd/sdf/path.h>
#  include <pxr/usd/usd/prim.h>
#  include <pxr/usd/usd/stage.h>
#  include <pxr/usd/usd/timeCode.h>
#endif

#ifdef WITH_USD
namespace blender::io::usd {
class USDStageReader;
}
#endif

namespace blender::draw::usd_direct {

struct StageStaticData;

enum eUSDPrimAnimationFlag : uint32_t {
  USD_PRIM_ANIMATION_STATIC = 0,
  USD_PRIM_ANIMATION_XFORM = 1u << 0,
  USD_PRIM_ANIMATION_POINTS = 1u << 1,
  USD_PRIM_ANIMATION_TOPOLOGY = 1u << 2,
  USD_PRIM_ANIMATION_INSTANCER = 1u << 3,
  USD_PRIM_ANIMATION_SKEL_DEFORMED = 1u << 4,
};

struct MeshData {
  Vector<float3> positions;
  Vector<float3> normals;
  Vector<float2> uvs;
  Vector<float3> velocities;
  Vector<float3> accelerations;
  Vector<int> indices;
  Vector<int> face_counts;
  Vector<int> face_indices;
  GeometryAttributeDomain normal_domain = GeometryAttributeDomain::Point;
  GeometryAttributeDomain uv_domain = GeometryAttributeDomain::Point;
  GeometryMotionSource motion_source = GeometryMotionSource::None;
  GeometryMotionDiagnostic motion_diagnostic = GeometryMotionDiagnostic::None;
  Vector<int> material_ids;
  float4x4 transform = float4x4::identity();
  Vector<float4x4> instance_transforms;
  bool has_transform_motion = false;
  float4x4 previous_transform = float4x4::identity();
  float4x4 next_transform = float4x4::identity();
  Vector<float4x4> previous_instance_transforms;
  Vector<float4x4> next_instance_transforms;
  float3 base_color = float3(0.8f);
  std::string material_path;
  std::string prim_path;
  std::string async_update_prim_path;
  uint32_t animation_flags = USD_PRIM_ANIMATION_STATIC;
};

/** The world transforms of a mesh: one per instance, or its own transform. */
inline Span<float4x4> transforms_for_mesh(const MeshData &mesh)
{
  if (!mesh.instance_transforms.is_empty()) {
    return mesh.instance_transforms.as_span();
  }
  return Span<float4x4>(&mesh.transform, 1);
}

#ifdef WITH_USD
/** Find the Material prim bound to \a mesh on \a stage. */
inline bool get_material_for_mesh(const MeshData &mesh,
                                  const pxr::UsdStageRefPtr &stage,
                                  pxr::UsdPrim &r_material)
{
  if (!stage || mesh.material_path.empty()) {
    return false;
  }
  const pxr::UsdPrim material_prim = stage->GetPrimAtPath(pxr::SdfPath(mesh.material_path));
  if (!material_prim) {
    return false;
  }
  r_material = material_prim;
  return true;
}
#endif

struct BoundsData {
  float3 center = float3(0.0f);
  float3 half_extent = float3(1.0f);
  float4x4 transform = float4x4::identity();
  Vector<float4x4> instance_transforms;
  std::string prim_path;
};

#ifdef WITH_USD
using io::usd::MotionShutter;
using io::usd::MotionTimeNeighborhood;
#endif

class USDStageReader {
 public:
  USDStageReader() = default;
  ~USDStageReader() = default;

#ifdef WITH_USD
  /**
   * `build_prim_index` controls whether the full-tree prim-index walk
   * (`set_prim_index`, which fills `prim_paths_`/`default_prim_path_`) runs.
   * Initial load, the synchronous collection-instance load paths, and prim-index requests need it;
   * the background job worker never reads `get_prim_paths()` after `load_stage` (the published
   * index comes from `load_stage_prim_index`/`publish_prim_index_chunk`), so per-frame resample
   * jobs pass `false` to skip the redundant walk. Defaults to `true` so every other caller is
   * unchanged.
   */
  bool load_stage(const StringRef filepath,
                  const StringRef prim_path = "",
                  pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default(),
                  int purpose_bits = 1 << 0,
                  const MotionTimeNeighborhood &motion_neighborhood = {},
                  bool build_prim_index = true);
#else
  bool load_stage(const StringRef filepath, const StringRef prim_path = "");
#endif
  bool load_stage_prim_index(const StringRef filepath);

#ifdef WITH_USD
  /**
   * Gather the sorted, ascending union of authored time samples for the stage subtree rooted at
   * `prim_path` (the stage default/pseudo-root when empty). Samples come from the
   * geometry-relevant attributes that the direct enumeration path reads (mesh points/velocities/
   * accelerations/topology/normals, transform ops, and point-instancer positions/orientations/
   * scales/protoIndices), deduplicated. Returns an empty vector for a static stage with no
   * authored samples or when the stage/prim cannot be opened.
   */
  Vector<double> gather_authored_time_samples(const StringRef filepath,
                                              const StringRef prim_path = "");

  /**
   * Convenience wrapper that opens the stage, gathers authored samples, and resolves the
   * previous/current/next time codes for `current` under `shutter`. See
   * #resolve_time_neighborhood.
   */
  MotionTimeNeighborhood resolve_time_neighborhood_for_stage(const StringRef filepath,
                                                             pxr::UsdTimeCode current,
                                                             const MotionShutter &shutter,
                                                             const StringRef prim_path = "");
#endif

  const Vector<MeshData> &get_meshes() const
  {
    return meshes_;
  }

  /* Mutable access so callers can move (not copy) each mesh's vertex arrays out. The
   * vector is cleared on the next `load_stage`, so leaving entries moved-from between loads is
   * safe. */
  Vector<MeshData> &get_meshes_for_move()
  {
    return meshes_;
  }

  const Vector<BoundsData> &get_bounds() const
  {
    return bounds_;
  }

  const Vector<std::string> &get_prim_paths() const
  {
    return prim_paths_;
  }

  const std::string &get_default_prim_path() const
  {
    return default_prim_path_;
  }

  const USDStageTimeMetadata &stage_time_metadata() const
  {
    return stage_time_metadata_;
  }

  int last_error_state() const
  {
    return last_error_state_;
  }

  void clear();

 private:
  Vector<MeshData> meshes_;
  Vector<BoundsData> bounds_;
  Vector<std::string> prim_paths_;
  Set<std::string> logged_warnings_;
  std::string default_prim_path_;
  USDStageTimeMetadata stage_time_metadata_;
  int last_error_state_ = 0;

#ifdef WITH_USD
  pxr::UsdTimeCode time_code_ = pxr::UsdTimeCode::Default();
  MotionTimeNeighborhood motion_neighborhood_;
  int purpose_bits_ = 1 << 0;
  /* Per-stage static-analysis cache for the stage currently being loaded. Acquired in
   * `load_stage` from the process-wide cache keyed by the stage filepath, so it survives across
   * the fresh `USDStageReader` instances created for each frame. Null when loading without a
   * backing filepath (e.g. `sample_mesh_transforms_at_time`'s motion-sample sub-reader), which
   * then takes the full non-cached extraction path. */
  StageStaticData *static_data_ = nullptr;
  /* Reader of the stage being loaded, for the meshes read through io/usd. */
  io::usd::USDStageReader *io_reader_ = nullptr;
  /* Skel context of the stage being loaded: in the static cache or, without one, the local one. */
  const io::usd::SkelEvalContext *skel_context_ = nullptr;
  io::usd::SkelEvalContext local_skel_context_;
  /** Acquire the stage for \a filepath. Sets the error state when it cannot be opened. */
  UsdStageLease acquire_stage(const StringRef filepath);
  void set_prim_index(const pxr::UsdStageRefPtr &stage);
  void extract_bounds_recursive(const pxr::UsdPrim &prim,
                                const Span<pxr::SdfPath> point_instancer_prototype_paths);
  void extract_bounds_from_prim(const pxr::UsdPrim &prim, const float4x4 &transform);
  /** Extract the mesh prim \a prim, reading its materials through \a material_prim. With
   *  \a instance_transforms the mesh is drawn once per matrix and background updates map it back
   *  to \a async_update_prim_path. */
  void extract_mesh_prim(const pxr::UsdPrim &prim,
                         const pxr::UsdPrim &material_prim,
                         Span<float4x4> instance_transforms,
                         StringRef async_update_prim_path,
                         uint32_t inherited_animation_flags);
  /** Extract the meshes instanced by the point instancer \a prim. */
  void extract_point_instancer(const pxr::UsdPrim &prim);
  /** Extract the meshes of the native instances at or below \a root_prim. */
  void extract_scene_graph_instances(const pxr::UsdPrim &root_prim);
  void extract_mesh(const pxr::UsdPrim &prim,
                    const pxr::UsdPrim &material_prim,
                    const float4x4 &parent_transform,
                    Span<float4x4> instance_transforms,
                    StringRef async_update_prim_path,
                    uint32_t inherited_animation_flags);
  /** Append `new_mesh`, merging its per-instance transforms onto an existing record with the same
   *  (prim_path, material_path, async_update_prim_path) when it is an instanced prototype. */
  void append_or_merge_mesh(MeshData &&new_mesh);
  /** Extract the mesh prim \a prim, which is static, through io/usd. */
  void extract_static_mesh(const pxr::UsdPrim &prim,
                           const pxr::UsdPrim &material_prim,
                           Span<float4x4> instance_transforms,
                           StringRef async_update_prim_path,
                           uint32_t inherited_animation_flags);
  void log_warning_once(const std::string &key, const std::string &message);
  /** Build, or fetch from the static cache, the skel context of \a root_prim into #skel_context_.
   */
  void prepare_skel_context(const pxr::UsdPrim &root_prim);
  /** Deform the extracted meshes that io/usd reports as skinned or blend shaped. */
  void apply_skel_deformation_to_meshes(const pxr::UsdStageRefPtr &stage);
  /** Set the previous and next transforms of the meshes appended since \a first_mesh_index, which
   *  were extracted from the non-instanced mesh prim \a prim. */
  void attach_transform_motion(const pxr::UsdPrim &prim, int first_mesh_index);
  bool has_motion_neighborhood() const;
  /** Set the previous and next instance transforms of the meshes appended since
   *  \a first_mesh_index, from the per-instance matrices of their prototype meshes at the
   *  previous and next time code. */
  void attach_instance_motion(int first_mesh_index,
                              const Map<std::string, Span<float4x4>> &previous_matrices,
                              const Map<std::string, Span<float4x4>> &next_matrices);
#else
  void extract_mesh(const void *prim,
                    const float4x4 &parent_transform,
                    Span<float4x4> instance_transforms = {});
#endif
};

}  // namespace blender::draw::usd_direct
