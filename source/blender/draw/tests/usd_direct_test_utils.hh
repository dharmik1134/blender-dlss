/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#if defined(WITH_USD_DIRECT_VIEWPORT)

#  include "BKE_collection.hh"
#  include "BKE_idprop.hh"
#  include "BKE_idtype.hh"
#  include "BKE_lib_id.hh"
#  include "BKE_object.hh"

#  include "DNA_collection_types.h"
#  include "DNA_object_types.h"
#  include "DNA_scene_types.h"

#  include "engines/usd_direct/usd_direct_draw.hh"
#  include "engines/usd_direct/usd_direct_system.hh"

namespace blender::draw::usd_direct {

/** Add a Collection with a USD importer to \a bmain. The Main owns it. */
inline Collection *make_usd_collection_source(Main *bmain,
                                              const char *stage_filepath,
                                              const char *prim_path)
{
  BKE_idtype_init();
  Collection *collection = BKE_id_new<Collection>(bmain, "UsdSource");
  CollectionImport *importer = BKE_collection_importer_add(collection, "IO_FH_usd");
  IDP_AddToGroup(importer->import_properties,
                 IDP_NewStringMaxSize(stage_filepath, 1024, "filepath"));
  IDP_AddToGroup(importer->import_properties,
                 IDP_NewStringMaxSize(prim_path, 1024, "prim_path_mask"));
  return collection;
}

/** Place \a collection in \a scene with an Empty that instances it. */
inline Object *add_usd_source_placement(Main *bmain, Scene *scene, Collection *collection)
{
  Object *empty = BKE_object_add_only_object(bmain, OB_EMPTY, "Empty");
  empty->transflag |= OB_DUPLICOLLECTION;
  empty->instance_collection = collection;
  BKE_collection_object_add(bmain, scene->master_collection, empty);
  return empty;
}

/**
 * Adopt a placeholder mesh for \a key into every placement of \a source in \a scene, as a
 * conversion job chunk would. \a create_fn makes the shared geometry on a cache miss. Without
 * \a material_key the mesh has no cached material.
 */
inline bool adopt_test_mesh_for_source(
    USDDirectDraw &provider,
    Scene *scene,
    const USDSourceKey &source,
    const GeometryCacheKey &key,
    const int current_frame,
    FunctionRef<GeometryData *()> create_fn = []() { return new GeometryData(); },
    const Span<float4x4> instance_transforms = {},
    const MaterialCacheKey *material_key = nullptr,
    FunctionRef<MaterialData()> create_material_fn = []() { return MaterialData(); })
{
  MeshData mesh;
  mesh.prim_path = key.prim_path;
  mesh.instance_transforms.extend(instance_transforms);
  return provider.adopt_mesh_for_source(scene,
                                        source,
                                        key,
                                        mesh,
                                        create_fn,
                                        material_key,
                                        create_material_fn,
                                        current_frame,
                                        key.time_code);
}

}  // namespace blender::draw::usd_direct

#endif
