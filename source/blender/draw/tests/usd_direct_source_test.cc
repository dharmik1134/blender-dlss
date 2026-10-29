/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#if defined(WITH_USD_DIRECT_VIEWPORT) && defined(WITH_USD)

#  include "testing/testing.h"

#  include "BLI_path_utils.hh"
#  include "BLI_set.hh"
#  include "BLI_string.hh"

#  include "BKE_collection.hh"
#  include "BKE_global.hh"
#  include "BKE_idprop.hh"
#  include "BKE_idtype.hh"
#  include "BKE_lib_id.hh"
#  include "BKE_library.hh"
#  include "BKE_main.hh"
#  include "BKE_object.hh"
#  include "BKE_scene.hh"

#  include "DNA_collection_types.h"
#  include "DNA_object_types.h"
#  include "DNA_scene_types.h"
#  include "DNA_usd_types.h"

#  include "MEM_guardedalloc.h"

#  include "engines/usd_direct/usd_direct_source.hh"

namespace blender::draw::usd_direct {

namespace {

/* An absolute path prefix on every platform: Windows paths need a drive. */
#  ifdef _WIN32
#    define TEST_ABS_ROOT "C:"
#  else
#    define TEST_ABS_ROOT ""
#  endif

/* A Collection with a USD importer, not owned by any Main. */
struct ImporterFixture {
  Collection collection = {};
  CollectionImport importer = {};

  ImporterFixture(const char *filepath, const char *prim_path)
  {
    IDPropertyTemplate val{};
    importer.import_properties = IDP_New(IDP_GROUP, &val, "import_properties");
    STRNCPY(importer.fh_idname, "IO_FH_usd");
    set_string("filepath", filepath);
    set_string("prim_path_mask", prim_path);
    collection.importer = &importer;
  }

  ~ImporterFixture()
  {
    IDP_FreeProperty(importer.import_properties);
  }

  void set_string(const char *name, const char *value)
  {
    IDP_AddToGroup(importer.import_properties, IDP_NewStringMaxSize(value, 1024, name));
  }
};

}  // namespace

TEST(usd_direct_source, settings_come_from_collection_importer)
{
  ImporterFixture fixture(TEST_ABS_ROOT "/tmp/stage.usda", "/World/Root");
  fixture.importer.draw_mode = USD_DIRECT_DRAW_MATERIAL;
  fixture.importer.display_purpose = USD_DIRECT_PURPOSE_PROXY;
  fixture.importer.flag |= IO_HANDLER_USD_AUTO_UPDATE;

  Scene scene = {};
  const USDConversionSettings settings = conversion_settings_from_source(scene,
                                                                         fixture.collection);
  EXPECT_EQ(
      BLI_path_cmp_normalized(settings.stage_filepath.c_str(), TEST_ABS_ROOT "/tmp/stage.usda"), 0)
      << settings.stage_filepath;
  EXPECT_EQ(settings.stage_prim_path, "/World/Root");
  EXPECT_EQ(settings.purpose_bits, USD_DIRECT_PURPOSE_PROXY);
  EXPECT_EQ(settings.draw_mode, USD_DIRECT_DRAW_MATERIAL);
  EXPECT_TRUE(settings.enabled);
  EXPECT_TRUE(settings.auto_update);
}

TEST(usd_direct_source, disabled_or_empty_path_is_not_enabled)
{
  Scene scene = {};

  ImporterFixture disabled("/tmp/stage.usda", "");
  disabled.importer.flag |= IO_HANDLER_USD_DISPLAY_DISABLED;
  EXPECT_FALSE(conversion_settings_from_source(scene, disabled.collection).enabled);

  ImporterFixture empty_path("", "");
  const USDConversionSettings settings = conversion_settings_from_source(scene,
                                                                         empty_path.collection);
  EXPECT_FALSE(settings.enabled);
  EXPECT_TRUE(settings.stage_filepath.empty());

  ImporterFixture enabled("/tmp/stage.usda", "");
  EXPECT_TRUE(conversion_settings_from_source(scene, enabled.collection).enabled);
}

TEST(usd_direct_source, blend_relative_path_resolves_against_collection_library)
{
  bke::library::LibraryRuntime *runtime = MEM_new<bke::library::LibraryRuntime>(__func__);
  STRNCPY(runtime->filepath_abs, TEST_ABS_ROOT "/libs/shot/lib.blend");
  Library *library = MEM_new<Library>(__func__);
  library->runtime = runtime;

  ImporterFixture fixture("//assets/stage.usda", "");
  fixture.collection.id.lib = library;

  Scene scene = {};
  const USDConversionSettings settings = conversion_settings_from_source(scene,
                                                                         fixture.collection);
  EXPECT_EQ(BLI_path_cmp_normalized(settings.stage_filepath.c_str(),
                                    TEST_ABS_ROOT "/libs/shot/assets/stage.usda"),
            0)
      << settings.stage_filepath;

  MEM_delete(runtime);
  MEM_delete(library);
}

TEST(usd_direct_source, placements_list_visible_instancing_empties_only)
{
  const bool owns_main = G_MAIN == nullptr;
  Main *bmain = BKE_main_new();
  if (owns_main) {
    G_MAIN = bmain;
  }
  BKE_idtype_init();

  Scene scene_storage = {};
  Scene *scene = &scene_storage;
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  Collection *usd_collection = BKE_id_new<Collection>(bmain, "Usd");
  BKE_collection_importer_add(usd_collection, "IO_FH_usd");
  Collection *other_collection = BKE_id_new<Collection>(bmain, "Other");
  BKE_collection_importer_add(other_collection, "IO_FH_abc");
  Collection *plain_collection = BKE_id_new<Collection>(bmain, "Plain");

  auto add_object = [&](const char *name, ObjectType type, Collection *instanced) {
    Object *object = BKE_object_add_only_object(bmain, type, name);
    if (instanced != nullptr) {
      object->transflag |= OB_DUPLICOLLECTION;
      object->instance_collection = instanced;
    }
    BKE_collection_object_add(bmain, scene->master_collection, object);
    return object;
  };

  Object *visible = add_object("Visible", OB_EMPTY, usd_collection);
  Object *hidden = add_object("Hidden", OB_EMPTY, usd_collection);
  hidden->visibility_flag |= OB_HIDE_VIEWPORT;
  add_object("OtherImporter", OB_EMPTY, other_collection);
  add_object("PlainCollection", OB_EMPTY, plain_collection);
  add_object("NoInstance", OB_EMPTY, nullptr);
  add_object("Camera", OB_CAMERA, nullptr);

  const Vector<USDPlacementKey> placements = usd_scene_placements(*scene, nullptr);
  ASSERT_EQ(placements.size(), 1);
  EXPECT_EQ(placements[0].owner, visible);
  EXPECT_EQ(placements[0].source.collection, usd_collection);

  if (owns_main) {
    G_MAIN = nullptr;
  }
  BKE_main_free(bmain);
}

TEST(usd_direct_source, keys_hash_and_compare_by_collection_and_owner)
{
  Collection a = {};
  Collection b = {};
  Object owner = {};

  const USDSourceKey source_a{&a};
  EXPECT_EQ(source_a, USDSourceKey{&a});
  EXPECT_NE(source_a, USDSourceKey{&b});
  EXPECT_EQ(source_a.hash(), USDSourceKey{&a}.hash());

  const USDPlacementKey scene_placement{source_a, nullptr};
  const USDPlacementKey owned_placement{source_a, &owner};
  EXPECT_EQ(scene_placement, (USDPlacementKey{source_a, nullptr}));
  EXPECT_NE(scene_placement, owned_placement);
  EXPECT_NE(owned_placement, (USDPlacementKey{USDSourceKey{&b}, &owner}));
  EXPECT_EQ(owned_placement.hash(), (USDPlacementKey{source_a, &owner}).hash());

  Set<USDPlacementKey> set;
  set.add(scene_placement);
  set.add(owned_placement);
  set.add(USDPlacementKey{source_a, &owner});
  EXPECT_EQ(set.size(), 2);
}

}  // namespace blender::draw::usd_direct

#endif
