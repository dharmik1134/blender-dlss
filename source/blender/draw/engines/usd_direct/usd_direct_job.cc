/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_direct_job.hh"

#include <limits>
#include <string>

#include "BKE_collection.hh"
#include "BKE_global.hh"
#include "BKE_main.hh"
#include "BKE_scene.hh"

#include "BLI_listbase.hh"
#include "BLI_path_utils.hh"
#include "BLI_set.hh"
#include "BLI_span.hh"
#include "BLI_string.hh"
#include "BLI_utildefines.hh"

#include "DNA_scene_types.h"
#include "DNA_windowmanager_types.h"

#include "WM_api.hh"
#include "WM_types.hh"

#include "CLG_log.h"

#include "usd_direct_source.hh"
#include "usd_direct_system.hh"
#include "usd_material_converter.hh"
#include "usd_resource_cache.hh"
#include "usd_stage_reader.hh"
#include "usd_time_mapping.hh"

#ifdef WITH_USD
#  include <pxr/usd/usd/stage.h>

#  include "usd.hh"
#endif

static CLG_LogRef LOG = {"draw.usd_direct"};

namespace blender::draw::usd_direct {

namespace {

static int prim_count_to_int(const size_t count)
{
  const size_t max_count = size_t(std::numeric_limits<int>::max());
  return count > max_count ? std::numeric_limits<int>::max() : int(count);
}

static size_t unique_prim_count(const Span<MeshData> meshes, const Span<BoundsData> bounds)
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

#ifdef WITH_USD
/* Load a source synchronously and report the result on its importer. Used without the USD Direct
 * system, where there is no job to do it. */
static void load_source_headless(Scene *scene, Collection *collection)
{
  CollectionImport *importer = collection->importer;
  bke::CollectionImportRuntime *runtime = importer->runtime;
  if (runtime == nullptr) {
    return;
  }
  auto set_status = [&](const int load_state, const size_t prims) {
    runtime->load_state = short(load_state);
    runtime->loaded_prims = prim_count_to_int(prims);
    runtime->total_prims = prim_count_to_int(prims);
  };

  const USDConversionSettings settings = conversion_settings_from_source(*scene, *collection);
  runtime->error_state = USD_DIRECT_ERROR_NONE;
  if (!settings.enabled || settings.stage_prim_path.empty()) {
    set_status(USD_DIRECT_LOAD_IDLE, 0);
    return;
  }
  set_status(USD_DIRECT_LOAD_LOADING, 0);

  pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default();
  {
    const UsdStageLease lease(settings.stage_filepath);
    if (lease.stage()) {
      time_code = usd_time_code_for_frame(
          lease.stage(),
          usd_time_mapping_config_for_importer(importer, scene->frames_per_second()),
          double(BKE_scene_ctime_get(scene)));
    }
  }
  USDStageReader reader;
  if (!reader.load_stage(
          settings.stage_filepath, settings.stage_prim_path, time_code, settings.purpose_bits))
  {
    runtime->error_state = short(reader.last_error_state());
    set_status(USD_DIRECT_LOAD_IDLE, 0);
    return;
  }
  set_status(USD_DIRECT_LOAD_LOADED,
             unique_prim_count(reader.get_meshes().as_span(), reader.get_bounds().as_span()));
}
#endif

}  // namespace

/* -------------------------------------------------------------------- */
/** \name Public API
 * \{ */

void kill_all_usd_conversion_jobs(Main *bmain)
{
  if (!bmain) {
    CLOG_ERROR(&LOG, "kill_all_usd_conversion_jobs called with null Main");
    return;
  }

  if (!USDDirectSystem::is_initialized()) {
    return;
  }

  wmWindowManager *wm = bmain->wm.first();
  if (!wm) {
    CLOG_WARN(&LOG, "No window manager available to kill jobs");
    return;
  }

  USDDirectSystem &system = USDDirectSystem::get_instance();
  system.kill_all_jobs(wm);

  CLOG_INFO(&LOG, "Killed all USD conversion jobs");
}

void handle_collection_importer_auto_update_change(Main *bmain, Collection *collection)
{
  if (bmain == nullptr || collection == nullptr || !USDDirectSystem::is_initialized()) {
    return;
  }

  USDDirectSystem &system = USDDirectSystem::get_instance();
  const USDSourceKey source{collection};
  for (Scene &scene : bmain->scenes) {
    bool shows_source = false;
    for (const USDPlacementKey &placement : usd_scene_placements(scene, nullptr)) {
      shows_source |= placement.source == source;
    }
    if (!shows_source) {
      continue;
    }
    /* Toggling auto-update does not itself start a load; a source that is not loaded registers
     * when its next conversion is scheduled. Registration is gated on the importer's auto-update
     * and display flags. */
    if (usd_source_load_state(&scene, source) == USD_DIRECT_LOAD_LOADED ||
        usd_source_load_state(&scene, source) == USD_DIRECT_LOAD_LOADING)
    {
      system.register_live_watch(&scene, source);
    }
    else {
      system.unregister_live_watch(&scene, source);
    }
  }
}

void handle_usd_scene_free(Main *bmain, Scene *scene)
{
  if (scene == nullptr || !USDDirectSystem::is_initialized()) {
    return;
  }
  USDDirectSystem &system = USDDirectSystem::get_instance();
  system.kill_jobs_for_scene(bmain != nullptr ? bmain->wm.first() : nullptr, scene);
  system.clear_scene_data(scene);
}

void handle_usd_source_reload(Main *bmain, Collection *collection)
{
  if (bmain == nullptr || collection == nullptr || collection->importer == nullptr ||
      !STREQ(collection->importer->fh_idname, "IO_FH_usd"))
  {
    return;
  }
#ifdef WITH_USD
  Scene *scene = bmain->scenes.first();
  char abs_stage_path[FILE_MAX];
  if (scene != nullptr &&
      usd_collection_importer_stage_filepath(scene, collection->importer, abs_stage_path))
  {
    cache_invalidate_stage(abs_stage_path);
  }
#endif
  collection->importer->prim_paths_stage_filepath[0] = '\0';
  handle_usd_source_change(bmain, collection);
}

void handle_usd_source_change(Main *bmain, Collection *collection)
{
  if (bmain == nullptr || collection == nullptr || collection->importer == nullptr ||
      !STREQ(collection->importer->fh_idname, "IO_FH_usd"))
  {
    return;
  }

  const USDSourceKey source{collection};
  Vector<Scene *> scenes;
  for (Scene &scene : bmain->scenes) {
    if (scene.master_collection == nullptr) {
      continue;
    }
    for (const USDPlacementKey &placement : usd_scene_placements(scene, nullptr)) {
      if (placement.source == source) {
        scenes.append(&scene);
        break;
      }
    }
  }
#ifdef WITH_USD
  /* Rebuild the prim search list and apply the default prim when the file path changed, even if
   * no scene shows the source yet. */
  Scene *path_scene = scenes.is_empty() ? bmain->scenes.first() : scenes.first();
  char abs_stage_path[FILE_MAX];
  if (path_scene != nullptr &&
      usd_collection_importer_stage_filepath(path_scene, collection->importer, abs_stage_path))
  {
    io::usd::USD_collection_importer_stage_populate(
        &collection->id, collection->importer, abs_stage_path);
  }
#endif
  if (scenes.is_empty()) {
    return;
  }

  if (!USDDirectSystem::is_initialized()) {
#ifdef WITH_USD
    load_source_headless(scenes.first(), collection);
#endif
    return;
  }

  USDDirectSystem &system = USDDirectSystem::get_instance();
  wmWindowManager *wm = bmain->wm.first();
  for (Scene *scene : scenes) {
    const USDConversionSettings settings = conversion_settings_for_source(scene, source);
    system.kill_jobs_for_source(wm, scene, source);
    if (!settings.enabled || settings.stage_prim_path.empty()) {
      system.clear_source_data(scene, source);
    }
    else if (wm != nullptr && wm->windows.first() != nullptr) {
      system.schedule_conversion(wm, scene, source, false, USDJobRequestSource::Manual);
    }
    else {
      system.request_job_for_scene(
          scene, source, false, "rna settings", USDJobRequestSource::Manual);
    }
  }
}

/** \} */

}  // namespace blender::draw::usd_direct
