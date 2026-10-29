/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#if defined(WITH_USD_DIRECT_VIEWPORT) && defined(WITH_USD)

#  include "testing/testing.h"

#  include "CLG_log.h"

#  include "BLI_map.hh"
#  include "BLI_math_matrix.hh"
#  include "BLI_path_utils.hh"
#  include "BLI_vector.hh"

#  include "DNA_scene_types.h"

#  include "MEM_guardedalloc.h"

#  include "GPU_context.hh"
#  include "GPU_texture.hh"
#  include "draw_manager.hh"
#  include "draw_shader_shared.hh"
#  include "draw_testing.hh"

#  include "engines/usd_direct/usd_direct_draw.hh"
#  include "engines/usd_direct/usd_direct_system.hh"
#  include "engines/usd_direct/usd_resource_cache.hh"
#  include "engines/usd_direct/usd_stage_static_cache.hh"

#  include "BKE_main.hh"

#  include "usd_direct_test_utils.hh"

#  include "BLI_task.hh"

#  include <atomic>

namespace blender::draw::usd_direct {

static constexpr StringRef kBlendBasepath = "/tmp/usd-cache-key/project.blend";
static constexpr StringRef kStagePath = "/tmp/usd-cache-key/assets/stage.usda";
static constexpr StringRef kPrimFilter = "/World";
static constexpr StringRef kPrimPath = "/World/Mesh";

static GeometryCacheKey test_key(const StringRef stage_filepath = kStagePath,
                                 const StringRef prim_filter = kPrimFilter,
                                 const pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default(),
                                 const StringRef prim_path = kPrimPath)
{
  return GeometryCacheKey(stage_filepath, kBlendBasepath, prim_filter, time_code, prim_path);
}

static Span<float4x4> matrix_span(const Vector<float4x4> &transforms)
{
  return Span<float4x4>(transforms.data(), transforms.size());
}

class USDResourceCacheTest : public testing::Test {
 protected:
  void SetUp() override
  {
    CLG_init();
    geometry_cache_clear_for_tests();
    material_cache_clear_for_tests();
  }

  void TearDown() override
  {
    material_cache_clear_for_tests();
    geometry_cache_clear_for_tests();
    CLG_exit();
  }
};

/** A scene showing one USD source Collection, owned with its Main. */
struct SourceScene {
  Main *bmain = BKE_main_new();
  Collection *collection = make_usd_collection_source(
      bmain, "/tmp/usd-cache-key/assets/stage.usda", "/World");
  USDSourceKey source{collection};
  Scene *scene = nullptr;

  explicit SourceScene(const int frame)
  {
    scene = add_scene(frame);
  }

  Scene *add_scene(const int frame)
  {
    Scene *new_scene = MEM_new<Scene>(__func__);
    new_scene->r.cfra = frame;
    new_scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
    new_scene->usd_background_collection = collection;
    scenes_.append(new_scene);
    return new_scene;
  }

  ~SourceScene()
  {
    for (Scene *owned : scenes_) {
      MEM_delete(owned);
    }
    BKE_main_free(bmain);
  }

 private:
  Vector<Scene *> scenes_;
};

class ResourceCacheScope {
 public:
  ResourceCacheScope()
  {
    geometry_cache_clear_for_tests();
    material_cache_clear_for_tests();
  }

  ~ResourceCacheScope()
  {
    material_cache_clear_for_tests();
    geometry_cache_clear_for_tests();
  }
};

TEST(usd_resource_cache, geometry_cache_key_equality_and_hash)
{
  const GeometryCacheKey key = test_key();
  const GeometryCacheKey same_key = test_key();
  const GeometryCacheKey different_stage = test_key("/tmp/usd-cache-key/assets/other.usda");
  const GeometryCacheKey different_filter = test_key(kStagePath, "/World/Subset");
  const GeometryCacheKey different_time = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode(24.0));
  const GeometryCacheKey different_prim = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/OtherMesh");

  EXPECT_EQ(key, same_key);
  EXPECT_EQ(key.hash(), same_key.hash());

  EXPECT_NE(key, different_stage);
  EXPECT_NE(key, different_filter);
  EXPECT_NE(key, different_time);
  EXPECT_NE(key, different_prim);

  Map<GeometryCacheKey, int> values;
  values.add(key, 1);
  values.add(different_stage, 2);
  values.add(different_filter, 3);
  values.add(different_time, 4);
  values.add(different_prim, 5);

  EXPECT_EQ(values.lookup(key), 1);
  EXPECT_EQ(values.lookup(different_stage), 2);
  EXPECT_EQ(values.lookup(different_filter), 3);
  EXPECT_EQ(values.lookup(different_time), 4);
  EXPECT_EQ(values.lookup(different_prim), 5);

  /* USD time-code sentinels stay distinct; +0 and -0 collapse. */
  const GeometryCacheKey numeric_zero = test_key(kStagePath, kPrimFilter, pxr::UsdTimeCode(0.0));
  const GeometryCacheKey negative_zero = test_key(kStagePath, kPrimFilter, pxr::UsdTimeCode(-0.0));
  const GeometryCacheKey pre_time_zero = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::PreTime(0.0));

  EXPECT_EQ(numeric_zero, negative_zero);
  EXPECT_EQ(numeric_zero.hash(), negative_zero.hash());
  EXPECT_NE(key, numeric_zero);
  EXPECT_NE(numeric_zero, pre_time_zero);
}

TEST_F(USDResourceCacheTest, geometry_cache_acquire_reuses_existing_entry)
{
  const GeometryCacheKey key = test_key();
  int create_count = 0;

  GeometryData *first = geometry_cache_acquire(key, [&]() {
    create_count++;
    return new GeometryData();
  });
  GeometryData *second = geometry_cache_acquire(key, [&]() {
    create_count++;
    return new GeometryData();
  });

  EXPECT_NE(first, nullptr);
  EXPECT_NE(second, nullptr);
  EXPECT_EQ(create_count, 1);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.live_entries, 1);
  EXPECT_EQ(stats.unreferenced_entries, 0);
  EXPECT_EQ(stats.active_references, 2);

  geometry_cache_release(key);

  stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.live_entries, 1);
  EXPECT_EQ(stats.unreferenced_entries, 0);
  EXPECT_EQ(stats.active_references, 1);

  geometry_cache_release(key);

  stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.live_entries, 0);
  EXPECT_EQ(stats.unreferenced_entries, 1);
  EXPECT_EQ(stats.active_references, 0);

  GeometryData *reacquired = geometry_cache_acquire(key, [&]() {
    create_count++;
    return new GeometryData();
  });

  EXPECT_NE(reacquired, nullptr);
  EXPECT_EQ(create_count, 1);

  stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.active_references, 1);
}

TEST_F(USDResourceCacheTest, geometry_cache_replace_discards_unreferenced_entry)
{
  const GeometryCacheKey key = test_key();
  int create_count = 0;

  GeometryData *first = geometry_cache_acquire(key, [&]() {
    create_count++;
    GeometryData *geometry = new GeometryData();
    geometry->vertex_count = 1;
    return geometry;
  });
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->vertex_count, 1);
  geometry_cache_release(key);

  GeometryData *replacement = geometry_cache_replace(key, [&]() {
    create_count++;
    GeometryData *geometry = new GeometryData();
    geometry->vertex_count = 2;
    return geometry;
  });

  ASSERT_NE(replacement, nullptr);
  EXPECT_EQ(create_count, 2);
  EXPECT_EQ(replacement->vertex_count, 2);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.live_entries, 1);
  EXPECT_EQ(stats.active_references, 1);

  geometry_cache_release(key);
}

TEST_F(USDResourceCacheTest, geometry_cache_invalidation_preserves_referenced_entries)
{
  const GeometryCacheKey live_key = test_key();
  const GeometryCacheKey unused_key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/UnusedMesh");
  int create_count = 0;

  GeometryData *live_geometry = geometry_cache_acquire(live_key, [&]() {
    create_count++;
    return new GeometryData();
  });
  GeometryData *unused_geometry = geometry_cache_acquire(unused_key, [&]() {
    create_count++;
    return new GeometryData();
  });

  EXPECT_NE(live_geometry, nullptr);
  EXPECT_NE(unused_geometry, nullptr);
  EXPECT_NE(live_geometry, unused_geometry);
  EXPECT_EQ(create_count, 2);

  geometry_cache_release(unused_key);
  geometry_cache_invalidate_stage(live_key.absolute_stage_filepath);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.live_entries, 1);
  EXPECT_EQ(stats.unreferenced_entries, 0);
  EXPECT_EQ(stats.active_references, 1);

  GeometryData *live_again = geometry_cache_acquire(live_key, [&]() {
    create_count++;
    return new GeometryData();
  });

  EXPECT_EQ(live_again, live_geometry);
  EXPECT_EQ(create_count, 2);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 2);
}

TEST_F(USDResourceCacheTest, usd_direct_manual_stage_refresh_rebuilds_unreferenced_geometry)
{
  USDDirectDraw direct_draw;
  SourceScene source_scene(12);
  Scene *scene = source_scene.scene;

  const GeometryCacheKey key = test_key();
  int create_count = 0;
  auto create_geometry = [&]() {
    create_count++;
    return new GeometryData();
  };

  EXPECT_TRUE(adopt_test_mesh_for_source(
      direct_draw, scene, source_scene.source, key, scene->r.cfra, create_geometry));
  EXPECT_EQ(create_count, 1);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 1);

  direct_draw.clear_scene(scene);
  cache_invalidate_stage(key.absolute_stage_filepath);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 0);
  EXPECT_EQ(stats.active_references, 0);

  EXPECT_TRUE(adopt_test_mesh_for_source(
      direct_draw, scene, source_scene.source, key, scene->r.cfra, create_geometry));

  stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(create_count, 2);
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.active_references, 1);

  direct_draw.clear_scene(scene);
}

TEST(usd_resource_cache, classify_unlocalized_notice_falls_back_to_stage_scope)
{
  DirtyNotice notice;
  notice.absolute_stage_filepath = kStagePath;
  notice.prim_path_filter = kPrimFilter;
  notice.localized = false;

  const DirtyScope scope = classify_dirty_notice(notice);

  EXPECT_FALSE(scope.localized);
  /* Stage-level fallback touches every change kind. */
  EXPECT_TRUE(scope.affects_geometry);
  EXPECT_TRUE(scope.affects_transform);
  EXPECT_TRUE(scope.affects_visibility);
  EXPECT_TRUE(scope.affects_purpose);
  EXPECT_TRUE(scope.affects_material);
  EXPECT_TRUE(scope.affects_time_samples);
  EXPECT_TRUE(scope.affects_asset);
  EXPECT_TRUE(scope.affects_geometry_cache());
  EXPECT_TRUE(scope.affects_material_cache());
  /* Narrowing filter fields stay empty so only the stage path matters. */
  EXPECT_TRUE(scope.prim_path_filter.empty());
  EXPECT_TRUE(scope.source_prim_path.empty());
  EXPECT_FALSE(scope.has_time_code);
  /* The stage path is normalized to an absolute path. */
  EXPECT_TRUE(BLI_path_is_abs_from_cwd(scope.absolute_stage_filepath.c_str()));
}

TEST(usd_resource_cache, classify_localized_notice_carries_through_narrowing)
{
  DirtyNotice notice;
  notice.absolute_stage_filepath = kStagePath;
  notice.prim_path_filter = kPrimFilter;
  notice.source_prim_path = kPrimPath;
  notice.time_code = pxr::UsdTimeCode(24.0);
  notice.has_time_code = true;
  notice.affects_geometry = true;
  notice.localized = true;

  const DirtyScope scope = classify_dirty_notice(notice);

  EXPECT_TRUE(scope.localized);
  EXPECT_TRUE(scope.affects_geometry);
  EXPECT_FALSE(scope.affects_transform);
  EXPECT_FALSE(scope.affects_material);
  EXPECT_EQ(scope.prim_path_filter, std::string(kPrimFilter));
  EXPECT_EQ(scope.source_prim_path, std::string(kPrimPath));
  EXPECT_TRUE(scope.has_time_code);
  EXPECT_EQ(scope.time_code, pxr::UsdTimeCode(24.0));
  /* A populated time code implies a time-sample change. */
  EXPECT_TRUE(scope.affects_time_samples);
}

TEST(usd_resource_cache, classify_localized_material_notice_routes_to_material_cache)
{
  DirtyNotice notice;
  notice.absolute_stage_filepath = kStagePath;
  notice.material_path = "/World/Looks/Preview";
  notice.localized = true;

  const DirtyScope scope = classify_dirty_notice(notice);

  EXPECT_TRUE(scope.affects_material);
  EXPECT_TRUE(scope.affects_material_cache());
  EXPECT_FALSE(scope.affects_geometry_cache());
  EXPECT_EQ(scope.material_path, "/World/Looks/Preview");
}

TEST_F(USDResourceCacheTest, geometry_invalidate_scope_stage_fallback_drops_unreferenced)
{
  const GeometryCacheKey live_key = test_key(kStagePath, "/World/A");
  const GeometryCacheKey unused_key = test_key(kStagePath, "/World/B");
  const GeometryCacheKey other_stage_key = test_key("/tmp/usd-cache-key/assets/other.usda",
                                                    "/World/B");

  geometry_cache_acquire(live_key, []() { return new GeometryData(); });
  geometry_cache_acquire(unused_key, []() { return new GeometryData(); });
  geometry_cache_acquire(other_stage_key, []() { return new GeometryData(); });
  geometry_cache_release(unused_key);
  geometry_cache_release(other_stage_key);

  DirtyNotice notice;
  notice.absolute_stage_filepath = kStagePath;
  notice.localized = false;
  const DirtyScope scope = classify_dirty_notice(notice);

  /* Drops only the unreferenced entry for the dirty stage. The live entry and the other stage's
   * unreferenced entry survive. */
  EXPECT_EQ(geometry_cache_invalidate_scope(scope), 1);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 2);
  EXPECT_EQ(stats.live_entries, 1);
  EXPECT_EQ(stats.unreferenced_entries, 1);

  geometry_cache_release(live_key);
}

TEST_F(USDResourceCacheTest, geometry_invalidate_scope_localized_targets_single_prim)
{
  const GeometryCacheKey target_key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/Target");
  const GeometryCacheKey sibling_key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/Sibling");

  geometry_cache_acquire(target_key, []() { return new GeometryData(); });
  geometry_cache_acquire(sibling_key, []() { return new GeometryData(); });
  geometry_cache_release(target_key);
  geometry_cache_release(sibling_key);

  DirtyScope scope;
  scope.absolute_stage_filepath = target_key.absolute_stage_filepath;
  scope.source_prim_path = "/World/Target";
  scope.affects_geometry = true;
  scope.localized = true;

  EXPECT_EQ(geometry_cache_invalidate_scope(scope), 1);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  /* The untouched sibling prim entry remains and is reusable. */
  GeometryData *sibling_again = geometry_cache_acquire(sibling_key,
                                                       []() { return new GeometryData(); });
  EXPECT_NE(sibling_again, nullptr);
  EXPECT_EQ(geometry_cache_stats_for_tests().total_entries, 1);
  geometry_cache_release(sibling_key);
}

TEST_F(USDResourceCacheTest, geometry_invalidate_scope_localized_targets_single_time)
{
  const GeometryCacheKey default_time = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default());
  const GeometryCacheKey frame_24 = test_key(kStagePath, kPrimFilter, pxr::UsdTimeCode(24.0));

  geometry_cache_acquire(default_time, []() { return new GeometryData(); });
  geometry_cache_acquire(frame_24, []() { return new GeometryData(); });
  geometry_cache_release(default_time);
  geometry_cache_release(frame_24);

  DirtyScope scope;
  scope.absolute_stage_filepath = frame_24.absolute_stage_filepath;
  scope.time_code = pxr::UsdTimeCode(24.0);
  scope.has_time_code = true;
  scope.affects_time_samples = true;
  scope.localized = true;

  EXPECT_EQ(geometry_cache_invalidate_scope(scope), 1);

  /* The default-time entry survives the frame-24 invalidation. */
  GeometryData *default_again = geometry_cache_acquire(default_time,
                                                       []() { return new GeometryData(); });
  EXPECT_NE(default_again, nullptr);
  EXPECT_EQ(geometry_cache_stats_for_tests().total_entries, 1);
  geometry_cache_release(default_time);
}

TEST_F(USDResourceCacheTest, material_invalidate_material_targets_single_unreferenced_entry)
{
  const MaterialCacheKey target(kStagePath, "/World/Looks/Target");
  const MaterialCacheKey sibling(kStagePath, "/World/Looks/Sibling");

  int create_count = 0;
  auto create_material = [&]() {
    create_count++;
    MaterialData data;
    data.has_preview_surface = true;
    return data;
  };
  material_cache_get_or_create(target, create_material);
  const MaterialData *sibling_data = material_cache_get_or_create(sibling, create_material);
  material_cache_release(target);
  ASSERT_EQ(create_count, 2);

  /* Sibling still referenced; target unreferenced. */
  EXPECT_EQ(
      material_cache_invalidate_material(target.absolute_stage_filepath, "/World/Looks/Target"),
      1);

  /* A referenced sibling is not removed by a targeted invalidation. */
  EXPECT_EQ(
      material_cache_invalidate_material(sibling.absolute_stage_filepath, "/World/Looks/Sibling"),
      0);

  /* Empty material path is a no-op. */
  EXPECT_EQ(material_cache_invalidate_material(target.absolute_stage_filepath, ""), 0);

  /* The target entry is gone and rebuilds; the sibling entry is reused as is. */
  material_cache_get_or_create(target, create_material);
  EXPECT_EQ(create_count, 3);
  EXPECT_EQ(material_cache_get_or_create(sibling, create_material), sibling_data);
  EXPECT_EQ(create_count, 3);

  material_cache_release(target);
  material_cache_release(sibling);
  material_cache_release(sibling);
}

TEST_F(USDResourceCacheTest, geometry_cache_evict_stale_removes_entries_at_threshold)
{
  const GeometryCacheKey key = test_key();
  int create_count = 0;
  const int last_used_frame = 10;

  GeometryData *geometry = geometry_cache_acquire(key, [&]() {
    create_count++;
    return new GeometryData();
  });
  geometry_cache_mark_used(key, last_used_frame);
  geometry_cache_release(key);

  EXPECT_NE(geometry, nullptr);
  EXPECT_EQ(geometry_cache_stats_for_tests().total_entries, 1);

  /* One frame before the threshold the entry survives and is reused. */
  EXPECT_EQ(geometry_cache_evict_stale(last_used_frame + geometry_cache_stale_frame_threshold - 1),
            0);
  EXPECT_EQ(geometry_cache_stats_for_tests().unreferenced_entries, 1);
  geometry_cache_acquire(key, [&]() {
    create_count++;
    return new GeometryData();
  });
  EXPECT_EQ(create_count, 1);

  /* Re-marking the reacquired entry resets its age. */
  const int reacquire_frame = last_used_frame + geometry_cache_stale_frame_threshold - 1;
  geometry_cache_mark_used(key, reacquire_frame);
  geometry_cache_release(key);
  EXPECT_EQ(geometry_cache_evict_stale(reacquire_frame + geometry_cache_stale_frame_threshold - 1),
            0);
  EXPECT_EQ(geometry_cache_stats_for_tests().total_entries, 1);

  EXPECT_EQ(geometry_cache_evict_stale(reacquire_frame + geometry_cache_stale_frame_threshold), 1);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 0);
  EXPECT_EQ(stats.live_entries, 0);
  EXPECT_EQ(stats.unreferenced_entries, 0);

  GeometryData *recreated = geometry_cache_acquire(key, [&]() {
    create_count++;
    return new GeometryData();
  });
  EXPECT_NE(recreated, nullptr);
  EXPECT_EQ(create_count, 2);
}

TEST_F(USDResourceCacheTest, geometry_cache_evict_stale_skips_referenced_entries)
{
  const GeometryCacheKey key = test_key();
  const int last_used_frame = 5;

  GeometryData *geometry = geometry_cache_acquire(key, []() { return new GeometryData(); });
  geometry_cache_mark_used(key, last_used_frame);

  EXPECT_NE(geometry, nullptr);
  EXPECT_EQ(
      geometry_cache_evict_stale(last_used_frame + geometry_cache_stale_frame_threshold + 20), 0);

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.live_entries, 1);
  EXPECT_EQ(stats.unreferenced_entries, 0);
  EXPECT_EQ(stats.active_references, 1);

  geometry_cache_release(key);
  EXPECT_EQ(
      geometry_cache_evict_stale(last_used_frame + geometry_cache_stale_frame_threshold + 20), 1);
}

TEST_F(USDResourceCacheTest, usd_direct_draw_scene_references_share_geometry_cache_entry)
{
  USDDirectDraw direct_draw;
  SourceScene source_scene(20);
  Vector<Scene *> scenes = {source_scene.scene};
  const GeometryCacheKey key = test_key();
  const MaterialCacheKey material_key(kStagePath, "/World/Looks/Preview");
  const int current_frame = 20;
  int create_count = 0;
  int material_create_count = 0;

  while (scenes.size() < 11) {
    scenes.append(source_scene.add_scene(current_frame));
  }
  for (Scene *scene : scenes) {
    EXPECT_TRUE(adopt_test_mesh_for_source(
        direct_draw,
        scene,
        source_scene.source,
        key,
        current_frame,
        [&]() {
          create_count++;
          return new GeometryData();
        },
        {},
        &material_key,
        [&]() {
          material_create_count++;
          MaterialData data;
          data.has_preview_surface = true;
          data.base_color = float3(0.2f, 0.4f, 0.6f);
          return data;
        }));
  }

  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(create_count, 1);
  EXPECT_EQ(material_create_count, 1);
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.active_references, 11);

  direct_draw.clear_scene(scenes[0]);

  stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.active_references, 10);
  EXPECT_EQ(stats.unreferenced_entries, 0);
  /* The remaining scenes still reference the shared material, so it is never stale. */
  EXPECT_EQ(material_cache_evict_stale(current_frame + material_cache_stale_frame_threshold), 0);

  for (int i = 1; i < scenes.size(); i++) {
    direct_draw.clear_scene(scenes[i]);
  }

  stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.active_references, 0);
  EXPECT_EQ(stats.unreferenced_entries, 1);

  EXPECT_EQ(geometry_cache_evict_stale(current_frame + geometry_cache_stale_frame_threshold - 1),
            0);
  EXPECT_EQ(geometry_cache_evict_stale(current_frame + geometry_cache_stale_frame_threshold), 1);
  EXPECT_EQ(geometry_cache_stats_for_tests().total_entries, 0);

  EXPECT_EQ(material_cache_evict_stale(current_frame + material_cache_stale_frame_threshold - 1),
            0);
  EXPECT_EQ(material_cache_evict_stale(current_frame + material_cache_stale_frame_threshold), 1);
  /* The evicted material is rebuilt on the next request. */
  material_cache_get_or_create(material_key, [&]() {
    material_create_count++;
    return MaterialData();
  });
  EXPECT_EQ(material_create_count, 2);
  material_cache_release(material_key);
}

static void test_usd_direct_cached_normal_map_requires_uv_geometry()
{
  ResourceCacheScope cache_scope;
  USDDirectDraw direct_draw;
  SourceScene source_scene(20);
  Scene *scene = source_scene.scene;

  GPU_render_begin();
  gpu::Texture *normal_texture = GPU_texture_create_2d(__func__,
                                                       1,
                                                       1,
                                                       1,
                                                       gpu::TextureFormat::UNORM_8_8_8_8,
                                                       GPU_TEXTURE_USAGE_SHADER_READ,
                                                       nullptr);
  if (normal_texture == nullptr) {
    GPU_render_end();
    FAIL() << "Unable to create normal-map fallback test texture";
    return;
  }

  const MaterialCacheKey material_key(kStagePath, "/World/Looks/NormalMap");
  auto create_material = [&]() {
    MaterialData data;
    data.has_preview_surface = true;
    data.has_normal_texture = true;
    data.normal_texture_path = "/tmp/usd-cache-key/textures/normal.png";
    data.reset_normal_texture(normal_texture);
    normal_texture = nullptr;
    return data;
  };

  const GeometryCacheKey no_uv_key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/NoUVMesh");
  EXPECT_TRUE(adopt_test_mesh_for_source(
      direct_draw,
      scene,
      source_scene.source,
      no_uv_key,
      scene->r.cfra,
      []() {
        GeometryData *geometry = new GeometryData();
        geometry->has_uv = false;
        return geometry;
      },
      {},
      &material_key,
      create_material));
  EXPECT_FALSE(direct_draw.debug_first_scene_material_uses_loaded_normal_texture(scene));

  direct_draw.clear_scene(scene);

  const GeometryCacheKey uv_key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/UVMesh");
  EXPECT_TRUE(adopt_test_mesh_for_source(
      direct_draw,
      scene,
      source_scene.source,
      uv_key,
      scene->r.cfra,
      []() {
        GeometryData *geometry = new GeometryData();
        geometry->has_uv = true;
        return geometry;
      },
      {},
      &material_key,
      create_material));
  EXPECT_TRUE(direct_draw.debug_first_scene_material_uses_loaded_normal_texture(scene));

  direct_draw.clear_scene(scene);
  material_cache_clear_for_tests();
  if (normal_texture != nullptr) {
    GPU_texture_free(normal_texture);
  }
  GPU_render_end();
}
DRAW_TEST(usd_direct_cached_normal_map_requires_uv_geometry)

static void test_usd_direct_resource_handles_use_bounds_and_skip_invalid_bounds()
{
  ResourceCacheScope cache_scope;
  USDDirectDraw direct_draw;
  SourceScene source_scene(42);
  Scene *scene = source_scene.scene;

  const GeometryCacheKey bounded_key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/BoundedMesh");
  const GeometryCacheKey unbounded_key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/UnboundedMesh");

  EXPECT_TRUE(adopt_test_mesh_for_source(
      direct_draw, scene, source_scene.source, bounded_key, scene->r.cfra, []() {
        GeometryData *geometry = new GeometryData();
        geometry->bounds_valid = true;
        geometry->bounds_center = float3(3.0f, 0.0f, 0.0f);
        geometry->bounds_half_extent = float3(1.0f);
        return geometry;
      }));
  EXPECT_TRUE(adopt_test_mesh_for_source(
      direct_draw, scene, source_scene.source, unbounded_key, scene->r.cfra, []() {
        GeometryData *geometry = new GeometryData();
        geometry->bounds_valid = false;
        geometry->bounds_center = float3(3.0f, 0.0f, 0.0f);
        geometry->bounds_half_extent = float3(1.0f);
        return geometry;
      }));

  Manager manager;
  manager.begin_sync();
  direct_draw.debug_submit_scene_resource_handles(scene, manager, scene->r.cfra);

  ASSERT_EQ(manager.resource_handle_count(), 3u);
  EXPECT_TRUE(drw_bounds_are_valid(manager.bounds_buf.current()[1]));
  EXPECT_FALSE(drw_bounds_are_valid(manager.bounds_buf.current()[2]));
  EXPECT_EQ(manager.bounds_buf.current()[2].bounding_sphere.w, -1.0f);

  direct_draw.clear_scene(scene);
}
DRAW_TEST(usd_direct_resource_handles_use_bounds_and_skip_invalid_bounds)

static void test_usd_direct_instance_transforms_expand_to_resource_handles()
{
  ResourceCacheScope cache_scope;
  USDDirectDraw direct_draw;
  SourceScene source_scene(64);
  Scene *scene = source_scene.scene;

  Vector<float4x4> instance_transforms = {
      float4x4::identity(),
      math::from_loc_rot_scale<float4x4>(
          float3(2.0f, 0.0f, 0.0f), math::Quaternion::identity(), float3(1.0f)),
      math::from_loc_rot_scale<float4x4>(
          float3(0.0f, 3.0f, 0.0f), math::Quaternion::identity(), float3(1.0f)),
  };

  const GeometryCacheKey key = test_key(
      kStagePath, kPrimFilter, pxr::UsdTimeCode::Default(), "/World/InstancedMesh");
  int create_count = 0;

  EXPECT_TRUE(adopt_test_mesh_for_source(
      direct_draw,
      scene,
      source_scene.source,
      key,
      scene->r.cfra,
      [&]() {
        create_count++;
        GeometryData *geometry = new GeometryData();
        geometry->bounds_valid = true;
        geometry->bounds_center = float3(0.0f);
        geometry->bounds_half_extent = float3(1.0f);
        return geometry;
      },
      matrix_span(instance_transforms)));

  EXPECT_EQ(create_count, 1);
  GeometryCacheStats stats = geometry_cache_stats_for_tests();
  EXPECT_EQ(stats.total_entries, 1);
  EXPECT_EQ(stats.active_references, 1);

  Manager manager;
  manager.begin_sync();
  direct_draw.debug_submit_scene_resource_handles(scene, manager, scene->r.cfra);

  ASSERT_EQ(manager.resource_handle_count(), uint(instance_transforms.size() + 1));
  for (const int64_t i : instance_transforms.index_range()) {
    EXPECT_TRUE(drw_bounds_are_valid(manager.bounds_buf.current()[i + 1]));
  }

  direct_draw.clear_scene(scene);
  EXPECT_EQ(geometry_cache_stats_for_tests().active_references, 0);
}
DRAW_TEST(usd_direct_instance_transforms_expand_to_resource_handles)

static void test_usd_direct_non_contiguous_resource_handles_fall_back_to_ranges()
{
  ResourceCacheScope cache_scope;
  Manager manager;
  manager.begin_sync();

  Vector<ResourceHandle> handles;
  handles.append(manager.resource_handle(float4x4::identity()));
  handles.append(manager.resource_handle(float4x4::identity()));
  manager.resource_handle(float4x4::identity());
  handles.append(manager.resource_handle(float4x4::identity()));

  const Vector<ResourceHandleRange> ranges = USDDirectDraw::debug_group_resource_handles(
      manager, Span<ResourceHandle>(handles.data(), handles.size()));

  ASSERT_EQ(ranges.size(), 2);
  EXPECT_EQ(ranges[0].id_range().first(), 1);
  EXPECT_EQ(ranges[0].id_range().size(), 2);
  EXPECT_EQ(ranges[1].id_range().first(), 4);
  EXPECT_EQ(ranges[1].id_range().size(), 1);

  /* Contiguous handles group into a single range. */
  Vector<ResourceHandle> contiguous;
  contiguous.append(manager.resource_handle(float4x4::identity()));
  contiguous.append(manager.resource_handle(float4x4::identity()));
  contiguous.append(manager.resource_handle(float4x4::identity()));

  const Vector<ResourceHandleRange> contiguous_ranges =
      USDDirectDraw::debug_group_resource_handles(
          manager, Span<ResourceHandle>(contiguous.data(), contiguous.size()));

  ASSERT_EQ(contiguous_ranges.size(), 1);
  EXPECT_EQ(contiguous_ranges.first().id_range().first(), 5);
  EXPECT_EQ(contiguous_ranges.first().id_range().size(), 3);
}
DRAW_TEST(usd_direct_non_contiguous_resource_handles_fall_back_to_ranges)

/* -------------------------------------------------------------------- */
/** \name Per-stage static-analysis cache
 * \{ */

class StageStaticCacheScope {
 public:
  StageStaticCacheScope()
  {
    usd_stage_static_cache_clear();
  }
  ~StageStaticCacheScope()
  {
    usd_stage_static_cache_clear();
  }
};

TEST(usd_stage_static_cache, acquire_returns_same_instance_for_same_path)
{
  StageStaticCacheScope scope;

  StageStaticData &a = usd_stage_static_cache_acquire(kStagePath);
  StageStaticData &b = usd_stage_static_cache_acquire(kStagePath);
  EXPECT_EQ(&a, &b);
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 1);

  StageStaticData &other = usd_stage_static_cache_acquire("/tmp/usd-cache-key/assets/other.usda");
  EXPECT_NE(&a, &other);
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 2);

  /* Invalidation drops only the matching entry; an absent path is a no-op. */
  usd_stage_static_cache_invalidate(kStagePath);
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 1);
  usd_stage_static_cache_invalidate("/tmp/usd-cache-key/assets/missing.usda");
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 1);
}

TEST(usd_stage_static_cache, reference_stays_valid_across_other_inserts)
{
  StageStaticCacheScope scope;

  StageStaticData &first = usd_stage_static_cache_acquire(kStagePath);
  StageStaticData *first_addr = &first;

  /* Force the map to grow with many distinct keys; the heap-owned payload must keep its address.
   */
  for (int i = 0; i < 64; i++) {
    usd_stage_static_cache_acquire("/tmp/usd-cache-key/assets/stage_" + std::to_string(i) +
                                   ".usda");
  }

  StageStaticData &first_again = usd_stage_static_cache_acquire(kStagePath);
  EXPECT_EQ(&first_again, first_addr);
}

TEST(usd_stage_static_cache, cache_invalidate_stage_drops_static_entry)
{
  StageStaticCacheScope scope;

  usd_stage_static_cache_acquire(kStagePath);
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 1);

  /* RNA-refresh / live-watch paths funnel through `cache_invalidate_stage`. */
  cache_invalidate_stage(std::string(kStagePath));
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 0);
}

TEST(usd_stage_static_cache, stage_cache_clear_drops_all_static_entries)
{
  StageStaticCacheScope scope;

  usd_stage_static_cache_acquire(kStagePath);
  usd_stage_static_cache_acquire("/tmp/usd-cache-key/assets/other.usda");
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 2);

  usd_stage_cache_clear();
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 0);
}

TEST(usd_stage_static_cache, concurrent_acquire_of_same_path_builds_one_entry)
{
  StageStaticCacheScope scope;

  std::atomic<StageStaticData *> resolved{nullptr};
  std::atomic<bool> mismatch{false};

  threading::parallel_for(IndexRange(256), 1, [&](const IndexRange range) {
    for ([[maybe_unused]] const int64_t i : range) {
      StageStaticData *data = &usd_stage_static_cache_acquire(kStagePath);
      StageStaticData *expected = nullptr;
      if (!resolved.compare_exchange_strong(expected, data)) {
        if (expected != data) {
          mismatch.store(true);
        }
      }
    }
  });

  EXPECT_FALSE(mismatch.load());
  EXPECT_EQ(usd_stage_static_cache_size_for_tests(), 1);
}

/** \} */

TEST(USDConversionSettings, EqualityOperators)
{
  USDConversionSettings settings1;
  settings1.stage_filepath = "/path/to/stage.usd";
  settings1.stage_prim_path = "/Root";
  settings1.scene_frame = 12.0;
  settings1.enabled = true;
  settings1.auto_update = true;

  USDConversionSettings settings2;
  settings2.stage_filepath = "/path/to/stage.usd";
  settings2.stage_prim_path = "/Root";
  settings2.scene_frame = 12.0;
  settings2.enabled = true;
  settings2.auto_update = true;

  EXPECT_EQ(settings1, settings2);
  EXPECT_FALSE(settings1 != settings2);

  /* Change one field */
  settings2.enabled = false;
  EXPECT_NE(settings1, settings2);
  EXPECT_FALSE(settings1 == settings2);

  settings2.enabled = true;
  settings2.auto_update = false;
  EXPECT_NE(settings1, settings2);
  EXPECT_FALSE(settings1 == settings2);

  settings2.auto_update = true;
  settings2.time_mapping.frame_offset = 3.0f;
  EXPECT_NE(settings1, settings2);
  EXPECT_FALSE(settings1 == settings2);
}

}  // namespace blender::draw::usd_direct

#endif
