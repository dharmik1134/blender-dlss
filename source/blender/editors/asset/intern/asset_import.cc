/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edasset
 */

#include "AS_asset_library.hh"
#include "AS_asset_representation.hh"
#include "AS_disk_file_hash_service.hh"

#include "BKE_blender_project.hh"
#include "BKE_blendfile.hh"
#include "BKE_bpath.hh"
#include "BKE_context.hh"
#include "BKE_global.hh"
#include "BKE_idprop.hh"
#include "BKE_lib_id.hh"
#include "BKE_main.hh"

#include "BLI_fileops.hh"
#include "BLI_listbase.hh"
#include "BLI_listbase_iterator.hh"
#include "BLI_map.hh"
#include "BLI_path_utils.hh"
#include "BLI_set.hh"
#include "BLI_string.hh"
#include "BLI_string_utils.hh"

#include "BLO_writefile.hh"

#include "DNA_ID.h"
#include "DNA_listBase.h"

#ifdef WITH_PYTHON
#  include "BPY_extern_run.hh"
#endif

#include "DNA_space_types.h"

#include "BLO_readfile.hh"

#include "WM_api.hh"

#include "ED_asset_import.hh"

#include "CLG_log.h"

static CLG_LogRef LOG = {"assets.asset_import"};

namespace blender::ed::asset {

struct ForEachIDUserMapData {
  /** Iterate over data-blocks that this ID points to (do build a reverse lookup table). */
  ID *id_curr;
  Map<ID *, Set<ID *>> *user_map;
};

static int lib_foreach_id_user_map_callback(LibraryIDLinkCallbackData *cb_data)
{
  ID *id = *cb_data->id_pointer;

  if (!id) {
    return IDWALK_RET_NOP;
  }
  auto *mapping_data = static_cast<ForEachIDUserMapData *>(cb_data->user_data);
  const LibraryForeachIDCallbackFlag cb_flag = cb_data->cb_flag;

  if (cb_flag & IDWALK_CB_LOOPBACK) {
    /* Skip loop-back pointers like `Key.from`, since it's some internal pointer which is not
     * relevant info for py/API level. */
    return IDWALK_RET_NOP;
  }

  if (cb_flag & (IDWALK_CB_EMBEDDED | IDWALK_CB_EMBEDDED_NOT_OWNING)) {
    /* Skip private pointers themselves, like root node trees, we'll 'link' their own ID pointers
     * to their 'ID owner' instead. */
    return IDWALK_RET_NOP;
  }

  if (mapping_data->user_map->contains(id) == false) {
    mapping_data->user_map->add(id, {});
  }
  mapping_data->user_map->lookup(id).add(mapping_data->id_curr);
  return IDWALK_RET_NOP;
}

static Map<ID *, Set<ID *>> main_user_map(Main &main)
{
  Map<ID *, Set<ID *>> map;
  ForEachIDUserMapData data_cb = {nullptr};
  data_cb.user_map = &map;
  ListBaseT<ID> *lb;
  FOREACH_MAIN_LISTBASE_BEGIN (&main, lb) {
    ID *id;
    FOREACH_MAIN_LISTBASE_ID_BEGIN (lb, id) {
      map.add(id, Set<ID *>{});
      data_cb.id_curr = id;
      BKE_library_foreach_ID_link(
          nullptr, id, lib_foreach_id_user_map_callback, &data_cb, IDWALK_NOP);
    }
    FOREACH_MAIN_LISTBASE_ID_END;
  }
  FOREACH_MAIN_LISTBASE_END;
  return map;
}

static Set<ID *> find_id_dependencies(Main &main, ID *id)
{
  Set<ID *> id_deps;
  const Map<ID *, Set<ID *>> id_user_map = main_user_map(main);
  auto find_id_deps_recursive = [&](auto &&recursive_cb, ID *visit_id) {
    if (id_deps.contains(visit_id)) {
      return;
    }
    id_deps.add(visit_id);
    for (const auto &[key, users] : id_user_map.items()) {
      if (!users.contains(visit_id)) {
        continue;
      }
      recursive_cb(recursive_cb, key);
    }
  };
  find_id_deps_recursive(find_id_deps_recursive, id);
  return id_deps;
}

static std::string encode_hash_str(StringRefNull str)
{
#ifdef WITH_PYTHON
  constexpr const char *SCRIPT = R"(
def _encode_hex_to_base52(hex_str: str) -> str:
    val = int(hex_str, 16)
    base26_encoded = ""
    a_ord = ord('a')
    A_ord = ord('A')
    while True:
        val, mod = divmod(val, 52)
        if mod < 26:
            base26_encoded += chr(a_ord + mod)
        else:
            base26_encoded += chr(A_ord + mod - 26)
        if val <= 0:
            break
    return base26_encoded

import hashlib
_result = _encode_hex_to_base52(text)
)";

  /* Local variables for the script. */
  std::unique_ptr locals = bke::idprop::create_group("locals");
  IDP_AddToGroup(locals.get(), IDP_NewString(str, "text"));

  /* Run the script. */
  std::optional<IDProperty *> idprop_optptr = BPY_run_string_exec_with_locals_return_idprop(
      nullptr, SCRIPT, *locals, "_result");
  if (!idprop_optptr.has_value()) {
    return "";
  }
  IDProperty *hash_idprop = *idprop_optptr;
  /* Check the returned value. */
  if (hash_idprop == nullptr || hash_idprop->type != IDP_STRING) {
    return "";
  }

  const std::string hash_value(IDP_string_get(hash_idprop));
  IDP_FreeProperty(hash_idprop);

  return hash_value;
#else
  const std::string filepath_str = filepath;
  CLOG_ERROR(&LOG,
             "Blender was built without Python support, cannot compute hash for string [%s]",
             str.c_str());
  return "";
#endif
}

static std::string hash_str(StringRefNull str)
{

#ifdef WITH_PYTHON
  constexpr const char *SCRIPT = R"(
import hashlib
_result = hashlib.sha256(text.encode('utf-8')).hexdigest()
)";

  /* Local variables for the script. */
  std::unique_ptr locals = bke::idprop::create_group("locals");
  IDP_AddToGroup(locals.get(), IDP_NewString(str, "text"));

  /* Run the script. */
  std::optional<IDProperty *> idprop_optptr = BPY_run_string_exec_with_locals_return_idprop(
      nullptr, SCRIPT, *locals, "_result");
  if (!idprop_optptr.has_value()) {
    return "";
  }
  IDProperty *hash_idprop = *idprop_optptr;
  /* Check the returned value. */
  if (hash_idprop == nullptr || hash_idprop->type != IDP_STRING) {
    return "";
  }

  const std::string hash_value(IDP_string_get(hash_idprop));
  IDP_FreeProperty(hash_idprop);

  return hash_value;
#else
  UNUSED_VARS(C, hash_algorithm);
  CLOG_ERROR(&LOG,
             "Blender was built without Python support, cannot hash for the string [%s]",
             str.c_str());
  return "";
#endif
}

struct IDKey {
  ID_Type id_type;
  std::string id_name;

  IDKey(ID *id) : id_type(id->id_type()), id_name(id->name + 2) {}

  auto operator<=>(const IDKey &) const = default;

  uint64_t hash() const
  {
    return get_default_hash(id_type, id_name);
  }
};

struct IDDependencyFiles {
  /** Simple file dependencies. */
  Set<std::string> files;
  /** Map of formated file name dependency and its expansions. Used to group UDIM or Image
   * sequences expansions. */
  Map<std::string, Set<std::string>> expanded_files;
};

using BlenfileKey = std::string;
using BlendfileIDDependencyMap = Map<IDKey, IDDependencyFiles>;

using BlendfileDependencyMap = Map<BlenfileKey, BlendfileIDDependencyMap>;

struct BlendfileDependencyMapCBData {
  std::string library_root;
  BlendfileDependencyMap *blendfile_dependency_map;
};

static bool foreach_id_path_gater_dependency_files_callback(BPathForeachPathData *bpath_data,
                                                            MutableCStr /*path_dst*/,
                                                            const char *path_src)
{
  if (!path_src || (path_src[0] == 0)) {
    return false;
  }

  auto &cb_data = *static_cast<BlendfileDependencyMapCBData *>(bpath_data->user_data);

  /* Dependency is located outside library files. */
  if (!BLI_path_contains(cb_data.library_root.c_str(), path_src)) {
    return false;
  }

  BlendfileDependencyMap &blendfile_dependency_map = *cb_data.blendfile_dependency_map;

  ID *owner_id = bpath_data->owner_id;

  char relative_path[PATH_MAX];
  STRNCPY(relative_path, ID_BLEND_PATH(bpath_data->bmain, owner_id));
  BLI_path_rel(relative_path, cb_data.library_root.c_str());

  BlenfileKey blendfile_key = relative_path;

  BlendfileIDDependencyMap &blendfile_id_dependencies = blendfile_dependency_map.lookup_as(
      blendfile_key);

  IDDependencyFiles &id_dependencies = blendfile_id_dependencies.lookup_or_add_default(
      IDKey(owner_id));

  STRNCPY(relative_path, path_src);
  BLI_path_rel(relative_path, cb_data.library_root.c_str());

  if (bpath_data->unexpanded_filepath.is_empty()) {
    id_dependencies.files.add(relative_path);
  }
  else {
    char unexpanded_filepath[PATH_MAX];
    STRNCPY(unexpanded_filepath, bpath_data->unexpanded_filepath.data());
    BLI_path_abs(unexpanded_filepath, ID_BLEND_PATH(bpath_data->bmain, owner_id));
    BLI_path_rel(unexpanded_filepath, cb_data.library_root.c_str());
    id_dependencies.expanded_files.lookup_or_add_default(unexpanded_filepath).add(relative_path);
  }
  return false;
}

struct LocalizePathCallbackData {
  StringRefNull library_root;
  StringRefNull localized_library_root;
  Map<std::string, std::string> *file_mapping;
};

static bool foreach_path_id_localize_path_callback(BPathForeachPathData *bpath_data,
                                                   MutableCStr path_dst,
                                                   const char *path_src)
{
  if (!path_src || (path_src[0] == 0)) {
    return false;
  }

  auto &localize_data = *static_cast<LocalizePathCallbackData *>(bpath_data->user_data);
  auto &file_mapping = *localize_data.file_mapping;

  char relpath[FILE_MAX];
  STRNCPY(relpath, path_src);
  if (BLI_path_contains(localize_data.library_root.c_str(), path_src)) {
    BLI_path_rel(relpath, localize_data.library_root.c_str());
  }
  else if (BLI_path_contains(localize_data.localized_library_root.c_str(), path_src)) {
    BLI_path_rel(relpath, localize_data.localized_library_root.c_str());
  }
  else {
    return false;
  }

  std::string *localized_path = file_mapping.lookup_ptr_as(relpath);
  if (!localized_path) {
    return false;
  }
  STRNCPY(path_dst, localized_path->c_str());
  BLI_path_abs(path_dst.data(), localize_data.localized_library_root.c_str());
  BLI_path_rel(path_dst.data(), BKE_main_blendfile_path(bpath_data->bmain));
  return true;
}

/** Returns the file dependency map of the `ids` set. Returned file paths in the
 * dependency map would be relative to library root.  */
static BlendfileDependencyMap map_blendfile_dependency_files(StringRefNull library_root,
                                                             Set<ID *> ids,
                                                             Main &bmain)
{
  BPathForeachPathData bpath_data{};
  bpath_data.bmain = &bmain;
  bpath_data.flag = BKE_BPATH_FOREACH_PATH_RESOLVE_TOKEN | BKE_BPATH_FOREACH_PATH_EXPAND_TOKENS |
                    BKE_BPATH_FOREACH_PATH_EXPAND_SEQUENCES |
                    BKE_BPATH_FOREACH_PATH_EXPAND_CACHES | BKE_BPATH_FOREACH_PATH_ABSOLUTE;

  bpath_data.callback_function = foreach_id_path_gater_dependency_files_callback;

  BlendfileDependencyMap blendfile_dependency_map;
  BlendfileDependencyMapCBData cb_data;
  cb_data.library_root = library_root;
  cb_data.blendfile_dependency_map = &blendfile_dependency_map;
  bpath_data.user_data = &cb_data;

  for (ID *id : ids) {
    if (!id->lib) {
      continue;
    }
    char lib_path[PATH_MAX];
    STRNCPY(lib_path, BKE_main_blendfile_path_from_library(*id->lib));
    BLI_path_rel(lib_path, library_root.c_str());
    blendfile_dependency_map.lookup_or_add_default(lib_path);
  }

  for (ID *id : ids) {
    BKE_bpath_foreach_path_id(&bpath_data, id);
  }

  return blendfile_dependency_map;
}

/** Returns the file dependency map required to import the asset. Returned file paths in the
 * dependency map would be relative to the owning asset library root.  */
static BlendfileDependencyMap get_dependency_map_for_id(
    Main *bmain, ID *id, const asset_system::AssetRepresentation &asset)
{

  Set<ID *> deps = find_id_dependencies(*bmain, id);

  BlendfileDependencyMap vendfile_dep_map = map_blendfile_dependency_files(
      asset.owner_asset_library().root_path(), deps, *bmain);

  return vendfile_dep_map;
}

static std::string localize_asset_files(StringRefNull working_directory,
                                        StringRefNull blend_path,
                                        const asset_system::AssetRepresentation &asset)
{
  StringRefNull library_root = asset.owner_asset_library().root_path();
  int fileflags = G.fileflags;
  G.fileflags |= G_FILE_NO_UI;

  BlendfileDependencyMap blendfile_dep_map = [&]() {
    Main bmain;
    ReportList reports = {};
    /* Link and read dependencies using a temporary Main. */
    ID *id = WM_file_link_datablock(&bmain,
                                    nullptr,
                                    nullptr,
                                    nullptr,
                                    blend_path.c_str(),
                                    asset.get_id_type(),
                                    asset.get_name().c_str(),
                                    FILE_LINK,
                                    &reports);

    BlendfileDependencyMap blendfile_dep_map = get_dependency_map_for_id(&bmain, id, asset);

    return blendfile_dep_map;
  }();

  char localized_library_root[PATH_MAX];
  const bUserAssetLibrary *user_asset_lib = asset.owner_asset_library().user_asset_library();
  BLI_path_join(localized_library_root,
                working_directory.c_str(),
                "assets",
                (user_asset_lib->runtime->uuid.str().c_str()),
                SEP_STR);

  asset_system::DiskFileHashService file_hash_service = [&] {
    char hashing_cache_file[PATH_MAX];
    STRNCPY(hashing_cache_file, library_root.c_str());
    BLI_path_append(hashing_cache_file, "_local_file_hashes");
    return asset_system::DiskFileHashService(hashing_cache_file);
  }();

  std::string lib_root = asset.full_library_path();

  const auto copy_localized_file = [&](StringRefNull path,
                                       StringRefNull encoded_has) -> std::string {
    char localized_path[PATH_MAX];

    STRNCPY(localized_path, path.c_str());
    BLI_path_rel(localized_path, library_root.c_str());
    BLI_path_abs(localized_path, localized_library_root);
    BLI_path_suffix(localized_path, encoded_has.c_str(), "__");
    BLI_file_ensure_parent_dir_exists(localized_path);
    if (!BLI_exists(localized_path) && BLI_exists(path.c_str())) {
      BLI_copy(path.c_str(), localized_path);
    }
    return localized_path;
  };

  Map<std::string, std::string> localized_names;

  const auto path_abs_fn = [&](StringRefNull path, StringRefNull base) -> std::string {
    char abs_path[PATH_MAX];
    STRNCPY(abs_path, path.c_str());
    BLI_path_abs(abs_path, base.c_str());
    return abs_path;
  };

  const auto path_rel_fn = [&](StringRefNull path, StringRefNull base) -> std::string {
    char rel_path[PATH_MAX];
    STRNCPY(rel_path, path.c_str());
    BLI_path_rel(rel_path, base.c_str());
    return rel_path;
  };

  for (const auto &[blend_file, deps_map] : blendfile_dep_map.items()) {

    /* Copy blender files with localized names into the localized library folder. */
    {
      std::string blend_file_path = path_abs_fn(blend_file, library_root);
      if (!BLI_exists(blend_file_path.c_str())) {
        continue;
      }
      std::string blend_file_hash_str = encode_hash_str(
          file_hash_service.get_hash(blend_file_path, "sha256"));
      std::string localized_path = copy_localized_file(blend_file_path, blend_file_hash_str);
      localized_names.add(blend_file, path_rel_fn(localized_path, localized_library_root));
    }

    /* Copy files with localized names into the localized library folder. */
    for (const auto &[id_dep_key, id_deps] : deps_map.items()) {
      for (StringRefNull file : id_deps.files) {
        std::string file_abs = path_abs_fn(file, library_root);

        if (!BLI_exists(file_abs.c_str())) {
          continue;
        }

        std::string encoded_hash_str = encode_hash_str(
            file_hash_service.get_hash(file_abs, "sha256"));
        std::string localized_path = copy_localized_file(file_abs, encoded_hash_str);
        localized_names.add(file, path_rel_fn(localized_path, localized_library_root));
      }

      /* Copy Expanded paths groups into the localized library folder. Each groupd defines a single
       * localized hash name.  */
      for (const auto &[unexpanded_file, expanded_files] : id_deps.expanded_files.items()) {
        Vector<std::string> expanded_files_vec;
        for (StringRefNull file : expanded_files) {
          expanded_files_vec.append(path_abs_fn(file, library_root));
        }

        /* Skip if any expanded file does not existis. */
        if (!std::ranges::all_of(expanded_files_vec,
                                 [](StringRefNull path) { return BLI_exists(path.c_str()); }))
        {
          continue;
        }

        /* Joing expanded files hashes into a single hash string. */
        std::ranges::sort(expanded_files_vec);
        std::string group_hash;
        for (StringRefNull file : expanded_files_vec) {
          group_hash += file_hash_service.get_hash(file, "sha256");
        }
        std::string encoded_hash_str = encode_hash_str(hash_str(group_hash));

        for (StringRefNull file : expanded_files_vec) {
          copy_localized_file(file, encoded_hash_str);
        }

        /* Only the unexpaded path must be rewriten in datablock references. */
        std::string localized_path = copy_localized_file(
            path_abs_fn(unexpanded_file, library_root), encoded_hash_str);
        localized_names.add(unexpanded_file, path_rel_fn(localized_path, localized_library_root));
      }
    }
  }

  /* Rewrite blender files with the localized paths. */
  for (const auto &[blend_file, deps_map] : blendfile_dep_map.items()) {
    const std::string localized_blend_file = path_abs_fn(localized_names.lookup_as(blend_file),
                                                         localized_library_root);

    if (!BLI_exists(localized_blend_file.c_str())) {
      continue;
    }
    BlendFileReadParams params = {};
    params.is_startup = false;
    params.is_factory_settings = false;

    BlendFileReadReport reports = {};

    BlendFileData *localized_file = BKE_blendfile_read(
        path_abs_fn(blend_file, library_root).c_str(), &params, &reports);

    Main *main = localized_file->main;

    for (Library &lib : main->libraries) {
      const std::string lib_path = path_rel_fn(BKE_main_blendfile_path_from_library(lib),
                                               localized_library_root);

      /* Rewrite Blend Library paths. */
      if (localized_names.contains_as(lib_path)) {
        BPathForeachPathData bpath_data = {};
        bpath_data.bmain = main;
        LocalizePathCallbackData data = {};
        bpath_data.flag = BKE_BPATH_FOREACH_PATH_ABSOLUTE;
        data.library_root = library_root;
        data.localized_library_root = localized_library_root;

        data.file_mapping = &localized_names;

        bpath_data.callback_function = foreach_path_id_localize_path_callback;
        bpath_data.user_data = &data;
        BKE_bpath_foreach_path_id(&bpath_data, &lib.id);
      }
    }

    for (const IDKey &id_key : deps_map.keys()) {
      ID *id = BKE_libblock_find_name(main, id_key.id_type, id_key.id_name.c_str(), nullptr);

      BPathForeachPathData bpath_data = {};
      bpath_data.bmain = main;
      LocalizePathCallbackData data = {};
      bpath_data.flag = BKE_BPATH_FOREACH_PATH_ABSOLUTE;
      data.library_root = library_root;
      data.localized_library_root = localized_library_root;

      data.file_mapping = &localized_names;

      bpath_data.callback_function = foreach_path_id_localize_path_callback;
      bpath_data.user_data = &data;
      char directory[PATH_MAX];
      BLI_path_split_dir_part(blend_path.c_str(), directory);
      BKE_bpath_foreach_path_id(&bpath_data, id);
    }
    BlendFileWriteParams blend_file_write_params{};
    ReportList bf_reports = {};
    BLO_write_file(main,
                   localized_blend_file.c_str(),
                   localized_file->fileflags,
                   &blend_file_write_params,
                   &bf_reports);

    BLO_blendfiledata_free(localized_file);
  }

  G.fileflags = fileflags;

  return path_abs_fn(localized_names.lookup(path_rel_fn(blend_path, library_root)),
                     localized_library_root);
}

ID *asset_local_id_ensure_imported(
    Main &bmain,
    const asset_system::AssetRepresentation &asset,
    const int flags, /* #eFileSel_Params_Flag + #eBLOLibLinkFlags */
    const std::optional<eAssetImportMethod> import_method,
    const std::optional<ImportInstantiateContext> instantiate_context,
    ReportList *reports)
{
  if (ID *local_id = asset.local_id()) {
    return local_id;
  }

  std::string blend_path = asset.full_library_path();
  if (blend_path.empty()) {
    return nullptr;
  }

  const eAssetImportMethod method = [&]() {
    const bool no_packing = U.experimental.no_data_block_packing;
    if (import_method) {
      return (no_packing && *import_method == ASSET_IMPORT_PACK) ? ASSET_IMPORT_APPEND_REUSE :
                                                                   *import_method;
    }
    if (std::optional asset_method = asset.get_import_method()) {
      return (no_packing && *asset_method == ASSET_IMPORT_PACK) ? ASSET_IMPORT_APPEND_REUSE :
                                                                  *asset_method;
    }
    return ASSET_IMPORT_APPEND_REUSE;
  }();

#ifdef WITH_PYTHON
  if (ELEM(method, ASSET_IMPORT_APPEND, ASSET_IMPORT_APPEND_REUSE) &&
      (BKE_blender_project_get(&bmain) || bmain.filepath[0]))
  {
    char working_asset_directory[PATH_MAX];
    if (BKE_blender_project_get(&bmain)) {
      BKE_blender_project_read_callback(&bmain, [&](const bke::BlenderProject *project) {
        STRNCPY(working_asset_directory, project->get_root_path().c_str());
      });
    }
    else {
      STRNCPY(working_asset_directory, bmain.filepath);
      BLI_path_parent_dir(working_asset_directory);
    };
    blend_path = localize_asset_files(working_asset_directory, blend_path, asset);
  }
#endif

  Scene *scene = instantiate_context ? instantiate_context->scene : nullptr;
  ViewLayer *view_layer = instantiate_context ? instantiate_context->view_layer : nullptr;
  View3D *view3d = instantiate_context ? instantiate_context->view3d : nullptr;

  switch (method) {
    case ASSET_IMPORT_LINK:
      return WM_file_link_datablock(&bmain,
                                    scene,
                                    view_layer,
                                    view3d,
                                    blend_path.c_str(),
                                    asset.get_id_type(),
                                    asset.get_name().c_str(),
                                    flags | (asset.get_use_relative_path() ? FILE_RELPATH : 0),
                                    reports);
    case ASSET_IMPORT_PACK:
      return WM_file_link_datablock(&bmain,
                                    scene,
                                    view_layer,
                                    view3d,
                                    blend_path.c_str(),
                                    asset.get_id_type(),
                                    asset.get_name().c_str(),
                                    flags | BLO_LIBLINK_PACK |
                                        (asset.get_use_relative_path() ? FILE_RELPATH : 0),
                                    reports);
    case ASSET_IMPORT_APPEND:
      return WM_file_append_datablock(&bmain,
                                      scene,
                                      view_layer,
                                      view3d,
                                      blend_path.c_str(),
                                      asset.get_id_type(),
                                      asset.get_name().c_str(),
                                      flags | BLO_LIBLINK_APPEND_RECURSIVE |
                                          BLO_LIBLINK_APPEND_ASSET_DATA_CLEAR |
                                          (asset.get_use_relative_path() ? FILE_RELPATH : 0),
                                      reports);
    case ASSET_IMPORT_APPEND_REUSE:
      return WM_file_append_datablock(&bmain,
                                      scene,
                                      view_layer,
                                      view3d,
                                      blend_path.c_str(),
                                      asset.get_id_type(),
                                      asset.get_name().c_str(),
                                      flags | BLO_LIBLINK_APPEND_RECURSIVE |
                                          BLO_LIBLINK_APPEND_ASSET_DATA_CLEAR |
                                          BLO_LIBLINK_APPEND_LOCAL_ID_REUSE |
                                          (asset.get_use_relative_path() ? FILE_RELPATH : 0),
                                      reports);
  }
  BLI_assert_unreachable();
  return nullptr;
}

}  // namespace blender::ed::asset
