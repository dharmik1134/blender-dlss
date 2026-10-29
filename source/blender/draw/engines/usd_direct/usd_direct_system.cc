/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_direct_system.hh"

#include "CLG_log.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <limits>
#include <utility>

#include "BLI_fileops.hh"
#include "BLI_listbase.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_path_utils.hh"
#include "BLI_string.hh"
#include "BLI_threads.hh"
#include "BLI_time.hh"
#include "BLI_vector.hh"

#include "BKE_collection.hh"
#include "BKE_context.hh"
#include "BKE_global.hh"
#include "BKE_main.hh"
#include "BKE_report.hh"
#include "BKE_scene.hh"

#include "DNA_cachefile_types.h"
#include "DNA_collection_types.h"
#include "DNA_scene_types.h"
#include "DNA_screen_types.h"
#include "DNA_space_types.h"
#include "DNA_windowmanager_types.h"

#include "DEG_depsgraph.hh"

#include "ED_screen.hh"

#include "MEM_guardedalloc.h"

#include "WM_api.hh"
#include "WM_types.hh"

#include "usd_direct_draw.hh"
#include "usd_direct_source.hh"
#include "usd_geometry_processor.hh"
#include "usd_material_converter.hh"
#include "usd_resource_cache.hh"
#include "usd_stage_reader.hh"

#ifdef WITH_USD
#  include <pxr/usd/sdf/path.h>
#  include <pxr/usd/usd/stage.h>
#  include <pxr/usd/usdShade/material.h>
#endif

static CLG_LogRef LOG = {"draw.usd_direct"};

namespace blender::draw::usd_direct {

USDDirectSystem *USDDirectSystem::instance_ = nullptr;
bool USDDirectSystem::initialized_ = false;

namespace {

/* blend_basepath_for_scene is shared from usd_direct_draw.hh so both load paths key the cache
 * identically. */

void add_main_notifier(const uint type, void *reference)
{
  if (G_MAIN == nullptr) {
    return;
  }
  WM_main_add_notifier(type, reference);
}

void tag_visible_regions_redraw(const bool all_regions)
{
  if (G_MAIN == nullptr) {
    return;
  }

  for (wmWindowManager &wm : G_MAIN->wm) {
    for (wmWindow &win : wm.windows) {
      bScreen *screen = WM_window_get_active_screen(&win);
      if (screen == nullptr) {
        continue;
      }

      for (ScrArea &area : screen->areabase) {
        if (!all_regions && area.spacetype != SPACE_VIEW3D) {
          continue;
        }
        for (ARegion &region : area.regionbase) {
          if (all_regions || region.regiontype == RGN_TYPE_WINDOW) {
            ED_region_tag_redraw(&region);
          }
        }
      }
    }
  }
}

void add_view3d_redraw_notifier(const bool redraw_all_regions = false)
{
  add_main_notifier(NC_SPACE | ND_SPACE_VIEW3D, nullptr);
  if (redraw_all_regions) {
    add_main_notifier(NC_WINDOW, nullptr);
  }
  tag_visible_regions_redraw(redraw_all_regions);
}

void tag_scene_viewport_resync(Scene *scene, const bool redraw_all_regions = false)
{
  if (scene == nullptr) {
    return;
  }

  DEG_id_tag_update(&scene->id, ID_RECALC_SYNC_TO_EVAL);
  add_main_notifier(NC_SCENE, scene);
  add_view3d_redraw_notifier(redraw_all_regions);
}

int current_frame_for_scene(const Scene *scene)
{
  return scene ? scene->r.cfra : 0;
}

double current_scene_frame_for_scene(const Scene *scene)
{
  return scene ? double(BKE_scene_ctime_get(scene)) : 0.0;
}

pxr::UsdTimeCode usd_time_code_for_conversion_settings(const USDConversionSettings &settings)
{
  const UsdStageLease lease(settings.stage_filepath);
  return usd_time_code_for_frame(lease.stage(), settings.time_mapping, settings.scene_frame);
}

MotionShutter motion_shutter_for_scene(const Scene *scene)
{
  if (scene == nullptr || (scene->r.mode & R_MBLUR) == 0 || scene->r.motion_blur_shutter <= 0.0f) {
    return {0.0, 0.0};
  }

  const double shutter = double(scene->r.motion_blur_shutter);
  switch (scene->r.motion_blur_position) {
    case SCE_MB_START:
      return {0.0, shutter};
    case SCE_MB_END:
      return {-shutter, 0.0};
    case SCE_MB_CENTER:
    default:
      return {-shutter * 0.5, shutter * 0.5};
  }
}

USDJobRequestSource merge_job_request_sources(const USDJobRequestSource a,
                                              const USDJobRequestSource b)
{
  return (a == USDJobRequestSource::Manual || b == USDJobRequestSource::Manual) ?
             USDJobRequestSource::Manual :
             USDJobRequestSource::AutoRefresh;
}

void append_unique_target(Vector<USDTargetPrim> &targets, const USDTargetPrim &target)
{
  if (!target.prim_path.empty() && !targets.contains(target)) {
    targets.append(target);
  }
}

USDConversionSettings conversion_settings_for_key(Scene *scene, const USDSourceKey &source)
{
  USDConversionSettings result;
  if (scene == nullptr || source.collection == nullptr) {
    return result;
  }
  result = conversion_settings_from_source(*scene, *source.collection);
  result.scene_frame = current_scene_frame_for_scene(scene);
  return result;
}

/* Query a file's on-disk modification time. Returns false if the file cannot be stat'd
 * (missing, unresolved, or asset-backed without a local path). */
bool stage_file_mtime(const std::string &stage_filepath, int64_t &r_mtime)
{
  if (stage_filepath.empty()) {
    return false;
  }
  BLI_stat_t st;
  if (BLI_stat(stage_filepath.c_str(), &st) != 0) {
    return false;
  }
  r_mtime = int64_t(st.st_mtime);
  return true;
}

int prim_count_to_int(const size_t count)
{
  const size_t max_count = size_t(std::numeric_limits<int>::max());
  return count > max_count ? std::numeric_limits<int>::max() : int(count);
}

size_t unique_prim_count(const Span<MeshData> meshes, const Span<BoundsData> bounds)
{
  Set<std::string> prim_paths;
  size_t anonymous_prims = 0;
  auto count_prim_path = [&](const std::string &prim_path) {
    if (prim_path.empty()) {
      anonymous_prims++;
    }
    else {
      prim_paths.add(prim_path);
    }
  };

  for (const MeshData &mesh : meshes) {
    count_prim_path(mesh.prim_path);
  }
  for (const BoundsData &bound : bounds) {
    count_prim_path(bound.prim_path);
  }

  return prim_paths.size() + anonymous_prims;
}

/* Status of a source lives on its Collection importer runtime. */
bke::CollectionImportRuntime *source_importer_runtime(const USDSourceKey &source)
{
  if (source.collection == nullptr || source.collection->importer == nullptr) {
    return nullptr;
  }
  return source.collection->importer->runtime;
}

void set_source_error_state(Scene *scene, const USDSourceKey &source, const int error_state)
{
  bke::CollectionImportRuntime *runtime = source_importer_runtime(source);
  if (runtime != nullptr && runtime->error_state != error_state) {
    runtime->error_state = short(error_state);
    add_main_notifier(NC_SCENE, scene);
    add_view3d_redraw_notifier();
  }
}

void set_source_load_status(Scene *scene,
                            const USDSourceKey &source,
                            const int load_state,
                            const size_t loaded_prims,
                            const size_t total_prims)
{
  bke::CollectionImportRuntime *runtime = source_importer_runtime(source);
  const int loaded = prim_count_to_int(loaded_prims);
  const int total = prim_count_to_int(total_prims);
  if (runtime != nullptr && (runtime->load_state != load_state ||
                             runtime->loaded_prims != loaded || runtime->total_prims != total))
  {
    runtime->load_state = load_state;
    runtime->loaded_prims = loaded;
    runtime->total_prims = total;
    add_main_notifier(NC_SCENE, scene);
    add_view3d_redraw_notifier();
  }
}

}  // namespace

USDDirectSystem::USDDirectSystem()
{
  provider_ = MEM_new<USDDirectDraw>("USD Direct Draw");
  processor_ = MEM_new<USDGeometryProcessor>("USD Geometry Processor");
  reader_ = MEM_new<USDStageReader>("USD Stage Reader");

  workbench::register_surface_provider(provider_);
  eevee::register_surface_provider(provider_);
  overlay::register_surface_provider(provider_);

  CLOG_INFO(&LOG, "Initialized USD Direct System (provider=%p)", static_cast<void *>(provider_));
}

USDDirectSystem::~USDDirectSystem()
{
  overlay::unregister_surface_provider(provider_);
  eevee::unregister_surface_provider(provider_);
  workbench::unregister_surface_provider(provider_);

  const auto stats = get_stats();
  CLOG_INFO(&LOG,
            "Destroyed USD Direct System (chunks processed: %zu, jobs spawned: %zu)",
            stats.chunks_processed,
            stats.jobs_spawned);

  MEM_delete(provider_);
  provider_ = nullptr;
  MEM_delete(processor_);
  processor_ = nullptr;
  MEM_delete(reader_);
  reader_ = nullptr;

  for (int *owner : job_owners_.values()) {
    MEM_delete(owner);
  }
}

USDConversionSettings conversion_settings_for_source(Scene *scene, const USDSourceKey &source)
{
  return conversion_settings_for_key(scene, source);
}

int usd_source_load_state(const Scene * /*scene*/, const USDSourceKey &source)
{
  const bke::CollectionImportRuntime *runtime = source_importer_runtime(source);
  return runtime != nullptr ? runtime->load_state : USD_DIRECT_LOAD_IDLE;
}

int usd_source_error_state(const Scene * /*scene*/, const USDSourceKey &source)
{
  const bke::CollectionImportRuntime *runtime = source_importer_runtime(source);
  return runtime != nullptr ? runtime->error_state : USD_DIRECT_ERROR_NONE;
}

USDDirectSystem &USDDirectSystem::get_instance()
{
  BLI_assert_msg(initialized_,
                 "USDDirectSystem::initialize() must be called before get_instance()");
  BLI_assert_msg(instance_ != nullptr, "USDDirectSystem instance is null after initialization");

  /* Fail-safe for release builds where assertions are disabled. */
  if (!instance_) {
    CLOG_FATAL(&LOG, "USDDirectSystem not initialized");
    abort();
  }

  return *instance_;
}

void USDDirectSystem::initialize()
{
  BLI_assert_msg(BLI_thread_is_main(),
                 "USDDirectSystem::initialize() must be called from main thread");

  if (initialized_) {
    return;
  }

  BLI_assert_msg(instance_ == nullptr, "USDDirectSystem already has an instance");

  try {
    instance_ = new USDDirectSystem();
    initialized_ = true;
  }
  catch (const std::exception &e) {
    CLOG_FATAL(&LOG, "Failed to initialize USDDirectSystem: %s", e.what());
    instance_ = nullptr;
    initialized_ = false;
    throw;
  }
}

void USDDirectSystem::shutdown(wmWindowManager *wm)
{
  BLI_assert_msg(BLI_thread_is_main(),
                 "USDDirectSystem::shutdown() must be called from main thread");

  if (!initialized_) {
    return;
  }

  if (instance_) {
    CLOG_INFO(&LOG, "Shutting down USD Direct System");
    if (wm != nullptr) {
      instance_->kill_all_jobs(wm);
    }
    else {
      BLI_assert_msg(instance_->active_job_keys_.is_empty(),
                     "USD Direct shutdown without a window manager requires no active jobs");
    }
  }

  /* Make late callbacks see an uninitialized system before provider destruction. */
  USDDirectSystem *temp = instance_;
  instance_ = nullptr;
  initialized_ = false;

  if (temp) {
    delete temp;
  }

  /* Release all process-wide USD Direct caches so they do not outlive the system (jobs are killed
   * above, so no worker can still be reading them). */
  free_process_caches();
}

void USDDirectSystem::free_process_caches()
{
  BLI_assert_msg(BLI_thread_is_main(),
                 "USDDirectSystem::free_process_caches() must be called from main thread");

  /* The geometry cache owns CPU-side mesh arrays (and GPU batches when a GPU context is active);
   * the material cache owns its converted data. Leaving either populated is reported as unfreed
   * memory at exit, particularly in `--background` runs where the depsgraph-driven load path fills
   * the caches without ever constructing the system. `geometry_cache_clear` also drops the
   * per-stage static-analysis cache; `usd_stage_cache_clear` releases cached open stages and their
   * static data in lockstep. */
  geometry_cache_clear();
  material_cache_clear();
  usd_stage_cache_clear();
}

const void *USDDirectSystem::job_owner(const USDJobKey &key)
{
  return job_owners_.lookup_or_add_cb(key, []() { return MEM_new<int>("USD Direct job owner"); });
}

void USDDirectSystem::kill_job_and_release_owner(wmWindowManager *wm, const USDJobKey &key)
{
  BLI_assert(wm != nullptr);
  if (int *const *owner = job_owners_.lookup_ptr(key)) {
    /* Killing is synchronous, so no WM job refers to the token once it is freed. */
    WM_jobs_kill_type(wm, *owner, WM_JOB_TYPE_USD_IMPORT);
    MEM_delete(*owner);
    job_owners_.remove(key);
  }
}

void USDDirectSystem::kill_all_jobs(wmWindowManager *wm)
{
  if (wm != nullptr) {
    Vector<USDJobKey> keys_to_kill;
    for (const USDJobKey &key : job_owners_.keys()) {
      keys_to_kill.append(key);
    }
    for (const USDJobKey &key : keys_to_kill) {
      kill_job_and_release_owner(wm, key);
    }
  }

  pending_job_requests_.clear();
  active_job_keys_.clear();
  active_job_settings_.clear();
  active_job_requests_.clear();
  live_watches_.clear();
  pending_dirty_scenes_.clear();
}

void USDDirectSystem::clear_all_scene_data(wmWindowManager *wm)
{
  BLI_assert_msg(BLI_thread_is_main(), "clear_all_scene_data must be called from main thread");
  kill_all_jobs(wm);
  /* The scenes are gone; no job can be killed through these tokens any more. */
  for (int *owner : job_owners_.values()) {
    MEM_delete(owner);
  }
  job_owners_.clear();
  if (provider_ != nullptr) {
    provider_->clear();
  }
}

void USDDirectSystem::remove_job_state(const USDJobKey &key)
{
  pending_job_requests_.remove(key);
  active_job_keys_.remove(key);
  active_job_settings_.remove(key);
  active_job_requests_.remove(key);
}

void USDDirectSystem::remove_scene_job_state(const Scene *scene)
{
  Set<USDJobKey> keys;
  for (const USDJobKey &key : pending_job_requests_.keys()) {
    keys.add(key);
  }
  for (const USDJobKey &key : active_job_keys_) {
    keys.add(key);
  }
  for (const USDJobKey &key : keys) {
    if (key.scene == scene) {
      remove_job_state(key);
    }
  }
}

void USDDirectSystem::kill_jobs_for_source(wmWindowManager *wm,
                                           Scene *scene,
                                           const USDSourceKey &source_key)
{
  if (scene == nullptr) {
    return;
  }

  const USDJobKey key{scene, source_key};
  if (wm != nullptr) {
    kill_job_and_release_owner(wm, key);
  }
  else if (int *owner = job_owners_.pop_default(key, nullptr)) {
    /* Without a window manager no WM job can refer to the token. */
    MEM_delete(owner);
  }

  remove_job_state(key);
  unregister_live_watch(scene, source_key);
}

void USDDirectSystem::kill_jobs_for_scene(wmWindowManager *wm, Scene *scene)
{
  if (scene == nullptr) {
    return;
  }

  Set<USDSourceKey> sources;
  for (const USDJobKey &key : pending_job_requests_.keys()) {
    if (key.scene == scene) {
      sources.add(key.source);
    }
  }
  for (const USDJobKey &key : active_job_keys_) {
    if (key.scene == scene) {
      sources.add(key.source);
    }
  }
  for (const USDJobKey &key : job_owners_.keys()) {
    if (key.scene == scene) {
      sources.add(key.source);
    }
  }
  for (const USDSourceKey &source : sources) {
    kill_jobs_for_source(wm, scene, source);
  }
}

void USDDirectSystem::clear_scene_data(Scene *scene)
{
  BLI_assert_msg(BLI_thread_is_main(), "clear_scene_data must be called from main thread");

  if (!scene) {
    CLOG_WARN(&LOG, "clear_scene_data called with null scene");
    return;
  }

  USDDirectDraw *provider = get_provider();
  if (provider) {
    /* Clear only this scene's geometry; other scenes are unaffected. */
    provider->clear_scene(scene);
    CLOG_INFO(&LOG, "Cleared USD geometry data for scene '%s'", scene->id.name + 2);
  }

  /* Clear any pending job request for this scene */
  remove_scene_job_state(scene);
  unregister_live_watches_for_scene(scene);
}

void USDDirectSystem::clear_source_data(Scene *scene, const USDSourceKey &source)
{
  BLI_assert_msg(BLI_thread_is_main(), "clear_source_data must be called from main thread");
  if (scene == nullptr) {
    return;
  }
  if (USDDirectDraw *provider = get_provider()) {
    provider->clear_source(scene, source);
  }
  set_source_error_state(scene, source, USD_DIRECT_ERROR_NONE);
  set_source_load_status(scene, source, USD_DIRECT_LOAD_IDLE, 0, 0);
  remove_job_state({scene, source});
  unregister_live_watch(scene, source);
}

void USDDirectSystem::request_job_for_scene(Scene *scene,
                                            const USDSourceKey &source_key,
                                            const bool invalidate_stage_cache,
                                            const char *reason,
                                            const USDJobRequestSource source)
{
  BLI_assert_msg(BLI_thread_is_main(), "request_job_for_scene must be called from main thread");
  BLI_assert(source_key.collection != nullptr);

  if (!scene) {
    CLOG_WARN(&LOG, "request_job_for_scene called with null scene");
    return;
  }

  const USDJobKey key{scene, source_key};
  const USDConversionSettings requested_settings = conversion_settings_for_key(scene, source_key);

  if (source == USDJobRequestSource::AutoRefresh && !requested_settings.auto_update) {
    CLOG_DEBUG(&LOG,
               "USD auto-refresh request ignored for scene '%s' because auto-update is disabled",
               scene->id.name + 2);
    return;
  }

  if (const USDConversionSettings *active_settings = active_job_settings_.lookup_ptr(key)) {
    if (*active_settings == requested_settings) {
      const PendingJobRequest *active_request = active_job_requests_.lookup_ptr(key);
      if (active_request == nullptr || active_request->targets.is_empty()) {
        pending_job_requests_.remove(key);
        CLOG_DEBUG(&LOG,
                   "USD job request ignored for scene '%s' because matching settings are already "
                   "loading",
                   scene->id.name + 2);
        return;
      }
    }

    CLOG_DEBUG(&LOG,
               "USD job request deferred for scene '%s' because a different load is already "
               "active",
               scene->id.name + 2);
  }

  if (const PendingJobRequest *pending_request = pending_job_requests_.lookup_ptr(key)) {
    const bool combined_invalidate = pending_request->invalidate_stage_cache ||
                                     invalidate_stage_cache;
    const USDJobRequestSource combined_source = merge_job_request_sources(pending_request->source,
                                                                          source);
    if (pending_request->settings == requested_settings &&
        pending_request->invalidate_stage_cache == combined_invalidate &&
        pending_request->source == combined_source && pending_request->targets.is_empty())
    {
      CLOG_DEBUG(&LOG,
                 "USD job request ignored for scene '%s' because matching settings are already "
                 "pending",
                 scene->id.name + 2);
      return;
    }
  }

  /* Mark this scene as needing a job.
   * The job will be scheduled during the next sync_and_draw call when context is available. */
  PendingJobRequest request;
  request.settings = requested_settings;
  request.invalidate_stage_cache = invalidate_stage_cache;
  request.source = source;
  if (const PendingJobRequest *pending_request = pending_job_requests_.lookup_ptr(key)) {
    request.invalidate_stage_cache |= pending_request->invalidate_stage_cache;
    request.source = merge_job_request_sources(request.source, pending_request->source);
  }
  pending_job_requests_.add_overwrite(key, request);

  CLOG_INFO(&LOG,
            "Job requested for scene '%s' by %s, will schedule in next sync",
            scene->id.name + 2,
            reason);
}

void USDDirectSystem::request_job_for_prim(Scene *scene,
                                           const USDSourceKey &source_key,
                                           const StringRef prim_path,
                                           const double time_code,
                                           const bool invalidate_stage_cache,
                                           const char *reason,
                                           const USDJobRequestSource source)
{
  BLI_assert_msg(BLI_thread_is_main(), "request_job_for_prim must be called from main thread");
  BLI_assert(source_key.collection != nullptr);

  if (!scene) {
    CLOG_WARN(&LOG, "request_job_for_prim called with null scene");
    return;
  }
  if (prim_path.is_empty()) {
    CLOG_WARN(&LOG, "request_job_for_prim called with empty prim path");
    return;
  }

  const USDJobKey key{scene, source_key};
  const USDConversionSettings requested_settings = conversion_settings_for_key(scene, source_key);
  const USDTargetPrim target{std::string(prim_path), time_code};

  if (source == USDJobRequestSource::AutoRefresh && !requested_settings.auto_update) {
    CLOG_DEBUG(&LOG,
               "USD targeted auto-refresh request ignored for scene '%s' because auto-update is "
               "disabled",
               scene->id.name + 2);
    return;
  }

  if (const PendingJobRequest *active_request = active_job_requests_.lookup_ptr(key)) {
    if (active_request->settings == requested_settings &&
        (active_request->targets.is_empty() || active_request->targets.contains(target)))
    {
      CLOG_DEBUG(&LOG,
                 "USD targeted job request ignored for scene '%s' prim '%.*s' because matching "
                 "work is already loading",
                 scene->id.name + 2,
                 int(prim_path.size()),
                 prim_path.data());
      return;
    }
    CLOG_DEBUG(&LOG,
               "USD targeted job request deferred for scene '%s' because another load is active",
               scene->id.name + 2);
  }

  PendingJobRequest request;
  request.settings = requested_settings;
  request.invalidate_stage_cache = invalidate_stage_cache;
  request.source = source;
  append_unique_target(request.targets, target);

  if (const PendingJobRequest *pending_request = pending_job_requests_.lookup_ptr(key)) {
    if (pending_request->settings == requested_settings &&
        pending_request->invalidate_stage_cache == invalidate_stage_cache &&
        pending_request->source == source &&
        (pending_request->targets.is_empty() || pending_request->targets.contains(target)))
    {
      CLOG_DEBUG(&LOG,
                 "USD targeted job request ignored for scene '%s' prim '%.*s' because matching "
                 "work is already pending",
                 scene->id.name + 2,
                 int(prim_path.size()),
                 prim_path.data());
      return;
    }

    request.invalidate_stage_cache |= pending_request->invalidate_stage_cache;
    request.source = merge_job_request_sources(request.source, pending_request->source);
    if (pending_request->settings == requested_settings && !pending_request->targets.is_empty()) {
      request.targets = pending_request->targets;
      append_unique_target(request.targets, target);
    }
    else if (pending_request->targets.is_empty()) {
      /* A pending full-scene request already covers this targeted request. */
      request.targets.clear();
    }
  }
  pending_job_requests_.add_overwrite(key, request);

  CLOG_INFO(&LOG,
            "Targeted job requested for scene '%s' prim '%.*s' by %s, will schedule in next sync",
            scene->id.name + 2,
            int(prim_path.size()),
            prim_path.data(),
            reason);
}

bool USDDirectSystem::has_active_job(Scene *scene, const USDSourceKey &source_key) const
{
  if (!scene) {
    return false;
  }

  return active_job_keys_.contains({scene, source_key});
}

void USDDirectSystem::finish_job_for_source(Scene *scene, const USDSourceKey &source_key)
{
  if (scene == nullptr) {
    return;
  }

  const USDJobKey key{scene, source_key};
  active_job_keys_.remove(key);
  active_job_settings_.remove(key);
  active_job_requests_.remove(key);
}

void USDDirectSystem::request_initial_scene_jobs(Main *bmain, wmWindowManager *wm)
{
  BLI_assert_msg(BLI_thread_is_main(),
                 "request_initial_scene_jobs must be called from main thread");

  if (bmain == nullptr) {
    return;
  }

  /* Collection sources load as one job each, however many Empties instance them. */
  for (Scene &scene : bmain->scenes) {
    if (scene.master_collection == nullptr) {
      continue;
    }
    Set<USDSourceKey> sources;
    for (const USDPlacementKey &placement : usd_scene_placements(scene, nullptr)) {
      sources.add(placement.source);
    }
    for (const USDSourceKey &source : sources) {
      const USDConversionSettings settings = conversion_settings_for_source(&scene, source);
      if (usd_source_load_state(&scene, source) == USD_DIRECT_LOAD_LOADED) {
        /* Already loaded; it still needs live tracking. */
        register_live_watch(&scene, source);
      }
      if (!settings.enabled || settings.stage_prim_path.empty() ||
          has_pending_job_request(&scene, source) || has_active_job(&scene, source))
      {
        continue;
      }
      request_job_for_scene(
          &scene, source, false, "initial scene scan", USDJobRequestSource::Manual);
    }
  }

  if (wm != nullptr && wm->windows.first() != nullptr) {
    process_pending_jobs(wm);
  }
}

bool USDDirectSystem::has_pending_job_request(Scene *scene, const USDSourceKey &source_key) const
{
  if (!scene) {
    return false;
  }

  return pending_job_requests_.contains({scene, source_key});
}

bool USDDirectSystem::pending_job_request_is_targeted(Scene *scene,
                                                      const USDSourceKey &source_key) const
{
  if (scene == nullptr) {
    return false;
  }
  const PendingJobRequest *request = pending_job_requests_.lookup_ptr({scene, source_key});
  return request != nullptr && !request->targets.is_empty();
}

Vector<std::string> USDDirectSystem::pending_job_request_prim_paths(
    Scene *scene, const USDSourceKey &source_key) const
{
  if (scene == nullptr) {
    return {};
  }
  const PendingJobRequest *request = pending_job_requests_.lookup_ptr({scene, source_key});
  if (request == nullptr) {
    return {};
  }
  Vector<std::string> prim_paths;
  for (const USDTargetPrim &target : request->targets) {
    if (!prim_paths.contains(target.prim_path)) {
      prim_paths.append(target.prim_path);
    }
  }
  return prim_paths;
}

Vector<double> USDDirectSystem::pending_job_request_time_codes(Scene *scene,
                                                               const USDSourceKey &source_key,
                                                               const StringRef prim_path) const
{
  Vector<double> time_codes;
  const PendingJobRequest *request = scene != nullptr ?
                                         pending_job_requests_.lookup_ptr({scene, source_key}) :
                                         nullptr;
  if (request != nullptr) {
    for (const USDTargetPrim &target : request->targets) {
      if (target.prim_path == prim_path) {
        time_codes.append(target.time_code);
      }
    }
  }
  return time_codes;
}

void USDDirectSystem::process_pending_jobs(wmWindowManager *wm)
{
  BLI_assert_msg(BLI_thread_is_main(), "process_pending_jobs must be called from main thread");

  if (!wm) {
    return;
  }

  /* Poll live watches on the main thread before scheduling, then classify any pending dirty state
   * into the narrowest practical cache scope, invalidate only the affected entries, and re-request
   * conversions for the affected scenes. Doing it here keeps it on the same main-thread tick that
   * owns job scheduling, so the requests queued by classification are picked up below. */
  poll_live_watches();
  process_pending_dirty_scenes();

  /* Avoid mutating pending_job_requests_ while iterating. */
  Vector<USDJobKey> keys_to_schedule;
  for (const USDJobKey &key : pending_job_requests_.keys()) {
    keys_to_schedule.append(key);
  }

  for (const USDJobKey &key : keys_to_schedule) {
    if (key.scene) {
      if (has_active_job(key.scene, key.source)) {
        continue;
      }
      const PendingJobRequest *request = pending_job_requests_.lookup_ptr(key);
      if (request == nullptr) {
        continue;
      }
      if (request->settings != conversion_settings_for_key(key.scene, key.source)) {
        CLOG_DEBUG(&LOG,
                   "USD pending job request discarded for scene '%s' because settings changed "
                   "before scheduling",
                   key.scene->id.name + 2);
        pending_job_requests_.remove(key);
        continue;
      }
      schedule_conversion(
          wm, key.scene, key.source, request->invalidate_stage_cache, request->source);
      /* schedule_conversion will remove from pending_job_requests_ */
    }
  }
}

void USDDirectSystem::register_live_watch(Scene *scene, const USDSourceKey &source_key)
{
  BLI_assert_msg(BLI_thread_is_main(), "register_live_watch must be called from main thread");

  if (scene == nullptr) {
    return;
  }

  /* Live tracking only applies to enabled auto-update stages. Any other state tears the watch
   * down so a disabled/cleared/manual stage never leaves a stale watcher behind. */
  const USDConversionSettings settings = conversion_settings_for_key(scene, source_key);
  if (!settings.enabled || !settings.auto_update || settings.stage_filepath.empty()) {
    unregister_live_watch(scene, source_key);
    return;
  }

  LiveWatchRecord record;
  record.stage_filepath = settings.stage_filepath;
  record.stage_prim_path = settings.stage_prim_path;
  record.scene_frame = settings.scene_frame;
  record.time_mapping = settings.time_mapping;
  record.purpose_bits = settings.purpose_bits;
  record.draw_mode = settings.draw_mode;
  record.mtime_valid = stage_file_mtime(record.stage_filepath, record.last_mtime);

  const USDJobKey key{scene, source_key};
  if (const LiveWatchRecord *existing = live_watches_.lookup_ptr(key)) {
    if (existing->same_identity(record)) {
      /* Same stage/prim/time identity: keep the previously observed modification time so an
       * intervening edit is not silently swallowed by a re-register. */
      return;
    }
  }

  live_watches_.add_overwrite(key, record);
  /* A fresh registration replaces any earlier dirty signal for this source; the caller is
   * responsible for the load that this registration tracks. */
  pending_dirty_scenes_.remove(key);

  CLOG_INFO(&LOG,
            "Registered USD live watch for scene '%s' on stage '%s'",
            scene->id.name + 2,
            record.stage_filepath.c_str());
}

void USDDirectSystem::unregister_live_watch(Scene *scene, const USDSourceKey &source_key)
{
  if (scene == nullptr) {
    return;
  }

  const USDJobKey key{scene, source_key};
  if (live_watches_.remove(key)) {
    CLOG_INFO(&LOG, "Unregistered USD live watch for scene '%s'", scene->id.name + 2);
  }
  pending_dirty_scenes_.remove(key);
}

void USDDirectSystem::unregister_live_watches_for_scene(Scene *scene)
{
  Vector<USDJobKey> keys;
  for (const USDJobKey &key : live_watches_.keys()) {
    if (key.scene == scene) {
      keys.append(key);
    }
  }
  for (const USDJobKey &key : pending_dirty_scenes_) {
    if (key.scene == scene) {
      keys.append(key);
    }
  }
  for (const USDJobKey &key : keys) {
    unregister_live_watch(key.scene, key.source);
  }
}

bool USDDirectSystem::has_live_watch(Scene *scene, const USDSourceKey &source_key) const
{
  return scene != nullptr && live_watches_.contains({scene, source_key});
}

int USDDirectSystem::poll_live_watches()
{
  return poll_live_watches(BLI_time_now_seconds());
}

int USDDirectSystem::poll_live_watches(const double now_seconds)
{
  BLI_assert_msg(BLI_thread_is_main(), "poll_live_watches must be called from main thread");

  /* Sources on the same file share one modification-time query per poll. */
  struct FileMtime {
    bool valid = false;
    int64_t mtime = 0;
  };
  Map<std::string, FileMtime> file_mtimes;

  int newly_dirty = 0;
  for (auto item : live_watches_.items()) {
    Scene *scene = item.key.scene;
    const USDSourceKey &source = item.key.source;
    LiveWatchRecord &record = item.value;

    const FileMtime &file_mtime = file_mtimes.lookup_or_add_cb(record.stage_filepath, [&]() {
      FileMtime result;
      result.valid = stage_file_mtime(record.stage_filepath, result.mtime);
      return result;
    });
    const int64_t current_mtime = file_mtime.mtime;
    const bool has_mtime = file_mtime.valid;
    if (!has_mtime) {
      /* The file is currently unreadable (mid-save, removed, locked, or asset-backed without a
       * local path). Remember the gap so the file reappearing is treated as a change, and hold any
       * in-flight debounced change open until the file becomes readable again so a partial write
       * is never promoted to a rebuild. Do not flag dirty on a transient disappearance. */
      record.mtime_valid = false;

      /* Track how long the file has been gone. A transient absence during a save (unlink+rename)
       * is ignored, but a sustained absence flips a previously-loaded source to a recoverable
       * missing-file state instead of leaving stale loaded reporting in place. */
      if (!record.missing_pending) {
        record.missing_pending = true;
        record.missing_observed_seconds = now_seconds;
      }
      else if (!record.missing_reported &&
               now_seconds - record.missing_observed_seconds >= live_refresh_debounce_seconds_)
      {
        record.missing_reported = true;
        set_source_error_state(scene, source, USD_DIRECT_ERROR_FILE_NOT_FOUND);
        set_source_load_status(scene, source, USD_DIRECT_LOAD_IDLE, 0, 0);
        CLOG_INFO(&LOG,
                  "USD live watch reported recoverable missing-file state for stage '%s' scene "
                  "'%s'",
                  record.stage_filepath.c_str(),
                  scene->id.name + 2);
      }
      continue;
    }

    /* File is readable again. Clear any recorded absence so a later disappearance is detected
     * fresh; the recovery rebuild is driven by the change-detection below. */
    record.missing_pending = false;
    record.missing_reported = false;

    const bool changed = !record.mtime_valid || current_mtime != record.last_mtime;
    record.last_mtime = current_mtime;
    record.mtime_valid = true;

    if (changed) {
      /* (Re)start the debounce window. While edits keep landing, the window keeps moving forward
       * so a burst of rapid writes coalesces into a single promotion below. */
      record.change_pending = true;
      record.change_observed_seconds = now_seconds;
      CLOG_INFO(&LOG,
                "USD live watch detected change on stage '%s' for scene '%s' (debouncing)",
                record.stage_filepath.c_str(),
                scene->id.name + 2);
    }

    if (!record.change_pending) {
      continue;
    }

    /* Promote only once the file has been stable and readable for the debounce window. A negative
     * elapsed (clock moved backwards) is treated as still within the window. */
    const double elapsed = now_seconds - record.change_observed_seconds;
    if (elapsed < live_refresh_debounce_seconds_) {
      continue;
    }

    record.change_pending = false;
    if (pending_dirty_scenes_.add(item.key)) {
      newly_dirty++;
      CLOG_INFO(&LOG,
                "USD live watch promoted change on stage '%s' for scene '%s' after debounce",
                record.stage_filepath.c_str(),
                scene->id.name + 2);
    }
  }
  return newly_dirty;
}

bool USDDirectSystem::has_pending_dirty_scene(Scene *scene, const USDSourceKey &source_key) const
{
  return scene != nullptr && pending_dirty_scenes_.contains({scene, source_key});
}

Vector<USDJobKey> USDDirectSystem::take_pending_dirty_scenes()
{
  BLI_assert_msg(BLI_thread_is_main(),
                 "take_pending_dirty_scenes must be called from main thread");

  Vector<USDJobKey> keys;
  for (const USDJobKey &key : pending_dirty_scenes_) {
    keys.append(key);
  }
  pending_dirty_scenes_.clear();
  return keys;
}

DirtyScope USDDirectSystem::invalidate_dirty_scene(Scene *scene, const USDSourceKey &source_key)
{
  BLI_assert_msg(BLI_thread_is_main(), "invalidate_dirty_scene must be called from main thread");

  DirtyScope scope;
  if (scene == nullptr) {
    return scope;
  }

  const USDConversionSettings settings = conversion_settings_for_key(scene, source_key);
  if (settings.stage_filepath.empty()) {
    return scope;
  }

  /* The live-watch poll only knows the stage file changed; it cannot localize to a prim, material,
   * or time sample, so the notice is non-localized and the classifier widens to stage scope. */
  DirtyNotice notice;
  notice.absolute_stage_filepath = settings.stage_filepath;
  notice.prim_path_filter = settings.stage_prim_path;
  notice.localized = false;

  scope = classify_dirty_notice(notice);

  /* The composed stage changed on disk; drop (and reload) the cached open stage so the rescheduled
   * conversion re-reads fresh data instead of the in-memory copy held across frames. */
  usd_stage_invalidate(scope.absolute_stage_filepath);

  if (scope.affects_geometry_cache()) {
    const int removed = geometry_cache_invalidate_scope(scope);
    CLOG_INFO(&LOG,
              "Invalidated %d USD geometry cache entries for scene '%s' stage '%s' in dirty scope",
              removed,
              scene->id.name + 2,
              scope.absolute_stage_filepath.c_str());
  }

  if (scope.affects_material_cache()) {
    if (scope.localized && !scope.material_path.empty()) {
      material_cache_invalidate_material(scope.absolute_stage_filepath, scope.material_path);
    }
    else {
      /* Non-localized or whole-stage material change: invalidate all unreferenced material entries
       * for this stage. */
      material_cache_invalidate_stage(scope.absolute_stage_filepath);
    }
  }

  return scope;
}

int USDDirectSystem::process_pending_dirty_scenes()
{
  BLI_assert_msg(BLI_thread_is_main(),
                 "process_pending_dirty_scenes must be called from main thread");

  Vector<USDJobKey> dirty_keys = take_pending_dirty_scenes();

  /* Release each dirty source's own draw references first so its now-stale cache entries become
   * unreferenced and can actually be dropped by the scope invalidation below. Without this the
   * source's still-referenced entries would survive and the rescheduled job would reuse them
   * (cache hit on stale geometry). Every dirty source is released before any scope is invalidated
   * so sources sharing a stage do not keep each other's entries alive. Other sources keep their
   * references, so their shared entries are preserved. */
  if (USDDirectDraw *provider = get_provider()) {
    for (const USDJobKey &key : dirty_keys) {
      if (key.scene != nullptr) {
        provider->clear_source(key.scene, key.source);
      }
    }
  }

  int processed = 0;
  for (const USDJobKey &key : dirty_keys) {
    if (key.scene == nullptr) {
      continue;
    }

    invalidate_dirty_scene(key.scene, key.source);

    /* Re-request an auto-refresh conversion of the source so its draw output is rebuilt. This
     * inherits the auto-update gate via the AutoRefresh source and only rebuilds entries dropped
     * above; other sources and scenes are untouched. */
    request_job_for_scene(key.scene,
                          key.source,
                          /*invalidate_stage_cache=*/false,
                          "live dirty refresh",
                          USDJobRequestSource::AutoRefresh);
    processed++;
  }
  return processed;
}

bool USDDirectSystem::is_initialized()
{
  return initialized_;
}

/* -------------------------------------------------------------------- */
/** \name Background Conversion Job
 * \{ */

namespace {

/** Upper bound on chunks adopted in one update tick, which otherwise drains the whole queue. */
constexpr int CHUNK_DRAIN_ABSOLUTE_MAX = 100000;

/**
 * Worker-published CPU data; adoption creates GPU batches on the main thread.
 */
struct UsdConvertChunk {
  enum class Type {
    PrimIndex,
    Bounds,
    Mesh,
    TargetPrimResult,
  };

  Type type = Type::Mesh;
  MeshData mesh;
  Vector<BoundsData> bounds;
  Vector<std::string> prim_paths;
  USDStageTimeMetadata stage_time_metadata;
  std::string target_prim_path;
  /* The time code the chunk was sampled at. */
  pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default();
};

/**
 * State shared between the worker and main-thread job callbacks.
 */
struct UsdConvertJob {
  USDDirectSystem *system = nullptr;
  Scene *scene = nullptr;
  USDSourceKey source;

  ThreadQueue *ready_queue = nullptr;

  USDConversionSettings settings;

#ifdef WITH_USD
  pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default();
  /* Main-thread-owned stage reference for material lookups during chunk adoption. */
  UsdStageLease material_stage;
#endif

  /* Progress tracking (atomic for thread-safe access from workers) */
  std::atomic<size_t> total_prims = 0;
  std::atomic<size_t> processed_prims = 0;
  std::atomic<int> error_state = USD_DIRECT_ERROR_NONE;
  std::atomic<bool> cancelled = false;

  /* wmWindowManager for notifications (MAIN THREAD ONLY) */
  wmWindowManager *wm = nullptr;

  Vector<USDTargetPrim> targets;
};

bool job_system_is_live(const UsdConvertJob *job)
{
  if (job == nullptr || job->system == nullptr || !USDDirectSystem::is_initialized()) {
    return false;
  }

  return job->system == &USDDirectSystem::get_instance();
}

bool job_was_cancelled_or_partial(const UsdConvertJob *job)
{
  if (job == nullptr) {
    return true;
  }

  if (job->cancelled.load(std::memory_order_relaxed)) {
    return true;
  }

  const size_t processed = job->processed_prims.load(std::memory_order_relaxed);
  const size_t total = job->total_prims.load(std::memory_order_relaxed);
  return total > 0 && processed < total;
}

bool job_is_targeted(const UsdConvertJob *job)
{
  return job != nullptr && !job->targets.is_empty();
}

bool publish_prim_index_chunk(UsdConvertJob *job, const wmJobWorkerStatus *worker_status)
{
  if (job == nullptr || (worker_status != nullptr && worker_status->stop)) {
    return false;
  }

  USDStageReader *reader = job->system->get_reader();
  if (reader == nullptr) {
    return false;
  }

  if (!reader->load_stage_prim_index(job->settings.stage_filepath)) {
    CLOG_WARN(
        &LOG, "Failed to build USD prim index for: %s", job->settings.stage_filepath.c_str());
    return false;
  }

  if (job->settings.stage_prim_path.empty() && !reader->get_default_prim_path().empty()) {
    job->settings.stage_prim_path = reader->get_default_prim_path();
  }

  if (worker_status != nullptr && worker_status->stop) {
    return false;
  }

  UsdConvertChunk *chunk = new UsdConvertChunk();
  chunk->type = UsdConvertChunk::Type::PrimIndex;
  chunk->stage_time_metadata = reader->stage_time_metadata();

  BLI_thread_queue_push(job->ready_queue, chunk, BLI_THREAD_QUEUE_WORK_PRIORITY_NORMAL);
  CLOG_INFO(&LOG,
            "Published USD prim index with %lld paths",
            static_cast<long long>(reader->get_prim_paths().size()));
  return true;
}

bool publish_loaded_stage_chunks(UsdConvertJob *job,
                                 wmJobWorkerStatus *worker_status,
                                 const pxr::UsdTimeCode time_code,
                                 const StringRef target_prim_path = "")
{
  if (job == nullptr || job->system == nullptr ||
      (worker_status != nullptr && worker_status->stop))
  {
    return false;
  }

  USDStageReader *reader = job->system->get_reader();
  if (reader == nullptr) {
    return false;
  }

  const bool targeted = !target_prim_path.is_empty();
  /* Mutable so the publish loop can move each mesh into its chunk instead of copying the
   * position/normal/UV/index arrays. The reader's `meshes_` is cleared on the next
   * `load_stage`, so leaving entries moved-from is safe. */
  Vector<MeshData> &meshes = reader->get_meshes_for_move();
  const Vector<BoundsData> &bounds = reader->get_bounds();
  const USDStageTimeMetadata stage_time_metadata = reader->stage_time_metadata();
  const size_t total = unique_prim_count(meshes.as_span(),
                                         targeted ? Span<BoundsData>() : bounds.as_span());
  const size_t previous_total = job->total_prims.load(std::memory_order_relaxed);
  job->total_prims.store(previous_total + total, std::memory_order_relaxed);

  if (total == 0) {
    if (targeted) {
      UsdConvertChunk *chunk = new UsdConvertChunk();
      chunk->type = UsdConvertChunk::Type::TargetPrimResult;
      chunk->target_prim_path = std::string(target_prim_path.data(), target_prim_path.size());
      chunk->stage_time_metadata = stage_time_metadata;
      chunk->time_code = time_code;
      BLI_thread_queue_push(job->ready_queue, chunk, BLI_THREAD_QUEUE_WORK_PRIORITY_NORMAL);
    }
    else {
      CLOG_INFO(&LOG, "No meshes or point bounds found in USD stage");
    }
    return true;
  }

  CLOG_INFO(&LOG,
            "Found %zu meshes and %zu bounds across %zu prims to convert%s",
            size_t(meshes.size()),
            targeted ? size_t(0) : size_t(bounds.size()),
            total,
            targeted ? " in targeted subtree" : "");

  Set<std::string> processed_prim_paths;
  auto update_progress_for_prim_path = [&](const std::string &prim_path) {
    const bool count_prim = prim_path.empty() || processed_prim_paths.add(prim_path);
    if (!count_prim) {
      return;
    }
    const size_t processed = job->processed_prims.fetch_add(1, std::memory_order_relaxed) + 1;
    const size_t current_total = job->total_prims.load(std::memory_order_relaxed);
    worker_status->progress = current_total == 0 ?
                                  1.0f :
                                  std::min(float(processed) / float(current_total), 1.0f);
  };

  if (!targeted && !bounds.is_empty()) {
    UsdConvertChunk *chunk = new UsdConvertChunk();
    chunk->type = UsdConvertChunk::Type::Bounds;
    chunk->bounds = bounds;
    chunk->stage_time_metadata = stage_time_metadata;
    chunk->time_code = time_code;

    BLI_thread_queue_push(job->ready_queue, chunk, BLI_THREAD_QUEUE_WORK_PRIORITY_NORMAL);
    for (const BoundsData &bound : bounds) {
      update_progress_for_prim_path(bound.prim_path);
    }
    worker_status->do_update = true;
  }

  Vector<std::string> published_mesh_paths;
  size_t published = 0;
  for (MeshData &mesh : meshes) {
    if (worker_status->stop) {
      job->cancelled.store(true, std::memory_order_relaxed);
      CLOG_INFO(&LOG, "Job cancelled by user after publishing %zu/%zu prims", published, total);
      break;
    }

    /* Read the fields the bookkeeping below needs *before* moving the mesh, since the moved-from
     * `mesh` is left in an unspecified state. */
    const std::string prim_path = mesh.prim_path;

    UsdConvertChunk *chunk = new UsdConvertChunk();
    chunk->type = UsdConvertChunk::Type::Mesh;
    chunk->mesh = std::move(mesh);
    chunk->stage_time_metadata = stage_time_metadata;
    chunk->time_code = time_code;

    BLI_thread_queue_push(job->ready_queue, chunk, BLI_THREAD_QUEUE_WORK_PRIORITY_NORMAL);
    published++;

    if (targeted) {
      published_mesh_paths.append(prim_path);
    }
    update_progress_for_prim_path(prim_path);
    worker_status->do_update = true;
  }

  if (targeted) {
    UsdConvertChunk *chunk = new UsdConvertChunk();
    chunk->type = UsdConvertChunk::Type::TargetPrimResult;
    chunk->target_prim_path = std::string(target_prim_path.data(), target_prim_path.size());
    chunk->prim_paths = std::move(published_mesh_paths);
    chunk->stage_time_metadata = stage_time_metadata;
    chunk->time_code = time_code;
    BLI_thread_queue_push(job->ready_queue, chunk, BLI_THREAD_QUEUE_WORK_PRIORITY_NORMAL);
    worker_status->do_update = true;
  }

  CLOG_INFO(&LOG, "USD conversion job published %zu mesh chunks for adoption", published);
  return true;
}

/**
 * Adopt a streamed chunk into the provider for the given scene.
 * MAIN THREAD ONLY: acquires shared GPU geometry and stores a scene reference,
 * preserving the prim's transform and base color.
 */
void adopt_chunk_to_provider(UsdConvertChunk *chunk, UsdConvertJob *job)
{
  if (chunk == nullptr || job == nullptr || job->system == nullptr || job->scene == nullptr) {
    return;
  }

  USDDirectDraw *provider = job->system->get_provider();
  USDGeometryProcessor *processor = job->system->get_processor();
  if (provider == nullptr || processor == nullptr) {
    return;
  }

  const MeshData &mesh = chunk->mesh;
  const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
      job->settings.stage_filepath,
      blend_basepath_for_scene(job->scene),
      job->settings.stage_prim_path,
      chunk->time_code,
      mesh);
  provider->set_stage_time_metadata_for_source(
      job->scene, job->source, chunk->stage_time_metadata);
  auto create_geometry = [&]() { return processor->process_mesh(mesh); };
  auto no_material = []() { return MaterialData(); };
  const int current_frame = current_frame_for_scene(job->scene);
#ifdef WITH_USD
  pxr::UsdPrim material;
  if (job->settings.draw_mode == USD_DIRECT_DRAW_MATERIAL &&
      get_material_for_mesh(mesh, job->material_stage.stage(), material))
  {
    const MaterialCacheKey material_key(
        job->settings.stage_filepath, blend_basepath_for_scene(job->scene), mesh.material_path);
    auto create_material = [&, material]() {
      USDMaterialConverter converter;
      return converter.convert(material);
    };
    if (provider->adopt_mesh_for_source(job->scene,
                                        job->source,
                                        key,
                                        mesh,
                                        create_geometry,
                                        &material_key,
                                        create_material,
                                        current_frame,
                                        chunk->time_code,
                                        job_is_targeted(job)))
    {
      job->system->increment_chunks_processed();
    }
    return;
  }
#endif
  if (provider->adopt_mesh_for_source(job->scene,
                                      job->source,
                                      key,
                                      mesh,
                                      create_geometry,
                                      nullptr,
                                      no_material,
                                      current_frame,
                                      chunk->time_code,
                                      job_is_targeted(job)))
  {
    job->system->increment_chunks_processed();
  }
}

void adopt_target_prim_result_chunk(UsdConvertChunk *chunk, UsdConvertJob *job)
{
  if (chunk == nullptr || job == nullptr || job->system == nullptr || job->scene == nullptr) {
    return;
  }

  USDDirectDraw *provider = job->system->get_provider();
  if (provider == nullptr) {
    return;
  }

  if (provider->remove_stale_async_geometry_for_scene(job->scene,
                                                      chunk->target_prim_path,
                                                      chunk->prim_paths.as_span(),
                                                      job->source,
                                                      chunk->time_code))
  {
    job->system->increment_chunks_processed();
  }
}

void adopt_prim_index_chunk(UsdConvertChunk *chunk, UsdConvertJob *job)
{
  if (chunk == nullptr || job == nullptr || job->scene == nullptr) {
    return;
  }

  if (USDDirectDraw *provider = job->system->get_provider()) {
    provider->set_prim_index_for_source(job->source, job->settings.stage_filepath);
  }
}

void adopt_bounds_chunk_to_provider(UsdConvertChunk *chunk, UsdConvertJob *job)
{
  if (chunk == nullptr || job == nullptr || job->system == nullptr || job->scene == nullptr) {
    return;
  }

  USDDirectDraw *provider = job->system->get_provider();
  if (provider == nullptr) {
    return;
  }

  provider->set_stage_time_metadata_for_source(
      job->scene, job->source, chunk->stage_time_metadata);
  if (provider->set_bounds_for_source(
          job->scene, job->source, chunk->bounds.as_span(), current_frame_for_scene(job->scene)))
  {
    job->system->increment_chunks_processed();
  }
}

/**
 * Worker thread callback (startjob).
 * Loads the stage and publishes one CPU-side chunk per mesh for the main thread
 * to upload to the GPU and adopt.
 */
void usd_convert_startjob(void *customdata, wmJobWorkerStatus *worker_status)
{
  UsdConvertJob *job = static_cast<UsdConvertJob *>(customdata);
  if (job == nullptr || job->system == nullptr) {
    return;
  }

  CLOG_INFO(&LOG, "Starting USD conversion job for: %s", job->settings.stage_filepath.c_str());

  /* Early exit if disabled */
  if (!job->settings.enabled) {
    CLOG_INFO(&LOG, "Job disabled, skipping conversion");
    return;
  }

  USDStageReader *reader = job->system->get_reader();
  const bool targeted = job_is_targeted(job);
  if (!targeted && publish_prim_index_chunk(job, worker_status)) {
    worker_status->do_update = true;
  }
  if (worker_status->stop) {
    job->cancelled.store(true, std::memory_order_relaxed);
    CLOG_INFO(&LOG, "Job cancelled after USD prim index build");
    return;
  }

  if (reader == nullptr) {
    job->cancelled.store(true, std::memory_order_relaxed);
    CLOG_WARN(&LOG, "USD stage reader unavailable during conversion");
    return;
  }

  const MotionShutter shutter = motion_shutter_for_scene(job->scene);
  if (targeted) {
    /* Each target samples at the mapped time of the placement that requested it. */
    job->error_state.store(USD_DIRECT_ERROR_NONE, std::memory_order_relaxed);
    for (const USDTargetPrim &target : job->targets) {
      const std::string &target_prim_path = target.prim_path;
      const pxr::UsdTimeCode time_code(target.time_code);
      if (worker_status->stop) {
        job->cancelled.store(true, std::memory_order_relaxed);
        CLOG_INFO(
            &LOG, "Targeted USD job cancelled before loading '%s'", target_prim_path.c_str());
        return;
      }

      const MotionTimeNeighborhood motion_neighborhood =
          shutter.is_still() ?
              MotionTimeNeighborhood() :
              reader->resolve_time_neighborhood_for_stage(
                  job->settings.stage_filepath, time_code, shutter, target_prim_path);
      if (!reader->load_stage(job->settings.stage_filepath,
                              target_prim_path,
                              time_code,
                              job->settings.purpose_bits,
                              motion_neighborhood,
                              /*build_prim_index=*/false))
      {
        job->error_state.store(reader->last_error_state(), std::memory_order_relaxed);
        CLOG_WARN(&LOG,
                  "Failed to load targeted USD prim '%s' from stage '%s'",
                  target_prim_path.c_str(),
                  job->settings.stage_filepath.c_str());
        continue;
      }

      publish_loaded_stage_chunks(job, worker_status, time_code, target_prim_path);
    }
    return;
  }

  job->time_code = usd_time_code_for_conversion_settings(job->settings);
  const pxr::UsdTimeCode time_code = job->time_code;

  const MotionTimeNeighborhood motion_neighborhood =
      shutter.is_still() ?
          MotionTimeNeighborhood() :
          reader->resolve_time_neighborhood_for_stage(
              job->settings.stage_filepath, time_code, shutter, job->settings.stage_prim_path);
  /* The non-targeted worker already published the prim index via `publish_prim_index_chunk`
   * (`load_stage_prim_index`); it never reads `get_prim_paths()` after this `load_stage`, so the
   * full-tree prim-index walk inside `load_stage` is skipped here. */
  if (!reader->load_stage(job->settings.stage_filepath,
                          job->settings.stage_prim_path,
                          time_code,
                          job->settings.purpose_bits,
                          motion_neighborhood,
                          /*build_prim_index=*/false))
  {
    job->error_state.store(reader->last_error_state(), std::memory_order_relaxed);
    const std::string error_msg = "Failed to load USD stage: " + job->settings.stage_filepath;
    CLOG_ERROR(&LOG, "%s", error_msg.c_str());
    BKE_reportf(worker_status->reports, RPT_ERROR, "USD Direct: %s", error_msg.c_str());
    return;
  }

  if (worker_status->stop) {
    job->cancelled.store(true, std::memory_order_relaxed);
    CLOG_INFO(&LOG, "Job cancelled after USD stage load");
    return;
  }

  job->error_state.store(USD_DIRECT_ERROR_NONE, std::memory_order_relaxed);
  publish_loaded_stage_chunks(job, worker_status, time_code);
}

/**
 * Main thread callback (update).
 * Drains chunks from queue and adopts them into provider.
 */
void usd_convert_update(void *customdata)
{
  UsdConvertJob *job = static_cast<UsdConvertJob *>(customdata);

  if (!job_system_is_live(job)) {
    CLOG_WARN(&LOG, "System shutting down during update callback");
    return;
  }

  int drained = 0;

  BLI_thread_queue_nowait(job->ready_queue);

  USDDirectDraw *provider = job->system->get_provider();
  if (!provider) {
    CLOG_ERROR(&LOG, "Provider is null in update callback");
    return;
  }

  while (!BLI_thread_queue_is_empty(job->ready_queue)) {
    void *chunk_ptr = BLI_thread_queue_pop(job->ready_queue);
    if (!chunk_ptr) {
      break;
    }

    UsdConvertChunk *chunk = static_cast<UsdConvertChunk *>(chunk_ptr);

    switch (chunk->type) {
      case UsdConvertChunk::Type::PrimIndex:
        adopt_prim_index_chunk(chunk, job);
        break;
      case UsdConvertChunk::Type::Bounds:
        adopt_bounds_chunk_to_provider(chunk, job);
        break;
      case UsdConvertChunk::Type::Mesh:
        adopt_chunk_to_provider(chunk, job);
        break;
      case UsdConvertChunk::Type::TargetPrimResult:
        adopt_target_prim_result_chunk(chunk, job);
        break;
    }

    delete chunk;
    drained++;

    if (drained >= CHUNK_DRAIN_ABSOLUTE_MAX) {
      CLOG_ERROR(&LOG, "Queue drain exceeded safety limit, aborting");
      break;
    }
  }

  if (drained > 0) {
    if (!job_is_targeted(job)) {
      set_source_load_status(job->scene,
                             job->source,
                             USD_DIRECT_LOAD_LOADING,
                             job->processed_prims.load(std::memory_order_relaxed),
                             job->total_prims.load(std::memory_order_relaxed));
    }
    CLOG_INFO(&LOG, "Update callback drained %d USD chunks", drained);
    geometry_cache_evict_stale(current_frame_for_scene(job->scene));
    material_cache_evict_stale(current_frame_for_scene(job->scene));

    tag_scene_viewport_resync(job->scene);
  }
}

/**
 * Main thread callback (end).
 * Drains remaining chunks on job completion.
 */
void usd_convert_end(void *customdata)
{
  UsdConvertJob *job = static_cast<UsdConvertJob *>(customdata);

  CLOG_INFO(&LOG, "Ending USD conversion job, draining remaining chunks");

  if (!job_system_is_live(job)) {
    CLOG_WARN(&LOG, "System shutting down during end callback, skipping chunk drain");
    return;
  }

  /* Drain all remaining chunks */
  BLI_thread_queue_nowait(job->ready_queue);
  int drained = 0;

  USDDirectDraw *provider = job->system->get_provider();
  if (!provider) {
    CLOG_ERROR(&LOG, "Provider is null in end callback");
    return;
  }

  while (!BLI_thread_queue_is_empty(job->ready_queue)) {
    void *chunk_ptr = BLI_thread_queue_pop(job->ready_queue);
    if (!chunk_ptr) {
      break;
    }

    UsdConvertChunk *chunk = static_cast<UsdConvertChunk *>(chunk_ptr);

    switch (chunk->type) {
      case UsdConvertChunk::Type::PrimIndex:
        adopt_prim_index_chunk(chunk, job);
        break;
      case UsdConvertChunk::Type::Bounds:
        adopt_bounds_chunk_to_provider(chunk, job);
        break;
      case UsdConvertChunk::Type::Mesh:
        adopt_chunk_to_provider(chunk, job);
        break;
      case UsdConvertChunk::Type::TargetPrimResult:
        adopt_target_prim_result_chunk(chunk, job);
        break;
    }

    delete chunk;
    drained++;

    if (drained > 100000) {
      CLOG_ERROR(&LOG, "Queue drain exceeded safety limit (%d chunks), aborting", drained);
      break;
    }
  }

  if (drained > 0) {
    CLOG_INFO(&LOG, "End callback drained %d final USD chunks", drained);
    geometry_cache_evict_stale(current_frame_for_scene(job->scene));
    material_cache_evict_stale(current_frame_for_scene(job->scene));
  }

  const int error_state = job->error_state.load(std::memory_order_relaxed);
  const size_t processed = job->processed_prims.load(std::memory_order_relaxed);
  const size_t total = job->total_prims.load(std::memory_order_relaxed);
  const bool cancelled_or_partial = job_was_cancelled_or_partial(job);
  if (!job_is_targeted(job)) {
    set_source_error_state(job->scene, job->source, error_state);
    if (error_state != USD_DIRECT_ERROR_NONE) {
      set_source_load_status(job->scene, job->source, USD_DIRECT_LOAD_IDLE, 0, 0);
    }
    else if (cancelled_or_partial) {
      set_source_load_status(job->scene, job->source, USD_DIRECT_LOAD_IDLE, processed, total);
    }
    else {
      set_source_load_status(job->scene, job->source, USD_DIRECT_LOAD_LOADED, processed, total);
    }
  }
  tag_scene_viewport_resync(job->scene, true);
}

/**
 * Main thread callback (free).
 * Cleanup job data and queues.
 */
void usd_convert_free(void *customdata)
{
  UsdConvertJob *job = static_cast<UsdConvertJob *>(customdata);

  if (!job) {
    CLOG_ERROR(&LOG, "Free callback called with null job data");
    return;
  }

  CLOG_INFO(&LOG, "Freeing USD conversion job");

  /* Free any remaining chunks in queue (in case end callback was skipped) */
  if (job->ready_queue) {
    BLI_thread_queue_nowait(job->ready_queue);
    int leaked_chunks = 0;
    while (!BLI_thread_queue_is_empty(job->ready_queue)) {
      void *chunk_ptr = BLI_thread_queue_pop(job->ready_queue);
      if (chunk_ptr) {
        UsdConvertChunk *chunk = static_cast<UsdConvertChunk *>(chunk_ptr);
        delete chunk;
        leaked_chunks++;
      }
      /* Safety limit */
      if (leaked_chunks > 10000) {
        CLOG_ERROR(&LOG, "Too many leaked chunks (%d), stopping cleanup", leaked_chunks);
        break;
      }
    }

    if (leaked_chunks > 0) {
      CLOG_WARN(&LOG, "Freed %d leaked chunks during job cleanup", leaked_chunks);
    }

    BLI_thread_queue_free(job->ready_queue);
    job->ready_queue = nullptr;
  }

  if (job_system_is_live(job)) {
    job->system->finish_job_for_source(job->scene, job->source);
  }

  /* Free job data */
  delete job;
}

}  // namespace

/** \} */

/* -------------------------------------------------------------------- */
/** \name Job Scheduling
 * \{ */

void USDDirectSystem::schedule_conversion(wmWindowManager *wm,
                                          Scene *scene,
                                          const USDSourceKey &source_key,
                                          const bool invalidate_stage_cache,
                                          const USDJobRequestSource source)
{
  BLI_assert_msg(BLI_thread_is_main(), "schedule_conversion must be called from main thread");

  if (!scene) {
    CLOG_WARN(&LOG, "schedule_conversion called with null scene");
    return;
  }

  const USDJobKey key{scene, source_key};
  auto clear_pending_request = [&]() { pending_job_requests_.remove(key); };
  PendingJobRequest job_request;
  if (const PendingJobRequest *pending_request = pending_job_requests_.lookup_ptr(key)) {
    job_request = *pending_request;
  }
  else {
    job_request.settings = conversion_settings_for_key(scene, source_key);
    job_request.invalidate_stage_cache = invalidate_stage_cache;
    job_request.source = source;
  }
  job_request.invalidate_stage_cache |= invalidate_stage_cache;
  job_request.source = merge_job_request_sources(job_request.source, source);
  const bool targeted = !job_request.targets.is_empty();

  if (job_request.source == USDJobRequestSource::AutoRefresh && !job_request.settings.auto_update)
  {
    CLOG_DEBUG(&LOG,
               "USD auto-refresh schedule ignored for scene '%s' because auto-update is disabled",
               scene->id.name + 2);
    clear_pending_request();
    return;
  }

  if (!wm) {
    CLOG_ERROR(&LOG, "schedule_conversion called with null window manager");
    clear_pending_request();
    return;
  }

  /* Early exit if no filepath or disabled */
  if (job_request.settings.stage_filepath.empty()) {
    CLOG_WARN(
        &LOG, "USD source enabled but no stage filepath set for scene '%s'", scene->id.name + 2);
    clear_pending_request();
    return;
  }

  if (!job_request.settings.enabled) {
    CLOG_INFO(&LOG, "USD source disabled for scene '%s'", scene->id.name + 2);
    clear_pending_request();
    return;
  }

  USDConversionSettings job_settings = job_request.settings;

  kill_jobs_for_source(wm, scene, source_key);

  /* Full re-scheduled jobs start clean, for this source only. Targeted structural jobs keep the
   * source's records live and replace only matching prim records as chunks are adopted. */
  if (!targeted) {
    if (USDDirectDraw *provider = get_provider()) {
      provider->clear_source(scene, source_key);
    }
  }
  if (job_request.invalidate_stage_cache) {
    cache_invalidate_stage(job_settings.stage_filepath);
    material_cache_invalidate_stage(job_settings.stage_filepath);
    CLOG_INFO(&LOG,
              "Invalidated USD geometry and material caches for stage '%s' before rebuilding "
              "scene '%s'",
              job_settings.stage_filepath.c_str(),
              scene->id.name + 2);
  }
  if (!targeted) {
    set_source_error_state(scene, source_key, USD_DIRECT_ERROR_NONE);
    set_source_load_status(scene, source_key, USD_DIRECT_LOAD_LOADING, 0, 0);
  }

  CLOG_INFO(&LOG,
            "Scheduling %sUSD conversion for: %s",
            targeted ? "targeted " : "",
            job_settings.stage_filepath.c_str());

  UsdConvertJob *job_data = new UsdConvertJob();
  job_data->system = this;
  job_data->scene = scene;
  job_data->source = source_key;
  job_data->wm = wm;

  /* Keep cleanup simple if copying settings or opening the material stage fails. */
  job_data->ready_queue = BLI_thread_queue_init();
  if (!job_data->ready_queue) {
    CLOG_ERROR(&LOG, "Failed to create thread queue for USD conversion");
    delete job_data;
    clear_pending_request();
    return;
  }

  try {
    job_data->settings = job_settings;
    job_data->targets = job_request.targets;
#ifdef WITH_USD
    if (job_data->settings.draw_mode == USD_DIRECT_DRAW_MATERIAL) {
      job_data->material_stage = UsdStageLease(job_data->settings.stage_filepath);
    }
#endif
  }
  catch (const std::exception &e) {
    CLOG_ERROR(&LOG, "Failed to copy USD settings: %s", e.what());
    BLI_thread_queue_free(job_data->ready_queue);
    delete job_data;
    clear_pending_request();
    return;
  }

  /* Use first available window (jobs are window-scoped for UI updates) */
  wmWindow *win = wm->windows.first();
  if (!win) {
    CLOG_ERROR(&LOG, "No windows available for job scheduling");
    BLI_thread_queue_free(job_data->ready_queue);
    delete job_data;
    clear_pending_request();
    return;
  }

  /* Reuse the USD import job type. The owner token is unique per scene and source and does not
   * collide with the regular USD import operator's scene owner. */
  wmJob *wm_job = WM_jobs_get(
      wm, win, job_owner(key), "USD: Loading geometry", WM_JOB_PROGRESS, WM_JOB_TYPE_USD_IMPORT);

  if (!wm_job) {
    CLOG_ERROR(&LOG, "Failed to create WM job for USD conversion");
    BLI_thread_queue_free(job_data->ready_queue);
    delete job_data;
    clear_pending_request();
    return;
  }

  WM_jobs_customdata_set(wm_job, job_data, usd_convert_free);
  WM_jobs_timer(wm_job, 0.1, NC_SPACE | ND_SPACE_VIEW3D, NC_SPACE | ND_SPACE_VIEW3D);
  WM_jobs_callbacks(wm_job, usd_convert_startjob, nullptr, usd_convert_update, usd_convert_end);

  active_job_keys_.add(key);
  active_job_settings_.add_overwrite(key, job_data->settings);
  active_job_requests_.add_overwrite(key, job_request);
  WM_jobs_start(wm, wm_job);

  increment_jobs_spawned();

  clear_pending_request();

  /* Track the freshly opened stage for live changes. Gated to enabled auto-update stages inside
   * register_live_watch; tears down any prior watch for manual/disabled stages. The record is
   * keyed to the settings this job loaded, so a later on-disk edit re-flags the source dirty. */
  register_live_watch(scene, source_key);

  CLOG_INFO(&LOG, "USD conversion job started for scene '%s'", scene->id.name + 2);
}

/** \} */

}  // namespace blender::draw::usd_direct
