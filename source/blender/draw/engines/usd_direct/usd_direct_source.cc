/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_direct_source.hh"

#include "BLI_path_utils.hh"
#include "BLI_string.hh"

#include "BKE_collection.hh"
#include "BKE_global.hh"
#include "BKE_idprop.hh"
#include "BKE_library.hh"
#include "BKE_main.hh"
#include "BKE_object.hh"
#include "BKE_scene.hh"

#include "DEG_depsgraph_query.hh"

namespace blender::draw::usd_direct {

static const char *idprop_string_or_empty(const IDProperty *group, const StringRef name)
{
  if (group == nullptr) {
    return "";
  }
  const IDProperty *prop = IDP_GetPropertyTypeFromGroup(group, name, IDP_STRING);
  return prop != nullptr ? IDP_string_get(prop) : "";
}

static bool is_usd_importer(const CollectionImport *importer)
{
  return importer != nullptr && STREQ(importer->fh_idname, "IO_FH_usd");
}

static const char *blend_basepath_for_id(const ID &id)
{
  if (id.lib != nullptr) {
    return BKE_main_blendfile_path_from_library(*id.lib);
  }
  if (G_MAIN != nullptr) {
    return BKE_main_blendfile_path_from_global();
  }
  return "";
}

int usd_import_purpose_bits_from_properties(const CollectionImport *importer)
{
  return importer->display_purpose != 0 ? importer->display_purpose : USD_DIRECT_PURPOSE_RENDER;
}

static bool importer_stage_filepath(const char *basepath,
                                    const CollectionImport *importer,
                                    char r_abs_stage_filepath[FILE_MAX])
{
  if (!is_usd_importer(importer)) {
    return false;
  }
  const char *filepath = idprop_string_or_empty(importer->import_properties, "filepath");
  if (filepath[0] == '\0') {
    return false;
  }
  BLI_strncpy(r_abs_stage_filepath, filepath, FILE_MAX);
  BLI_path_abs(r_abs_stage_filepath, basepath);
  return r_abs_stage_filepath[0] != '\0';
}

bool usd_collection_importer_stage_filepath(const Scene *scene,
                                            const CollectionImport *importer,
                                            char r_abs_stage_filepath[FILE_MAX])
{
  if (scene == nullptr) {
    return false;
  }
  return importer_stage_filepath(blend_basepath_for_id(scene->id), importer, r_abs_stage_filepath);
}

const char *usd_collection_importer_prim_path(const CollectionImport *importer)
{
  if (importer == nullptr) {
    return "";
  }
  return idprop_string_or_empty(importer->import_properties, "prim_path_mask");
}

float usd_collection_importer_root_scale(const CollectionImport *importer,
                                         const double meters_per_unit)
{
  const IDProperty *group = importer != nullptr ? importer->import_properties : nullptr;
  if (group == nullptr) {
    /* Operator defaults: Scale 1, unit conversion on. */
    return float(meters_per_unit);
  }
  const IDProperty *scale_prop = IDP_GetPropertyFromGroup(group, "scale");
  const IDProperty *apply_prop = IDP_GetPropertyFromGroup(group, "apply_unit_conversion_scale");
  const float scale = scale_prop != nullptr ? IDP_coerce_to_float_or_zero(scale_prop) : 1.0f;
  const bool apply_unit_conversion = apply_prop == nullptr ||
                                     IDP_coerce_to_int_or_zero(apply_prop) != 0;
  return apply_unit_conversion ? scale * float(meters_per_unit) : scale;
}

USDConversionSettings conversion_settings_from_source(const Scene & /*scene*/,
                                                      const Collection &collection)
{
  USDConversionSettings result;
  const CollectionImport *importer = collection.importer;
  if (!is_usd_importer(importer)) {
    return result;
  }

  char abs_stage_path[FILE_MAX];
  if (importer_stage_filepath(blend_basepath_for_id(collection.id), importer, abs_stage_path)) {
    result.stage_filepath = abs_stage_path;
  }
  result.stage_prim_path = usd_collection_importer_prim_path(importer);
  result.purpose_bits = usd_import_purpose_bits_from_properties(importer);
  result.draw_mode = importer->draw_mode;
  result.enabled = (importer->flag & IO_HANDLER_USD_DISPLAY_DISABLED) == 0 &&
                   !result.stage_filepath.empty();
  result.auto_update = (importer->flag & IO_HANDLER_USD_AUTO_UPDATE) != 0;
  return result;
}

Vector<USDPlacementKey> usd_scene_placements(Scene &scene, const Depsgraph *depsgraph)
{
  Vector<USDPlacementKey> placements;
  FOREACH_SCENE_OBJECT_BEGIN (&scene, object) {
    if (object->type != OB_EMPTY || (object->transflag & OB_DUPLICOLLECTION) == 0 ||
        object->instance_collection == nullptr ||
        !is_usd_importer(object->instance_collection->importer))
    {
      continue;
    }
    if (depsgraph != nullptr) {
      const Object *eval_object = DEG_get_evaluated(depsgraph, object);
      if (eval_object == nullptr || (BKE_object_visibility(eval_object, DAG_EVAL_VIEWPORT) &
                                     (OB_VISIBLE_SELF | OB_VISIBLE_INSTANCES)) == 0)
      {
        continue;
      }
    }
    else if (object->visibility_flag & OB_HIDE_VIEWPORT) {
      continue;
    }
    placements.append({{object->instance_collection}, object});
  }
  FOREACH_SCENE_OBJECT_END;
  /* The scene-referenced Collection is shown whether or not it is linked into the scene. */
  if (scene.usd_background_collection != nullptr &&
      is_usd_importer(scene.usd_background_collection->importer))
  {
    placements.append({{scene.usd_background_collection}, nullptr});
  }
  return placements;
}

}  // namespace blender::draw::usd_direct
