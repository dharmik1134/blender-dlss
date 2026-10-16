/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include "BLI_compiler_attrs.hh"
#include "BLI_function_ref.hh"

#include "DNA_asset_types.h"

namespace blender {

struct AssetLibraryReference;
struct AssetMetaData;
struct AssetTag;
struct BlendDataReader;
struct BlendWriter;
struct ID;
struct IDProperty;
struct Main;
struct PreviewImage;
struct StructRNA;

using PreSaveFn = void (*)(void *asset_ptr, AssetMetaData *asset_data);
using OnMarkAssetFn = void (*)(void *asset_ptr, AssetMetaData *asset_data);
using OnClearAssetDataFn = void (*)(void *asset_ptr, AssetMetaData *asset_data);
using DefinePropertiesFn = void (*)(StructRNA &srna);

struct AssetTypeInfo {
  /**
   * For local assets (assets in the current .blend file), a callback to execute before the file is
   * saved.
   */
  PreSaveFn pre_save_fn;
  OnMarkAssetFn on_mark_asset_fn;
  /**
   * Should be called whenever a local asset gets cleared of its asset data but stays available
   * otherwise, i.e. when an asset data-block is turned back into a normal data-block.
   */
  OnClearAssetDataFn on_clear_asset_fn;

  const char *properties_struct_idname = nullptr;
  DefinePropertiesFn define_properties_fn;
};

struct AssetMetaData_Runtime {
  ID_Type id_type = ID_Type(0);

  /** Runtime type, to reference event callbacks. Only valid for local assets. */
  struct AssetTypeInfo *local_type_info = nullptr;

  struct StructRNA *properties_struct = nullptr;
  /**
   * #properties_struct above may be null because it was either not initialized yet, or we tried to
   * initialize it but there is no properties RNA struct for this asset type defined, so none was
   * found. In the latter case, this boolean will be set to true, to avoid continuously looking up
   * the non-existing properties struct.
   */
  bool has_no_properties_struct = false;
  bool properties_synced = false;

  AssetMetaData_Runtime(ID_Type idtype);
};

AssetMetaData *BKE_asset_metadata_create(ID_Type idtype);
void BKE_asset_metadata_free(AssetMetaData **asset_data);

/**
 * Create a copy of the #AssetMetaData so that it can be assigned to another asset.
 *
 * The caller becomes the owner of the returned pointer.
 */
AssetMetaData *BKE_asset_metadata_copy(const AssetMetaData *source);

StructRNA *BKE_asset_metadata_properties_struct(const AssetMetaData *asset_data);

struct AssetTagEnsureResult {
  AssetTag *tag;
  /* Set to false if a tag of this name was already present. */
  bool is_new;
};

AssetTag *BKE_asset_metadata_tag_add(AssetMetaData *asset_data, const char *name)
    ATTR_NONNULL(1, 2);
/**
 * Make sure there is a tag with name \a name, create one if needed.
 */
AssetTagEnsureResult BKE_asset_metadata_tag_ensure(AssetMetaData *asset_data, const char *name);
void BKE_asset_metadata_tag_remove(AssetMetaData *asset_data, AssetTag *tag);

/** Clean up the catalog ID (white-spaces removed, length reduced, etc.) and assign it. */
void BKE_asset_metadata_catalog_id_clear(AssetMetaData *asset_data);
void BKE_asset_metadata_catalog_id_set(AssetMetaData *asset_data,
                                       bUUID catalog_id,
                                       const char *catalog_simple_name);

void BKE_asset_library_reference_init_default(AssetLibraryReference *library_ref);

void BKE_asset_metadata_idprop_ensure(AssetMetaData *asset_data, IDProperty *prop);
IDProperty *BKE_asset_metadata_idprop_find(const AssetMetaData *asset_data,
                                           const char *name) ATTR_WARN_UNUSED_RESULT;

PreviewImage *BKE_asset_metadata_preview_get_from_id(const AssetMetaData *asset_data,
                                                     const ID *owner_id);

void BKE_asset_metadata_write(BlendWriter *writer, AssetMetaData *asset_data);
void BKE_asset_metadata_read(BlendDataReader *reader,
                             AssetMetaData *asset_data,
                             const ID_Type idtype);

void BKE_asset_weak_reference_write(BlendWriter *writer, const AssetWeakReference *weak_ref);
void BKE_asset_weak_reference_read(BlendDataReader *reader, AssetWeakReference *weak_ref);

void BKE_asset_weak_reference_foreach_main(Main &bmain,
                                           FunctionRef<void(AssetWeakReference &weak_ref)> fn);

void BKE_asset_catalog_path_list_free(ListBaseT<AssetCatalogPathLink> &catalog_path_list);
ListBaseT<AssetCatalogPathLink> BKE_asset_catalog_path_list_duplicate(
    const ListBaseT<AssetCatalogPathLink> &catalog_path_list);
void BKE_asset_catalog_path_list_blend_write(
    BlendWriter *writer, const ListBaseT<AssetCatalogPathLink> &catalog_path_list);
void BKE_asset_catalog_path_list_blend_read_data(
    BlendDataReader *reader, ListBaseT<AssetCatalogPathLink> &catalog_path_list);
bool BKE_asset_catalog_path_list_has_path(const ListBaseT<AssetCatalogPathLink> &catalog_path_list,
                                          const char *catalog_path);
void BKE_asset_catalog_path_list_add_path(ListBaseT<AssetCatalogPathLink> &catalog_path_list,
                                          const char *catalog_path);
bool BKE_asset_catalog_path_list_remove_path(ListBaseT<AssetCatalogPathLink> &catalog_path_list,
                                             const char *catalog_path);

}  // namespace blender
