/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup RNA
 */

#include "RNA_define.hh"
#include "RNA_enum_types.hh"

#include "rna_internal.hh"

#include "WM_types.hh"

#ifdef RNA_RUNTIME

#  include "DNA_ID_enums.h"
#  include "DNA_collection_types.h"
#  include "DNA_object_types.h"
#  include "DNA_scene_types.h"
#  include "DNA_usd_types.h"

#  include "DEG_depsgraph.hh"

#  include "WM_api.hh"

#  include "usd_api_hook.hh"

namespace blender {

using namespace io::usd;

static std::optional<std::string> rna_USDTimeMapping_path(const PointerRNA *ptr)
{
  if (ptr->owner_id == nullptr || ptr->data == nullptr) {
    return std::nullopt;
  }

  const USDTimeMapping *time_mapping = static_cast<const USDTimeMapping *>(ptr->data);

  switch (GS(ptr->owner_id->name)) {
    case ID_OB: {
      const Object *object = reinterpret_cast<const Object *>(ptr->owner_id);
      if (&object->usd_time_mapping == time_mapping) {
        return "usd_time_mapping";
      }
      break;
    }
    case ID_GR: {
      const Collection *collection = reinterpret_cast<const Collection *>(ptr->owner_id);
      if (collection->importer && &collection->importer->time_mapping == time_mapping) {
        return "importer.time_mapping";
      }
      break;
    }
    default:
      break;
  }

  return std::nullopt;
}

static void rna_USDTimeMapping_update(Main * /*bmain*/, Scene * /*scene*/, PointerRNA *ptr)
{
  ID *owner_id = ptr->owner_id;
  if (owner_id == nullptr) {
    return;
  }

  if (ELEM(GS(owner_id->name), ID_OB, ID_GR)) {
    DEG_id_tag_update(owner_id, ID_RECALC_GEOMETRY);
  }
  /* USD Direct resamples animated prims at the remapped time on the next viewport draw, so only
   * a redraw is needed. Unlike an RNA `noteflag`, which references the owner ID, a null reference
   * is not filtered out by the window manager for #NC_SPACE notifiers. */
  WM_main_add_notifier(NC_SPACE | ND_SPACE_VIEW3D, nullptr);
}

static StructRNA *rna_USDHook_refine(PointerRNA *ptr)
{
  USDHook *hook = static_cast<USDHook *>(ptr->data);
  return (hook->rna_ext.srna) ? hook->rna_ext.srna : RNA_USDHook;
}

static bool rna_USDHook_unregister(Main * /*bmain*/, StructRNA *type)
{
  USDHook *hook = static_cast<USDHook *>(RNA_struct_blender_type_get(type));

  if (hook == nullptr) {
    return false;
  }

  /* free RNA data referencing this */
  RNA_struct_free_extension(type, &hook->rna_ext);
  RNA_struct_free(&RNA_blender_rna_get(), type);

  WM_main_add_notifier(NC_WINDOW, nullptr);

  /* unlink Blender-side data */
  USD_unregister_hook(hook);

  return true;
}

static StructRNA *rna_USDHook_register(Main *bmain,
                                       ReportList *reports,
                                       void *data,
                                       const char *identifier,
                                       StructValidateFunc validate,
                                       StructCallbackFunc call,
                                       StructFreeFunc free)
{
  const char *error_prefix = "Registering USD hook class:";
  USDHook dummy_hook{};

  /* setup dummy type info to store static properties in */
  PointerRNA dummy_hook_ptr = RNA_pointer_create_discrete(nullptr, RNA_USDHook, &dummy_hook);

  /* validate the python class */
  if (validate(&dummy_hook_ptr, data, nullptr) != 0) {
    return nullptr;
  }

  if (strlen(identifier) >= sizeof(dummy_hook.idname)) {
    BKE_reportf(reports,
                RPT_ERROR,
                "%s '%s' is too long, maximum length is %d",
                error_prefix,
                identifier,
                int(sizeof(dummy_hook.idname)));
    return nullptr;
  }

  /* check if we have registered this hook before, and remove it */
  if (USDHook *hook = USD_find_hook_name(dummy_hook.idname)) {
    BKE_reportf(reports,
                RPT_INFO,
                "%s '%s', bl_idname '%s' has been registered before, unregistering previous",
                error_prefix,
                identifier,
                dummy_hook.idname);

    StructRNA *srna = hook->rna_ext.srna;
    if (!rna_USDHook_unregister(bmain, srna)) {
      BKE_reportf(reports,
                  RPT_ERROR,
                  "%s '%s', bl_idname '%s' %s",
                  error_prefix,
                  identifier,
                  dummy_hook.idname,
                  "could not be unregistered");
      return nullptr;
    }
  }

  /* create a new KeyingSetInfo type */
  auto hook = std::make_unique<USDHook>();
  *hook = dummy_hook;

  /* set RNA-extensions info */
  hook->rna_ext.srna = RNA_def_struct_ptr(&RNA_blender_rna_get(), hook->idname, RNA_USDHook);
  hook->rna_ext.data = data;
  hook->rna_ext.call = call;
  hook->rna_ext.free = free;
  RNA_struct_blender_type_set(hook->rna_ext.srna, hook.get());

  /* add and register with other info as needed */
  StructRNA *srna = hook->rna_ext.srna;
  USD_register_hook(std::move(hook));

  WM_main_add_notifier(NC_WINDOW, nullptr);

  /* return the struct-rna added */
  return srna;
}

}  // namespace blender

#else

#  include "DNA_usd_types.h"

namespace blender {

static void rna_def_usd_time_mapping(BlenderRNA *brna)
{
  StructRNA *srna;
  PropertyRNA *prop;

  static const EnumPropertyItem mapping_mode_items[] = {
      {USD_TIME_MAPPING_MODE_FRAME, "FRAME", 0, "Frame", "Map scene frames to USD frames"},
      {USD_TIME_MAPPING_MODE_SECONDS,
       "SECONDS",
       0,
       "Seconds",
       "Map scene frames to seconds using the scene frame rate"},
      {0, nullptr, 0, nullptr, nullptr},
  };

  srna = RNA_def_struct(brna, "USDTimeMapping", nullptr);
  RNA_def_struct_sdna(srna, "USDTimeMapping");
  RNA_def_struct_ui_text(srna, "USD Time Mapping", "Timeline mapping settings for USD playback");
  RNA_def_struct_path_func(srna, "rna_USDTimeMapping_path");

  prop = RNA_def_property(srna, "mapping_mode", PROP_ENUM, PROP_NONE);
  RNA_def_property_enum_sdna(prop, nullptr, "mode");
  RNA_def_property_enum_items(prop, mapping_mode_items);
  RNA_def_property_ui_text(prop, "Mapping Mode", "How Blender timeline frames map to USD time");
  RNA_def_property_update(prop, 0, "rna_USDTimeMapping_update");

  prop = RNA_def_property(srna, "frame_offset", PROP_FLOAT, PROP_TIME);
  RNA_def_property_float_sdna(prop, nullptr, "frame_offset");
  RNA_def_property_ui_text(prop, "Frame Offset", "Additive USD frame/time offset");
  RNA_def_property_update(prop, 0, "rna_USDTimeMapping_update");

  prop = RNA_def_property(srna, "speed", PROP_FLOAT, PROP_NONE);
  RNA_def_property_float_sdna(prop, nullptr, "speed");
  RNA_def_property_ui_range(prop, -100.0f, 100.0f, 1, 3);
  RNA_def_property_ui_text(prop, "Speed", "Playback-rate multiplier for USD time");
  RNA_def_property_update(prop, 0, "rna_USDTimeMapping_update");

  prop = RNA_def_property(srna, "override_frame", PROP_FLOAT, PROP_TIME);
  RNA_def_property_float_sdna(prop, nullptr, "override_frame");
  RNA_def_property_ui_text(prop, "Override Frame", "Explicit USD frame/time to sample");
  RNA_def_property_update(prop, 0, "rna_USDTimeMapping_update");

  prop = RNA_def_property(srna, "use_override", PROP_BOOLEAN, PROP_NONE);
  RNA_def_property_boolean_sdna(prop, nullptr, "flag", USD_TIME_MAPPING_USE_OVERRIDE);
  RNA_def_property_ui_text(prop, "Override Frame", "Use the explicit override frame/time");
  RNA_def_property_update(prop, 0, "rna_USDTimeMapping_update");
}

static void rna_def_usd_hook(BlenderRNA *brna)
{
  StructRNA *srna;
  PropertyRNA *prop;

  srna = RNA_def_struct(brna, "USDHook", nullptr);
  RNA_def_struct_ui_text(srna, "USD Hook", "Defines callback functions to extend USD IO");
  RNA_def_struct_sdna(srna, "USDHook");
  RNA_def_struct_refine_func(srna, "rna_USDHook_refine");
  RNA_def_struct_register_funcs(srna, "rna_USDHook_register", "rna_USDHook_unregister", nullptr);

  ///* Properties --------------------- */

  RNA_define_verify_sdna(false); /* not in sdna */

  prop = RNA_def_property(srna, "bl_idname", PROP_STRING, PROP_NONE);
  RNA_def_property_string_sdna(prop, nullptr, "idname");
  RNA_def_property_flag(prop, PROP_REGISTER);
  RNA_def_property_ui_text(prop, "ID Name", "");

  prop = RNA_def_property(srna, "bl_label", PROP_STRING, PROP_NONE);
  RNA_def_property_string_sdna(prop, nullptr, "name");
  RNA_def_property_ui_text(prop, "UI Name", "");
  RNA_def_struct_name_property(srna, prop);
  RNA_def_property_flag(prop, PROP_REGISTER);

  prop = RNA_def_property(srna, "bl_description", PROP_STRING, PROP_NONE);
  RNA_def_property_string_sdna(prop, nullptr, "description");
  RNA_def_property_string_maxlength(prop, RNA_DYN_DESCR_MAX); /* else it uses the pointer size! */
  RNA_def_property_flag(prop, PROP_REGISTER_OPTIONAL);
  RNA_def_property_ui_text(prop, "Description", "A short description of the USD hook");
}

/* --- */

void RNA_def_usd(BlenderRNA *brna)
{
  rna_def_usd_time_mapping(brna);
  rna_def_usd_hook(brna);
}

}  // namespace blender

#endif
