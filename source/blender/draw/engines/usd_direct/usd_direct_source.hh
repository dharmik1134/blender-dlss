/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_hash.hh"
#include "BLI_vector.hh"

#include "DNA_collection_types.h"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"

#include "usd_direct_system.hh"

struct Depsgraph;

namespace blender::draw::usd_direct {

/** Identifies one place a source is shown. A null owner is the scene-referenced placement. */
struct USDPlacementKey {
  USDSourceKey source;
  const Object *owner = nullptr;

  uint64_t hash() const
  {
    return get_default_hash(source, owner);
  }

  bool operator==(const USDPlacementKey &other) const
  {
    return source == other.source && owner == other.owner;
  }

  bool operator!=(const USDPlacementKey &other) const
  {
    return !(*this == other);
  }
};

int usd_import_purpose_bits_from_properties(const CollectionImport *importer);

/** Absolute stage path of a USD importer. Returns false for non-USD or empty paths. */
bool usd_collection_importer_stage_filepath(const Scene *scene,
                                            const CollectionImport *importer,
                                            char r_abs_stage_filepath[FILE_MAX]);

const char *usd_collection_importer_prim_path(const CollectionImport *importer);

/**
 * Uniform scale from stage units to the scene: the importer's Scale, times the stage's
 * \a meters_per_unit when Apply Unit Conversion Scale is on.
 */
float usd_collection_importer_root_scale(const CollectionImport *importer, double meters_per_unit);

/** Conversion settings for a Collection importer. Time mapping is per placement and not set. */
USDConversionSettings conversion_settings_from_source(const Scene &scene,
                                                      const Collection &collection);

/**
 * Placements of a scene: every visible Empty instancing a Collection with a USD importer, then
 * the scene's background Collection (null owner) when it has a USD importer.
 * Visibility comes from \a depsgraph when given, else from the Empty's viewport hide flag.
 */
Vector<USDPlacementKey> usd_scene_placements(Scene &scene, const Depsgraph *depsgraph);

}  // namespace blender::draw::usd_direct
