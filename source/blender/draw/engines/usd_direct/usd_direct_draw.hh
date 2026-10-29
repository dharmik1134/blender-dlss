/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <climits>
#include <string>

#include "BLI_function_ref.hh"
#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_span.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include "../eevee/eevee_sync.hh"
#include "../overlay/overlay_surface_provider.hh"
#include "usd_direct_source.hh"
#include "usd_geometry_processor.hh"
#include "usd_material_converter.hh"
#include "usd_resource_cache.hh"
#include "usd_stage_reader.hh"
#include "usd_time_mapping.hh"
/* `<wingdi.h>`, pulled in by USD on Windows, defines macros that clash with
 * `workbench::ePipelineType`. */
#undef OPAQUE
#undef TRANSPARENT
#include "workbench_private.hh"

namespace blender {

struct Depsgraph;
struct Scene;
struct Object;

namespace workbench {
class Instance;
struct SceneState;
struct SceneResources;
}  // namespace workbench
}  // namespace blender

namespace blender::draw::usd_direct {

struct DrawInstance {
  GeometryData *geometry = nullptr;
  GeometryCacheKey geometry_key;
  std::string async_update_prim_path;
  bool last_sampled_time_code_valid = false;
  pxr::UsdTimeCode last_sampled_time_code = pxr::UsdTimeCode::Default();
  float4x4 transform = float4x4::identity();
  Vector<float4x4> instance_transforms;
  bool has_transform_motion = false;
  float4x4 previous_transform = float4x4::identity();
  float4x4 next_transform = float4x4::identity();
  Vector<float4x4> previous_instance_transforms;
  Vector<float4x4> next_instance_transforms;
  uint32_t animation_flags = USD_PRIM_ANIMATION_STATIC;
  float3 base_color = float3(0.8f);
  float alpha = 1.0f;
  MaterialData material_data;
  MaterialData *cached_material_data = nullptr;
  MaterialCacheKey material_key;
  bool has_material_cache_reference = false;
  int material_index = 0;

  DrawInstance() = default;
  DrawInstance(const DrawInstance &other) = delete;
  DrawInstance &operator=(const DrawInstance &other) = delete;
  DrawInstance(DrawInstance &&other) noexcept = default;
  DrawInstance &operator=(DrawInstance &&other) noexcept = default;
};

struct BoundsDrawInstance {
  float3 center = float3(0.0f);
  float3 half_extent = float3(1.0f);
  float4x4 transform = float4x4::identity();
  Vector<float4x4> instance_transforms;
  std::string prim_path;
};

enum class USDPerFrameDispatchRoute {
  None,
  Sync,
  Async,
};

struct USDPerFrameDispatchStats {
  int static_skipped = 0;
  int sync_count = 0;
  int async_count = 0;
  bool skipped_unchanged_time = false;
  bool content_changed = false;
};

USDPerFrameDispatchRoute usd_per_frame_dispatch_route_for_flags(uint32_t animation_flags);
pxr::UsdTimeCode usd_geometry_cache_time_code_for_animation(uint32_t animation_flags,
                                                            pxr::UsdTimeCode time_code);
GeometryCacheKey usd_geometry_cache_key_for_mesh(StringRef stage_filepath,
                                                 StringRef blend_basepath,
                                                 StringRef prim_path_filter,
                                                 pxr::UsdTimeCode time_code,
                                                 const MeshData &mesh);
/* Blend-file base path used to resolve relative USD stage paths and to key the geometry cache.
 * Shared by the synchronous (draw) and async (system) load paths so they agree on cache keys. */
const char *blend_basepath_for_scene(const Scene *scene);

struct USDPerFrameSyncResult {
  bool sampled = false;
  bool content_changed = false;
};

/**
 * One geometry submission to outline as part of a selected collection-instance Empty. Reuses the
 * already-submitted USD Direct batch; creates no Blender datablock.
 */
struct HighlightDraw {
  /** GPU batch of the mesh. Never null in a returned highlight. */
  draw::Batch *batch = nullptr;
  /** World-space transform of one instance of the mesh. */
  float4x4 transform = float4x4::identity();
  /** Draw with the active-object outline color. */
  bool is_active = false;
};

/**
 * One selectable geometry submission for the GPU select pass. Only collection-instanced USD
 * content is selectable, and it is tagged with the owning Empty's native object select id so a
 * pick resolves to (and selects) that Empty. The background stage is never selectable.
 */
struct SelectionDraw {
  draw::Batch *batch = nullptr;
  float4x4 transform = float4x4::identity();
  uint32_t select_id = 0;
};

struct StageRecord {
  Vector<DrawInstance> draw_instances;
  Vector<BoundsDrawInstance> bounds_instances;
  GeometryCacheKey stage_key;
  USDTimeMappingConfig time_mapping;
  USDStageTimeMetadata stage_time_metadata;
  /** Source and owner this record shows. */
  USDPlacementKey placement;
  float4x4 collection_instance_transform = float4x4::identity();
  bool stage_time_metadata_valid = false;
  bool is_collection_instance = false;
  int purpose_bits = 0;
  int draw_mode = 0;
  bool dirty = true;
  bool logged_failure = false;
  int last_frame = INT_MIN;
  bool last_time_code_valid = false;
  pxr::UsdTimeCode last_time_code = pxr::UsdTimeCode::Default();
  USDPerFrameDispatchStats last_dispatch_stats;
};

class USDDirectDraw : public workbench::SurfaceProvider,
                      public eevee::SurfaceProvider,
                      public overlay::SurfaceProvider {
 private:
  struct SceneCache {
    Vector<StageRecord> stage_records;
  };

  USDStageReader stage_reader_;
  USDGeometryProcessor geometry_processor_;
  Map<Scene *, SceneCache> scene_caches_;
  Map<Scene *, uint64_t> scene_revisions_;

 public:
  USDDirectDraw() = default;
  virtual ~USDDirectDraw();

  /**
   * Drop the draw instances of \a async_update_prim_path that are no longer in
   * \a live_prim_paths. Only the records of \a source whose mapped time is \a time_code are
   * touched.
   */
  bool remove_stale_async_geometry_for_scene(Scene *scene,
                                             StringRef async_update_prim_path,
                                             Span<std::string> live_prim_paths,
                                             const USDSourceKey &source,
                                             pxr::UsdTimeCode time_code);

  /** Drop all cached geometry for one scene (e.g. on disable or stage change). */
  void clear_scene(Scene *scene);

  /** Drop the records of one source in a scene; other sources keep theirs. */
  void clear_source(Scene *scene, const USDSourceKey &source);

  /**
   * Adopt one converted mesh into every placement record of a Collection source, each at its own
   * placement transform. Records are created for placements that do not have one yet.
   * \a material_key may be null for geometry without a cached material. With \a replace the mesh
   * supersedes the geometry already held for its prim; placements already showing it at
   * \a time_code keep theirs.
   */
  bool adopt_mesh_for_source(Scene *scene,
                             const USDSourceKey &source,
                             const GeometryCacheKey &key,
                             const MeshData &mesh,
                             FunctionRef<GeometryData *()> create_fn,
                             const MaterialCacheKey *material_key,
                             FunctionRef<MaterialData()> create_material_fn,
                             int current_frame,
                             pxr::UsdTimeCode time_code,
                             bool replace = false);
  /** Bounds counterpart of #adopt_mesh_for_source. */
  bool set_bounds_for_source(Scene *scene,
                             const USDSourceKey &source,
                             Span<BoundsData> bounds,
                             int current_frame);
  void set_stage_time_metadata_for_source(Scene *scene,
                                          const USDSourceKey &source,
                                          const USDStageTimeMetadata &metadata);
  /** Rebuild the prim search list and apply the default prim on the importer of a Collection
   * source. */
  void set_prim_index_for_source(const USDSourceKey &source, StringRef stage_filepath);

  /** Drop all cached geometry for every scene (shutdown). */
  void clear();

  bool has_scene_cache(Scene *scene) const;

  /**
   * Selectable draws for \a scene: every instance of every collection-instance record whose
   * owning Empty is selectable, tagged with that Empty's select id. Background stage records are
   * skipped. \a depsgraph (may be null) provides the evaluated view-layer base flags.
   */
  Vector<SelectionDraw> selection_draws_for_scene(const Scene *scene,
                                                  const Depsgraph *depsgraph) const;

  /**
   * Highlight draws for \a scene: every instance of every collection-instance record whose
   * owning Empty is selected, flagged active when the Empty is \a active_object (evaluated or
   * original). \a depsgraph (may be null) provides the evaluated view-layer base flags.
   */
  Vector<HighlightDraw> collection_instance_highlights_for_scene(
      const Scene *scene, const Depsgraph *depsgraph, const Object *active_object) const;

  void update_for_frame(Scene *scene, int frame);

  uint64_t content_revision_for_scene(const Scene *scene) const override;
  bool prepare_scene_for_draw(Scene *scene) override;
  bool prefer_single_sample_for_scene(const Scene *scene) const override;

  void sync_and_draw(draw::Manager &manager,
                     draw::View &view,
                     workbench::SceneState &scene_state,
                     workbench::SceneResources &scene_resources,
                     workbench::Instance &instance) override;
  void sync_and_draw(draw::Manager &manager, eevee::Instance &instance) override;

  void sync_depth_prepass(draw::Manager &manager,
                          const Scene *scene,
                          draw::PassMain::Sub &depth_ps) override;
  void sync_selection_prepass(draw::Manager &manager,
                              const Scene *scene,
                              overlay::SurfaceSelectionContext &selection_context) override;
  void sync_selection_highlight(draw::Manager &manager,
                                const Scene *scene,
                                overlay::SurfaceHighlightContext &highlight_context) override;
  void sync_bounds(draw::Manager &manager,
                   const Scene *scene,
                   overlay::ExternalBoundsContext &bounds_context) override;

 private:
  /** The record of \a placement, created when missing. Null when nothing should draw. */
  StageRecord *collection_instance_stage_record_for_placement(Scene *scene,
                                                              SceneCache &cache,
                                                              const USDPlacementKey &placement);
  void sync_collection_instance_records_for_scene(Scene *scene);
  /** The records of a Collection source in \a scene, created for placements without one. */
  Vector<StageRecord *> ensure_source_records(Scene *scene, const USDSourceKey &source);
  /** Fill an empty placement record from a loaded record of the same source, without a load. */
  bool populate_record_from_sibling(Scene *scene, SceneCache &cache, StageRecord &record);
  bool reload_stage_data(Scene *scene, StageRecord &record);
  bool load_stage_reader_for_frame(Scene *scene,
                                   StageRecord &record,
                                   pxr::UsdTimeCode time_code,
                                   int frame,
                                   const char *operation);
  USDPerFrameDispatchStats resample_animated_for_frame(Scene *scene,
                                                       StageRecord &record,
                                                       pxr::UsdTimeCode time_code,
                                                       int frame);
  bool resample_sync_animated_prims_for_frame(Scene *scene,
                                              StageRecord &record,
                                              Span<DrawInstance *> draw_instances,
                                              pxr::UsdTimeCode time_code,
                                              int frame);
  USDPerFrameSyncResult resample_sync_animated_prim_for_frame(Scene *scene,
                                                              StageRecord &record,
                                                              DrawInstance &draw_inst,
                                                              const MeshData &mesh,
                                                              pxr::UsdTimeCode time_code,
                                                              int frame);
  USDPerFrameSyncResult resample_xform_animated_prim_for_frame(DrawInstance &draw_inst,
                                                               const StageRecord &record,
                                                               const MeshData &mesh);
  USDPerFrameSyncResult resample_points_animated_prim_for_frame(Scene *scene,
                                                                StageRecord &record,
                                                                DrawInstance &draw_inst,
                                                                const GeometryCacheKey &key,
                                                                const MeshData &mesh,
                                                                pxr::UsdTimeCode time_code,
                                                                int frame);
  USDPerFrameSyncResult resample_instancer_animated_prim_for_frame(DrawInstance &draw_inst,
                                                                   const StageRecord &record,
                                                                   const MeshData &mesh);
  USDPerFrameSyncResult resample_skel_animated_prim_for_frame(Scene *scene,
                                                              StageRecord &record,
                                                              DrawInstance &draw_inst,
                                                              const MeshData &mesh,
                                                              pxr::UsdTimeCode time_code,
                                                              int frame);
  bool request_async_animated_prim_for_frame(Scene *scene,
                                             StageRecord &record,
                                             DrawInstance &draw_inst,
                                             pxr::UsdTimeCode time_code,
                                             int frame);
  bool update_draw_instance_geometry_fast_path_cache(DrawInstance &draw_inst,
                                                     const GeometryCacheKey &new_key,
                                                     const MeshData &mesh,
                                                     int current_frame);
  bool add_geometry_reference(StageRecord &record,
                              const GeometryCacheKey &key,
                              FunctionRef<GeometryData *()> create_fn,
                              const float4x4 &transform,
                              MaterialData material_data,
                              int current_frame);
  bool add_geometry_reference(StageRecord &record,
                              const GeometryCacheKey &key,
                              FunctionRef<GeometryData *()> create_fn,
                              Span<float4x4> instance_transforms,
                              MaterialData material_data,
                              int current_frame);
  bool add_geometry_reference(StageRecord &record,
                              const GeometryCacheKey &key,
                              FunctionRef<GeometryData *()> create_fn,
                              const float4x4 &transform,
                              const MaterialCacheKey &material_key,
                              FunctionRef<MaterialData()> create_material_fn,
                              int current_frame);
  bool add_geometry_reference(StageRecord &record,
                              const GeometryCacheKey &key,
                              FunctionRef<GeometryData *()> create_fn,
                              Span<float4x4> instance_transforms,
                              const MaterialCacheKey &material_key,
                              FunctionRef<MaterialData()> create_material_fn,
                              int current_frame);
  void release_draw_instances_for_prim_path(StageRecord &record, StringRef prim_path);
  bool set_bounds_references(StageRecord &record, Span<BoundsData> bounds);
  void release_stage_record(StageRecord &record);
  void release_scene_cache(SceneCache &cache);
  void draw_instances(MutableSpan<DrawInstance> draw_instances,
                      draw::Manager &manager,
                      workbench::SceneResources &scene_resources,
                      workbench::Instance &instance,
                      int current_frame);
  void draw_instances_eevee(MutableSpan<DrawInstance> draw_instances,
                            draw::Manager &manager,
                            eevee::Instance &instance,
                            int current_frame);
  int source_record_count(Scene *scene, const USDSourceKey &source) const;
  void process_pending_jobs();
  void tag_scene_content_changed(Scene *scene);

 public:
  /** Test-only: return the current cache contents without loading or resampling the stage. */
  Span<DrawInstance> debug_cached_stage_instances_for_scene(Scene *scene);
  /** Test-only: the draw instances of the record of the placement owned by \a owner. */
  Span<DrawInstance> debug_cached_instances_for_owner(Scene *scene, const Object *owner);

  /** Test-only: submit just the scene resource handles for bounds/culling inspection. */
  void debug_submit_scene_resource_handles(Scene *scene,
                                           draw::Manager &manager,
                                           int current_frame);
  /** Test-only: expose whether draw-time material selection keeps a loaded normal texture. */
  bool debug_first_scene_material_uses_loaded_normal_texture(Scene *scene);
  /** Test-only: expose resource-handle grouping for non-contiguous fallback coverage. */
  static Vector<ResourceHandleRange> debug_group_resource_handles(draw::Manager &manager,
                                                                  Span<ResourceHandle> handles);
  /** Test-only: expose EEVEE motion eligibility without submitting draw passes. */
  static bool debug_draw_instance_has_eevee_motion(const DrawInstance &draw_inst);
#ifdef WITH_USD
  /** Test-only: expose scene shutter conversion for motion-neighborhood coverage. */
  static MotionShutter debug_motion_shutter_for_scene(const Scene *scene);
#endif
  /** Test-only: synchronously run the per-frame animation dispatch and expose route counts. */
  USDPerFrameDispatchStats debug_resample_animated_for_frame(Scene *scene, int frame);
  /** Test-only: number of stage records currently owned by a scene cache. */
  int debug_stage_record_count_for_scene(Scene *scene) const;
  /** Test-only: number of stage records of one source in a scene cache. */
  int debug_stage_record_count_for_source(Scene *scene, const USDSourceKey &source) const;
  /** Test-only: synchronously load every record of a source as its job would, and return the
   * first record's draw instances. */
  Span<DrawInstance> debug_reload_source(Scene *scene, const USDSourceKey &source);
  /** Test-only: make every stage record of a scene a collection instance owned by \a owner. */
  void debug_set_collection_instance_owner(Scene *scene, const Object *owner);
  /** Test-only: synchronize and load the Collection instance records of a scene. */
  void debug_sync_collection_instance_records(Scene *scene);
};

}  // namespace blender::draw::usd_direct
