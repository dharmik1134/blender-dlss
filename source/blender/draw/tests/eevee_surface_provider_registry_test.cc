/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "testing/testing.h"

#include "CLG_log.h"

#include "BLI_listbase.hh"
#include "BLI_string.hh"

#include "DNA_collection_types.h"
#include "DNA_scene_types.h"

#include "MEM_guardedalloc.h"

#include "engines/eevee/eevee_instance.hh"

#if defined(WITH_USD_DIRECT_VIEWPORT)
#  include "BKE_collection.hh"
#  include "BKE_global.hh"
#  include "BKE_main.hh"
#  include "BKE_object.hh"
#  include "BKE_wm_runtime.hh"

#  include "DNA_object_types.h"
#  include "DNA_windowmanager_types.h"

#  include "WM_api.hh"
#  include "WM_types.hh"

#  include "engines/usd_direct/usd_direct_draw.hh"
#  include "engines/usd_direct/usd_direct_job.hh"
#  include "engines/usd_direct/usd_direct_system.hh"
#  include "engines/usd_direct/usd_material_converter.hh"
#  include "engines/usd_direct/usd_resource_cache.hh"

#  include "usd_direct_test_utils.hh"

#  include <pxr/usd/usd/stage.h>

#  ifndef WIN32
#    include <ctime>
#    include <sys/time.h>
#  endif
#endif

#include <cstdio>
#include <type_traits>

namespace blender::draw {

namespace {

class ScopedLogging {
 public:
  ScopedLogging()
  {
    CLG_init();
  }

  ~ScopedLogging()
  {
    CLG_exit();
  }
};

class TestSurfaceProvider : public eevee::SurfaceProvider {
 public:
  void sync_and_draw(Manager & /*manager*/, eevee::Instance & /*instance*/) override {}
};

static int provider_count(Span<eevee::SurfaceProvider *> providers,
                          eevee::SurfaceProvider *provider)
{
  int count = 0;
  for (eevee::SurfaceProvider *registered_provider : providers) {
    if (registered_provider == provider) {
      count++;
    }
  }
  return count;
}

}  // namespace

TEST(eevee_surface_provider_registry, register_unregister_and_snapshot)
{
  TestSurfaceProvider provider_a;
  TestSurfaceProvider provider_b;

  eevee::unregister_surface_provider(&provider_a);
  eevee::unregister_surface_provider(&provider_b);
  eevee::unregister_surface_provider(nullptr);

  const int initial_size = eevee::surface_providers_snapshot().size();

  eevee::register_surface_provider(nullptr);
  EXPECT_EQ(eevee::surface_providers_snapshot().size(), initial_size);

  eevee::register_surface_provider(&provider_a);
  eevee::register_surface_provider(&provider_a);
  Vector<eevee::SurfaceProvider *> snapshot = eevee::surface_providers_snapshot();
  EXPECT_EQ(snapshot.size(), initial_size + 1);
  EXPECT_EQ(provider_count(snapshot, &provider_a), 1);

  eevee::register_surface_provider(&provider_b);
  snapshot = eevee::surface_providers_snapshot();
  ASSERT_EQ(snapshot.size(), initial_size + 2);
  EXPECT_EQ(snapshot[initial_size], &provider_a);
  EXPECT_EQ(snapshot[initial_size + 1], &provider_b);
  EXPECT_EQ(provider_count(snapshot, &provider_a), 1);
  EXPECT_EQ(provider_count(snapshot, &provider_b), 1);

  Vector<eevee::SurfaceProvider *> stable_snapshot = eevee::surface_providers_snapshot();
  eevee::unregister_surface_provider(&provider_a);
  snapshot = eevee::surface_providers_snapshot();
  EXPECT_EQ(snapshot.size(), initial_size + 1);
  EXPECT_EQ(provider_count(snapshot, &provider_a), 0);
  EXPECT_EQ(provider_count(snapshot, &provider_b), 1);
  EXPECT_EQ(provider_count(stable_snapshot, &provider_a), 1);

  eevee::unregister_surface_provider(&provider_a);
  snapshot = eevee::surface_providers_snapshot();
  EXPECT_EQ(snapshot.size(), initial_size + 1);
  EXPECT_EQ(provider_count(snapshot, &provider_b), 1);

  eevee::unregister_surface_provider(&provider_b);
  EXPECT_EQ(eevee::surface_providers_snapshot().size(), initial_size);
}

#if defined(WITH_USD_DIRECT_VIEWPORT)
TEST(eevee_surface_provider_registry, usd_direct_system_registers_eevee_provider)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();

  usd_direct::USDDirectDraw *provider = usd_direct::USDDirectSystem::get_instance().get_provider();
  ASSERT_NE(provider, nullptr);
  EXPECT_EQ(provider_count(eevee::surface_providers_snapshot(), provider), 1);

  usd_direct::USDDirectSystem::shutdown();
  EXPECT_EQ(provider_count(eevee::surface_providers_snapshot(), provider), 0);
}

TEST(eevee_surface_provider_registry, usd_direct_frame_change_does_not_request_background_job)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();
  usd_direct::USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  Main *bmain = BKE_main_new();
  const char *stage_path = "/tmp/usd_direct_frame_change.usd";
  Collection *collection = usd_direct::make_usd_collection_source(bmain, stage_path, "/World");
  collection->importer->flag |= IO_HANDLER_USD_AUTO_UPDATE;
  collection->importer->runtime->load_state = USD_DIRECT_LOAD_LOADED;
  collection->importer->runtime->error_state = USD_DIRECT_ERROR_NONE;
  const usd_direct::USDSourceKey source{collection};
  Scene *scene = MEM_new<Scene>(__func__);
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  scene->usd_background_collection = collection;
  scene->r.cfra = 1;
  remove(stage_path);
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateNew(stage_path);
  ASSERT_TRUE(stage);
  ASSERT_TRUE(stage->GetRootLayer()->Save());

  usd_direct::geometry_cache_clear_for_tests();
  const usd_direct::GeometryCacheKey key(
      stage_path, "", "/World", pxr::UsdTimeCode(1.0), "/World/Mesh");
  ASSERT_TRUE(
      usd_direct::adopt_test_mesh_for_source(*provider, scene, source, key, scene->r.cfra));

  scene->r.cfra = 2;
  provider->update_for_frame(scene, scene->r.cfra);
  EXPECT_FALSE(system.has_pending_job_request(scene, source));

  system.clear_scene_data(scene);
  usd_direct::geometry_cache_clear_for_tests();
  MEM_delete(scene);
  BKE_main_free(bmain);
  remove(stage_path);
  usd_direct::USDDirectSystem::shutdown();
}

TEST(eevee_surface_provider_registry, usd_direct_file_read_requests_saved_enabled_scene)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();

  Main *bmain = BKE_main_new();
  Collection *collection = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_saved_file.usd", "/World");
  Scene *scene = MEM_new<Scene>(__func__);
  STRNCPY(scene->id.name, "SCScene");
  BLI_addtail(&bmain->scenes, scene);
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  collection->importer->runtime->load_state = USD_DIRECT_LOAD_LOADED;
  collection->importer->runtime->error_state = USD_DIRECT_ERROR_NONE;
  scene->usd_background_collection = collection;
  const usd_direct::USDSourceKey source{collection};

  system.request_initial_scene_jobs(bmain, nullptr);
  EXPECT_TRUE(system.has_pending_job_request(scene, source));

  /* A saved scene recorded as loading also requests a job. */
  system.kill_jobs_for_scene(nullptr, scene);
  ASSERT_FALSE(system.has_pending_job_request(scene, source));
  collection->importer->runtime->load_state = USD_DIRECT_LOAD_LOADING;
  system.request_initial_scene_jobs(bmain, nullptr);
  EXPECT_TRUE(system.has_pending_job_request(scene, source));

  /* A disabled source is not requested. */
  system.kill_jobs_for_scene(nullptr, scene);
  collection->importer->flag |= IO_HANDLER_USD_DISPLAY_DISABLED;
  system.request_initial_scene_jobs(bmain, nullptr);
  EXPECT_FALSE(system.has_pending_job_request(scene, source));

  system.clear_scene_data(scene);
  BLI_remlink(&bmain->scenes, scene);
  MEM_delete(scene);
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

TEST(eevee_surface_provider_registry, usd_direct_scene_free_releases_scene_caches)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();
  usd_direct::USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  Main *bmain = BKE_main_new();
  Scene *scene = MEM_new<Scene>(__func__);
  Collection *collection = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_scene_free.usd", "/World");
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  scene->usd_background_collection = collection;
  collection->importer->flag |= IO_HANDLER_USD_AUTO_UPDATE;
  collection->importer->runtime->load_state = USD_DIRECT_LOAD_LOADED;
  const usd_direct::USDSourceKey source{collection};

  usd_direct::geometry_cache_clear_for_tests();
  const usd_direct::GeometryCacheKey key(
      "/tmp/usd_direct_scene_free.usd", "", "/World", pxr::UsdTimeCode(1.0), "/World/Mesh");
  ASSERT_TRUE(usd_direct::adopt_test_mesh_for_source(*provider, scene, source, key, 1));
  system.request_job_for_scene(
      scene, source, false, "test", usd_direct::USDJobRequestSource::Manual);
  system.register_live_watch(scene, source);
  ASSERT_TRUE(provider->has_scene_cache(scene));
  ASSERT_TRUE(system.has_pending_job_request(scene, source));
  ASSERT_TRUE(system.has_live_watch(scene, source));

  usd_direct::handle_usd_scene_free(bmain, scene);

  EXPECT_FALSE(provider->has_scene_cache(scene));
  EXPECT_FALSE(system.has_pending_job_request(scene, source));
  EXPECT_FALSE(system.has_live_watch(scene, source));

  usd_direct::geometry_cache_clear_for_tests();
  MEM_delete(scene);
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

/* Freeing a scene releases the job owner tokens of all its sources. */
TEST(eevee_surface_provider_registry, usd_direct_scene_free_releases_job_owner_tokens)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();

  Main *bmain = BKE_main_new();
  Scene *scene = MEM_new<Scene>(__func__);
  Collection *collection = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_owner_free.usd", "/World");
  const usd_direct::USDSourceKey source{collection};

  system.debug_job_owner(scene, source);
  ASSERT_TRUE(system.debug_has_job_owner(scene, source));

  usd_direct::handle_usd_scene_free(bmain, scene);

  EXPECT_FALSE(system.debug_has_job_owner(scene, source));

  MEM_delete(scene);
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

/* A WM job of the system with no work, so it can be found and killed without running. */
static int usd_direct_test_job_frees = 0;
static void add_unstarted_usd_job(wmWindowManager *wm, const void *owner)
{
  wmJob *wm_job = WM_jobs_get(wm, nullptr, owner, "test", eWM_JobFlag(0), WM_JOB_TYPE_USD_IMPORT);
  WM_jobs_customdata_set(wm_job, MEM_new<int>(__func__), [](void *customdata) {
    usd_direct_test_job_frees++;
    MEM_delete(static_cast<int *>(customdata));
  });
}

static bool usd_job_exists(wmWindowManager *wm, const void *owner)
{
  return WM_jobs_customdata_from_type(wm, owner, WM_JOB_TYPE_USD_IMPORT) != nullptr;
}

/* Two scenes showing one Collection have their own job; killing one leaves the other. */
TEST(eevee_surface_provider_registry, usd_direct_job_owner_is_unique_per_scene_and_source)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();

  Main *bmain = BKE_main_new();
  Collection *collection = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_job_owner.usd", "/World");
  const usd_direct::USDSourceKey source{collection};
  Scene *scene_1 = MEM_new<Scene>(__func__);
  Scene *scene_2 = MEM_new<Scene>(__func__);

  const void *owner_1 = system.debug_job_owner(scene_1, source);
  const void *owner_2 = system.debug_job_owner(scene_2, source);
  EXPECT_NE(owner_1, owner_2);
  EXPECT_EQ(system.debug_job_owner(scene_1, source), owner_1);
  /* Never the owner of the regular USD import operator. */
  EXPECT_NE(owner_1, static_cast<const void *>(scene_1));
  EXPECT_NE(owner_2, static_cast<const void *>(scene_2));

  wmWindowManager *wm = MEM_new<wmWindowManager>(__func__);
  wm->runtime = MEM_new<bke::WindowManagerRuntime>(__func__);
  usd_direct_test_job_frees = 0;
  add_unstarted_usd_job(wm, owner_1);
  add_unstarted_usd_job(wm, owner_2);
  system.request_job_for_scene(scene_1, source, false, "test");

  system.kill_jobs_for_source(wm, scene_2, source);
  EXPECT_FALSE(usd_job_exists(wm, owner_2));
  EXPECT_TRUE(usd_job_exists(wm, owner_1));
  EXPECT_TRUE(system.has_pending_job_request(scene_1, source));
  EXPECT_EQ(usd_direct_test_job_frees, 1);

  system.kill_jobs_for_source(wm, scene_1, source);
  EXPECT_FALSE(usd_job_exists(wm, owner_1));
  EXPECT_EQ(usd_direct_test_job_frees, 2);

  MEM_delete(wm->runtime);
  MEM_delete(wm);
  MEM_delete(scene_2);
  MEM_delete(scene_1);
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

/* Reading a file frees the old scenes without the per-scene hook; their state is released. */
TEST(eevee_surface_provider_registry, usd_direct_file_read_clears_all_scene_data)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();
  usd_direct::USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  Main *bmain = BKE_main_new();
  Scene *scene = MEM_new<Scene>(__func__);
  Collection *collection = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_file_read_clear.usd", "/World");
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  scene->usd_background_collection = collection;
  collection->importer->flag |= IO_HANDLER_USD_AUTO_UPDATE;
  const usd_direct::USDSourceKey source{collection};

  usd_direct::geometry_cache_clear_for_tests();
  const usd_direct::GeometryCacheKey key(
      "/tmp/usd_direct_file_read_clear.usd", "", "/World", pxr::UsdTimeCode(1.0), "/World/Mesh");
  ASSERT_TRUE(usd_direct::adopt_test_mesh_for_source(*provider, scene, source, key, 1));
  system.request_job_for_scene(scene, source, false, "test");
  system.register_live_watch(scene, source);
  ASSERT_TRUE(provider->has_scene_cache(scene));
  ASSERT_TRUE(system.has_pending_job_request(scene, source));
  ASSERT_TRUE(system.has_live_watch(scene, source));

  wmWindowManager *wm = MEM_new<wmWindowManager>(__func__);
  wm->runtime = MEM_new<bke::WindowManagerRuntime>(__func__);
  usd_direct_test_job_frees = 0;
  const void *owner = system.debug_job_owner(scene, source);
  add_unstarted_usd_job(wm, owner);

  system.clear_all_scene_data(wm);

  EXPECT_FALSE(provider->has_scene_cache(scene));
  EXPECT_FALSE(system.has_pending_job_request(scene, source));
  EXPECT_FALSE(system.has_live_watch(scene, source));
  EXPECT_FALSE(usd_job_exists(wm, owner));
  EXPECT_EQ(usd_direct_test_job_frees, 1);

  usd_direct::geometry_cache_clear_for_tests();
  MEM_delete(wm->runtime);
  MEM_delete(wm);
  MEM_delete(scene);
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

TEST(eevee_surface_provider_registry, usd_direct_scene_kill_clears_only_target_pending_request)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();

  Scene *scene_a = MEM_new<Scene>(__func__);

  Scene *scene_b = MEM_new<Scene>(__func__);

  Main *bmain = BKE_main_new();
  Collection *collection_x = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_source_x.usd", "/World");
  Collection *collection_y = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_source_y.usd", "/World");
  const usd_direct::USDSourceKey source_x{collection_x};
  const usd_direct::USDSourceKey source_y{collection_y};

  system.request_job_for_scene(scene_a, source_x, false, "test");
  system.request_job_for_scene(scene_b, source_x, false, "test");
  ASSERT_TRUE(system.has_pending_job_request(scene_a, source_x));
  ASSERT_TRUE(system.has_pending_job_request(scene_b, source_x));

  system.kill_jobs_for_scene(nullptr, scene_a);
  EXPECT_FALSE(system.has_pending_job_request(scene_a, source_x));
  EXPECT_TRUE(system.has_pending_job_request(scene_b, source_x));

  system.request_job_for_scene(scene_a, source_x, false, "test");
  ASSERT_TRUE(system.has_pending_job_request(scene_a, source_x));
  system.kill_all_jobs(nullptr);
  EXPECT_FALSE(system.has_pending_job_request(scene_a, source_x));
  EXPECT_FALSE(system.has_pending_job_request(scene_b, source_x));

  /* Sources of one scene are killed one by one, or all together with the scene. */
  const auto manual = usd_direct::USDJobRequestSource::Manual;
  system.request_job_for_scene(scene_a, source_x, false, "test", manual);
  system.request_job_for_scene(scene_a, source_y, false, "test", manual);
  system.request_job_for_scene(scene_b, source_x, false, "test", manual);

  system.kill_jobs_for_source(nullptr, scene_a, source_x);
  EXPECT_FALSE(system.has_pending_job_request(scene_a, source_x));
  EXPECT_TRUE(system.has_pending_job_request(scene_a, source_y));
  EXPECT_TRUE(system.has_pending_job_request(scene_b, source_x));

  system.kill_jobs_for_scene(nullptr, scene_a);
  EXPECT_FALSE(system.has_pending_job_request(scene_a, source_y));
  EXPECT_TRUE(system.has_pending_job_request(scene_b, source_x));

  system.clear_scene_data(scene_b);
  EXPECT_FALSE(system.has_pending_job_request(scene_b, source_x));
  MEM_delete(scene_b);
  MEM_delete(scene_a);
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

TEST(eevee_surface_provider_registry, usd_direct_failed_schedule_clears_pending_request)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();

  Main *bmain = BKE_main_new();
  Scene *scene = MEM_new<Scene>(__func__);
  Collection *collection = usd_direct::make_usd_collection_source(
      bmain, "/tmp/usd_direct_failed_schedule.usd", "/World");
  const usd_direct::USDSourceKey source{collection};

  system.request_job_for_scene(
      scene, source, false, "test", usd_direct::USDJobRequestSource::Manual);
  ASSERT_TRUE(system.has_pending_job_request(scene, source));

  system.schedule_conversion(
      nullptr, scene, source, false, usd_direct::USDJobRequestSource::Manual);
  EXPECT_FALSE(system.has_pending_job_request(scene, source));

  MEM_delete(scene);
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

/* Reloading one source clears only its own records. */
TEST(eevee_surface_provider_registry, usd_direct_source_reload_keeps_other_sources_records)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();
  usd_direct::USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  const bool owns_main = G_MAIN == nullptr;
  Main *bmain = BKE_main_new();
  if (owns_main) {
    G_MAIN = bmain;
  }
  Scene *scene = MEM_new<Scene>(__func__);
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  Collection *collections[2];
  usd_direct::USDSourceKey sources[2];
  const char *paths[2] = {"/tmp/usd_direct_reload_a.usda", "/tmp/usd_direct_reload_b.usda"};
  for (int i = 0; i < 2; i++) {
    collections[i] = usd_direct::make_usd_collection_source(bmain, paths[i], "/World");
    sources[i] = {collections[i]};
    Object *empty = BKE_object_add_only_object(bmain, OB_EMPTY, "Empty");
    empty->transflag |= OB_DUPLICOLLECTION;
    empty->instance_collection = collections[i];
    BKE_collection_object_add(bmain, scene->master_collection, empty);
  }
  provider->debug_sync_collection_instance_records(scene);
  ASSERT_EQ(provider->debug_stage_record_count_for_source(scene, sources[0]), 1);
  ASSERT_EQ(provider->debug_stage_record_count_for_source(scene, sources[1]), 1);

  /* There is no window to run the job in, so the reload stops right after clearing. */
  wmWindowManager *wm = MEM_new<wmWindowManager>(__func__);
  wm->runtime = MEM_new<bke::WindowManagerRuntime>(__func__);
  system.schedule_conversion(
      wm, scene, sources[0], false, usd_direct::USDJobRequestSource::Manual);
  EXPECT_EQ(provider->debug_stage_record_count_for_source(scene, sources[0]), 0);
  EXPECT_EQ(provider->debug_stage_record_count_for_source(scene, sources[1]), 1);

  MEM_delete(wm->runtime);
  MEM_delete(wm);
  system.clear_scene_data(scene);
  MEM_delete(scene);
  if (owns_main) {
    G_MAIN = nullptr;
  }
  BKE_main_free(bmain);
  usd_direct::USDDirectSystem::shutdown();
}

#  ifndef WIN32
namespace {

/* Write a small file and stamp it with an explicit modification time so live-watch polling sees a
 * deterministic mtime regardless of filesystem timestamp granularity. */
static bool write_watch_fixture(const char *path, const time_t mtime)
{
  FILE *file = fopen(path, "w");
  if (file == nullptr) {
    return false;
  }
  fputs("usda\n", file);
  fclose(file);

  struct timeval times[2];
  times[0].tv_sec = mtime;
  times[0].tv_usec = 0;
  times[1].tv_sec = mtime;
  times[1].tv_usec = 0;
  return utimes(path, times) == 0;
}

/* A Main with scenes that show Collection sources. */
struct WatchFixture {
  Main *bmain;
  bool owns_main;
  Vector<Scene *> scenes;

  WatchFixture()
  {
    owns_main = G_MAIN == nullptr;
    bmain = BKE_main_new();
    if (owns_main) {
      G_MAIN = bmain;
    }
  }

  ~WatchFixture()
  {
    for (Scene *scene : scenes) {
      MEM_delete(scene);
    }
    if (owns_main) {
      G_MAIN = nullptr;
    }
    BKE_main_free(bmain);
  }

  Scene *add_scene()
  {
    Scene *scene = MEM_new<Scene>(__func__);
    scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
    scenes.append(scene);
    return scene;
  }

  /* An auto-updating source of \a path placed once in \a scene. */
  usd_direct::USDSourceKey add_source(Scene *scene,
                                      const char *path,
                                      const bool auto_update = true)
  {
    Collection *collection = usd_direct::make_usd_collection_source(bmain, path, "/World");
    if (auto_update) {
      collection->importer->flag |= IO_HANDLER_USD_AUTO_UPDATE;
    }
    usd_direct::add_usd_source_placement(bmain, scene, collection);
    return {collection};
  }
};

/* Adopt an empty mesh of \a stage_path into every placement of \a source in \a scene. */
static void adopt_source_mesh(usd_direct::USDDirectDraw *provider,
                              Scene *scene,
                              const usd_direct::USDSourceKey &source,
                              const char *stage_path)
{
  usd_direct::MeshData mesh;
  mesh.prim_path = "/World/Mesh";
  const usd_direct::GeometryCacheKey key(
      stage_path, "", "/World", pxr::UsdTimeCode::Default(), "/World/Mesh");
  EXPECT_TRUE(provider->adopt_mesh_for_source(
      scene,
      source,
      key,
      mesh,
      []() { return new usd_direct::GeometryData(); },
      nullptr,
      []() { return usd_direct::MaterialData(); },
      1,
      pxr::UsdTimeCode::Default()));
}

}  // namespace

TEST(eevee_surface_provider_registry, usd_direct_live_watch_registers_only_for_auto_update)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();

  const char *path = "/tmp/usd_direct_live_watch_register.usd";
  ASSERT_TRUE(write_watch_fixture(path, 1000));

  WatchFixture fixture;
  Scene *scene = fixture.add_scene();
  const usd_direct::USDSourceKey source = fixture.add_source(scene, path, false);
  CollectionImport *importer = source.collection->importer;

  /* Auto-update off: no watch. */
  system.register_live_watch(scene, source);
  EXPECT_FALSE(system.has_live_watch(scene, source));

  /* Auto-update on: watch registers. */
  importer->flag |= IO_HANDLER_USD_AUTO_UPDATE;
  system.register_live_watch(scene, source);
  EXPECT_TRUE(system.has_live_watch(scene, source));

  /* Disabling auto-update via re-register tears it down. */
  importer->flag &= ~IO_HANDLER_USD_AUTO_UPDATE;
  system.register_live_watch(scene, source);
  EXPECT_FALSE(system.has_live_watch(scene, source));

  /* Disabling the display tears it down too. */
  importer->flag |= IO_HANDLER_USD_AUTO_UPDATE;
  system.register_live_watch(scene, source);
  ASSERT_TRUE(system.has_live_watch(scene, source));
  importer->flag |= IO_HANDLER_USD_DISPLAY_DISABLED;
  system.register_live_watch(scene, source);
  EXPECT_FALSE(system.has_live_watch(scene, source));
  importer->flag &= ~IO_HANDLER_USD_DISPLAY_DISABLED;

  /* Unregistering and clearing the scene data both tear the watch down. */
  system.register_live_watch(scene, source);
  ASSERT_TRUE(system.has_live_watch(scene, source));
  system.unregister_live_watch(scene, source);
  EXPECT_FALSE(system.has_live_watch(scene, source));

  system.register_live_watch(scene, source);
  ASSERT_TRUE(system.has_live_watch(scene, source));
  system.clear_scene_data(scene);
  EXPECT_FALSE(system.has_live_watch(scene, source));

  remove(path);
  usd_direct::USDDirectSystem::shutdown();
}

TEST(eevee_surface_provider_registry, usd_direct_live_watch_reregister_replaces_stage)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();

  system.set_live_refresh_debounce_seconds(0.0);

  const char *path_a = "/tmp/usd_direct_live_watch_stage_a.usd";
  const char *path_b = "/tmp/usd_direct_live_watch_stage_b.usd";
  ASSERT_TRUE(write_watch_fixture(path_a, 1000));
  ASSERT_TRUE(write_watch_fixture(path_b, 1000));

  WatchFixture fixture;
  Scene *scene = fixture.add_scene();
  const usd_direct::USDSourceKey source = fixture.add_source(scene, path_a);

  system.register_live_watch(scene, source);
  ASSERT_TRUE(system.has_live_watch(scene, source));

  /* Swap the stage to a different file and re-register. Touching the OLD file must no longer
   * flag the source dirty; only the new file is watched. */
  IDP_AssignString(
      IDP_GetPropertyFromGroup(source.collection->importer->import_properties, "filepath"),
      path_b);
  system.register_live_watch(scene, source);
  ASSERT_TRUE(system.has_live_watch(scene, source));

  ASSERT_TRUE(write_watch_fixture(path_a, 5000));
  EXPECT_EQ(system.poll_live_watches(), 0);
  EXPECT_FALSE(system.has_pending_dirty_scene(scene, source));

  ASSERT_TRUE(write_watch_fixture(path_b, 5000));
  EXPECT_EQ(system.poll_live_watches(), 1);
  EXPECT_TRUE(system.has_pending_dirty_scene(scene, source));

  system.clear_scene_data(scene);
  remove(path_a);
  remove(path_b);
  usd_direct::USDDirectSystem::shutdown();
}

TEST(eevee_surface_provider_registry,
     usd_direct_process_dirty_scene_invalidates_only_affected_stage)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();
  usd_direct::geometry_cache_clear_for_tests();
  usd_direct::material_cache_clear_for_tests();

  system.set_live_refresh_debounce_seconds(0.0);

  const char *dirty_path = "/tmp/usd_direct_dirty_scope_dirty.usd";
  const char *other_path = "/tmp/usd_direct_dirty_scope_other.usd";
  ASSERT_TRUE(write_watch_fixture(dirty_path, 1000));
  ASSERT_TRUE(write_watch_fixture(other_path, 1000));

  WatchFixture fixture;
  Scene *dirty_scene = fixture.add_scene();
  const usd_direct::USDSourceKey source = fixture.add_source(dirty_scene, dirty_path);

  /* Seed unreferenced geometry and material cache entries for both stages. The dirty stage's
   * entries must be dropped; the other stage's must survive. */
  const usd_direct::GeometryCacheKey dirty_geo(
      dirty_path, "", "/World", pxr::UsdTimeCode::Default(), "/World/Mesh");
  const usd_direct::GeometryCacheKey other_geo(
      other_path, "", "/World", pxr::UsdTimeCode::Default(), "/World/Mesh");
  usd_direct::geometry_cache_acquire(dirty_geo, []() { return new usd_direct::GeometryData(); });
  usd_direct::geometry_cache_acquire(other_geo, []() { return new usd_direct::GeometryData(); });
  usd_direct::geometry_cache_release(dirty_geo);
  usd_direct::geometry_cache_release(other_geo);

  const usd_direct::MaterialCacheKey dirty_mat(dirty_path, "/World/Looks/Preview");
  const usd_direct::MaterialCacheKey other_mat(other_path, "/World/Looks/Preview");
  usd_direct::material_cache_get_or_create(dirty_mat, []() {
    usd_direct::MaterialData data;
    data.has_preview_surface = true;
    return data;
  });
  usd_direct::material_cache_get_or_create(other_mat, []() {
    usd_direct::MaterialData data;
    data.has_preview_surface = true;
    return data;
  });
  usd_direct::material_cache_release(dirty_mat);
  usd_direct::material_cache_release(other_mat);

  ASSERT_EQ(usd_direct::geometry_cache_stats_for_tests().total_entries, 2);

  system.register_live_watch(dirty_scene, source);
  ASSERT_TRUE(system.has_live_watch(dirty_scene, source));

  /* Trigger an on-disk change and poll so the source is flagged dirty. */
  ASSERT_TRUE(write_watch_fixture(dirty_path, 2000));
  EXPECT_EQ(system.poll_live_watches(), 1);
  ASSERT_TRUE(system.has_pending_dirty_scene(dirty_scene, source));

  EXPECT_EQ(system.process_pending_dirty_scenes(), 1);
  EXPECT_FALSE(system.has_pending_dirty_scene(dirty_scene, source));

  /* Only the dirty stage's unreferenced entries were dropped. */
  EXPECT_EQ(usd_direct::geometry_cache_stats_for_tests().total_entries, 1);
  /* The surviving entries belong to the other stage. */
  usd_direct::GeometryData *other_again = usd_direct::geometry_cache_acquire(
      other_geo, []() { return new usd_direct::GeometryData(); });
  EXPECT_NE(other_again, nullptr);
  EXPECT_EQ(usd_direct::geometry_cache_stats_for_tests().total_entries, 1);
  usd_direct::geometry_cache_release(other_geo);
  /* The other stage's material is reused; the dirty stage's material is rebuilt. */
  int material_create_count = 0;
  auto count_material = [&]() {
    material_create_count++;
    return usd_direct::MaterialData();
  };
  usd_direct::material_cache_get_or_create(other_mat, count_material);
  EXPECT_EQ(material_create_count, 0);
  usd_direct::material_cache_get_or_create(dirty_mat, count_material);
  EXPECT_EQ(material_create_count, 1);
  usd_direct::material_cache_release(other_mat);
  usd_direct::material_cache_release(dirty_mat);

  /* The dirty refresh queued an auto-refresh job request for the source. */
  EXPECT_TRUE(system.has_pending_job_request(dirty_scene, source));

  usd_direct::geometry_cache_clear_for_tests();
  usd_direct::material_cache_clear_for_tests();
  system.clear_scene_data(dirty_scene);
  remove(dirty_path);
  remove(other_path);
  usd_direct::USDDirectSystem::shutdown();
}

TEST(eevee_surface_provider_registry,
     usd_direct_process_dirty_scene_releases_own_reference_but_keeps_other_scene)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();
  usd_direct::geometry_cache_clear_for_tests();
  usd_direct::material_cache_clear_for_tests();
  usd_direct::USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  system.set_live_refresh_debounce_seconds(0.0);

  const char *dirty_path = "/tmp/usd_direct_dirty_scope_ref_dirty.usd";
  const char *other_path = "/tmp/usd_direct_dirty_scope_ref_other.usd";
  ASSERT_TRUE(write_watch_fixture(dirty_path, 1000));
  ASSERT_TRUE(write_watch_fixture(other_path, 1000));

  WatchFixture fixture;
  Scene *dirty_scene = fixture.add_scene();
  Scene *other_scene = fixture.add_scene();
  const usd_direct::USDSourceKey dirty_source = fixture.add_source(dirty_scene, dirty_path);
  const usd_direct::USDSourceKey other_source = fixture.add_source(other_scene, other_path);

  /* The dirty scene holds a LIVE provider reference to its own geometry. An unrelated scene holds
   * a live reference to a different stage. The dirty scene's entry must be released and dropped
   * while the other scene's reference survives. */
  const usd_direct::GeometryCacheKey dirty_geo(
      dirty_path, "", "/World", pxr::UsdTimeCode::Default(), "/World/Mesh");
  const usd_direct::GeometryCacheKey other_geo(
      other_path, "", "/World", pxr::UsdTimeCode::Default(), "/World/Mesh");
  adopt_source_mesh(provider, dirty_scene, dirty_source, dirty_path);
  adopt_source_mesh(provider, other_scene, other_source, other_path);

  ASSERT_EQ(usd_direct::geometry_cache_stats_for_tests().active_references, 2);

  system.register_live_watch(dirty_scene, dirty_source);
  ASSERT_TRUE(system.has_live_watch(dirty_scene, dirty_source));

  ASSERT_TRUE(write_watch_fixture(dirty_path, 2000));
  EXPECT_EQ(system.poll_live_watches(), 1);
  ASSERT_TRUE(system.has_pending_dirty_scene(dirty_scene, dirty_source));

  EXPECT_EQ(system.process_pending_dirty_scenes(), 1);

  /* The dirty source's own entry was released (clear_source) and then dropped by scope
   * invalidation. The other scene's reference survives. */
  usd_direct::GeometryCacheStats stats = usd_direct::geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.active_references, 1);
  EXPECT_EQ(stats.unreferenced_entries, 0);

  /* Reacquiring the dirty key is a miss (rebuilt fresh, not a stale hit). */
  usd_direct::GeometryData *rebuilt = usd_direct::geometry_cache_acquire(
      dirty_geo, []() { return new usd_direct::GeometryData(); });
  EXPECT_NE(rebuilt, nullptr);
  EXPECT_EQ(usd_direct::geometry_cache_stats_for_tests().total_entries, 2);
  usd_direct::geometry_cache_release(dirty_geo);

  provider->clear_scene(other_scene);
  usd_direct::geometry_cache_clear_for_tests();
  usd_direct::material_cache_clear_for_tests();
  system.clear_scene_data(dirty_scene);
  remove(dirty_path);
  remove(other_path);
  usd_direct::USDDirectSystem::shutdown();
}

/* A changed file dirties every source on it, once per poll, and reloads only those sources. */
TEST(eevee_surface_provider_registry, usd_direct_dirty_source_leaves_other_source_loaded)
{
  ScopedLogging logging;
  ASSERT_FALSE(usd_direct::USDDirectSystem::is_initialized());

  usd_direct::USDDirectSystem::initialize();
  usd_direct::USDDirectSystem &system = usd_direct::USDDirectSystem::get_instance();
  usd_direct::geometry_cache_clear_for_tests();
  usd_direct::material_cache_clear_for_tests();
  usd_direct::USDDirectDraw *provider = system.get_provider();
  ASSERT_NE(provider, nullptr);

  system.set_live_refresh_debounce_seconds(0.0);

  const char *shared_path = "/tmp/usd_direct_dirty_source_shared.usd";
  const char *other_path = "/tmp/usd_direct_dirty_source_other.usd";
  ASSERT_TRUE(write_watch_fixture(shared_path, 1000));
  ASSERT_TRUE(write_watch_fixture(other_path, 1000));

  WatchFixture fixture;
  Scene *scene = fixture.add_scene();
  const usd_direct::USDSourceKey first = fixture.add_source(scene, shared_path);
  const usd_direct::USDSourceKey second = fixture.add_source(scene, shared_path);
  const usd_direct::USDSourceKey other = fixture.add_source(scene, other_path);
  const usd_direct::USDSourceKey manual = fixture.add_source(scene, shared_path, false);

  for (const usd_direct::USDSourceKey &source : {first, second, other, manual}) {
    adopt_source_mesh(provider, scene, source, source == other ? other_path : shared_path);
    system.register_live_watch(scene, source);
  }
  EXPECT_FALSE(system.has_live_watch(scene, manual));

  ASSERT_TRUE(write_watch_fixture(shared_path, 2000));
  EXPECT_EQ(system.poll_live_watches(), 2);
  EXPECT_TRUE(system.has_pending_dirty_scene(scene, first));
  EXPECT_TRUE(system.has_pending_dirty_scene(scene, second));
  EXPECT_FALSE(system.has_pending_dirty_scene(scene, other));
  EXPECT_FALSE(system.has_pending_dirty_scene(scene, manual));

  EXPECT_EQ(system.process_pending_dirty_scenes(), 2);

  /* Only the two watched sources on the changed file reload. */
  EXPECT_EQ(provider->debug_stage_record_count_for_source(scene, first), 0);
  EXPECT_EQ(provider->debug_stage_record_count_for_source(scene, second), 0);
  EXPECT_EQ(provider->debug_stage_record_count_for_source(scene, other), 1);
  EXPECT_EQ(provider->debug_stage_record_count_for_source(scene, manual), 1);
  EXPECT_TRUE(system.has_pending_job_request(scene, first));
  EXPECT_TRUE(system.has_pending_job_request(scene, second));
  EXPECT_FALSE(system.has_pending_job_request(scene, other));
  EXPECT_FALSE(system.has_pending_job_request(scene, manual));

  /* A source without auto update ignores the change on its file. */
  EXPECT_EQ(system.poll_live_watches(), 0);

  system.kill_all_jobs(nullptr);
  provider->clear_scene(scene);
  usd_direct::geometry_cache_clear_for_tests();
  usd_direct::material_cache_clear_for_tests();
  system.clear_scene_data(scene);
  remove(shared_path);
  remove(other_path);
  usd_direct::USDDirectSystem::shutdown();
}

#  endif /* !WIN32 */
#endif

}  // namespace blender::draw
