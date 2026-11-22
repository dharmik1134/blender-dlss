/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export.hh"

#include <memory>

#include "fbx_export_anim.hh"
#include "fbx_export_scene.hh"
#include "fbx_export_skin.hh"
#include "fbx_export_transform.hh"

#include "BKE_blender_version.h"
#include "BKE_context.hh"
#include "BKE_lib_id.hh"
#include "BKE_report.hh"
#include "BKE_scene.hh"
#include "DEG_depsgraph_build.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_collection_types.h"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"
#include "ED_object.hh"
#include "IO_path_util.hh"

#include <fmt/format.h>
#define UFBXW_FMTLIB_IMPLEMENTATION
#include "ufbxw_fmtlib.h"

namespace blender::io::fbx {

static Depsgraph *create_export_depsgraph(Main *bmain,
                                          Scene *scene,
                                          ViewLayer *view_layer,
                                          const FBXExportParams &params)
{
  Depsgraph *deg = DEG_graph_new(bmain, scene, view_layer, params.evaluation_mode);
  if (params.collection[0]) {
    Collection *collection = reinterpret_cast<Collection *>(
        BKE_libblock_find_name(bmain, ID_GR, params.collection));
    if (!collection) {
      BKE_reportf(params.reports,
                  RPT_ERROR,
                  "FBX Export: Unable to find collection '%s'",
                  params.collection);
      DEG_graph_free(deg);
      return nullptr;
    }
    DEG_graph_build_from_collection(deg, collection);
  }
  else if (params.visible_objects_only) {
    DEG_graph_build_from_view_layer(deg);
  }
  else {
    DEG_graph_build_for_all_objects(deg);
  }
  return deg;
}

struct ObjectModeRestore {
  bContext *context;
  eObjectMode mode;

  explicit ObjectModeRestore(bContext *context)
      : context(context),
        mode(CTX_data_active_object(context) ? CTX_data_active_object(context)->mode :
                                               OB_MODE_OBJECT)
  {
  }
  ~ObjectModeRestore()
  {
    if (this->mode != OB_MODE_OBJECT) {
      ed::object::mode_set(this->context, this->mode);
    }
  }
};

void exporter_main(bContext *C, const FBXExportParams &params)
{
  Main *bmain = CTX_data_main(C);
  Scene *scene = CTX_data_scene(C);
  using DepsgraphPtr = std::unique_ptr<Depsgraph, decltype(&DEG_graph_free)>;
  DepsgraphPtr depsgraph(create_export_depsgraph(bmain, scene, CTX_data_view_layer(C), params),
                         DEG_graph_free);
  if (!depsgraph) {
    return;
  }
  ObjectModeRestore restore(C);
  if (!ed::object::mode_set(C, OB_MODE_OBJECT)) {
    if (restore.mode & OB_MODE_EDIT) {
      BKE_report(params.reports, RPT_ERROR, "FBX Export: Could not leave Edit Mode");
      return;
    }
    BKE_report(params.reports, RPT_WARNING, "FBX Export: Could not leave the current object mode");
  }
  BKE_scene_graph_update_tagged(depsgraph.get(), bmain);

  FbxExportContext ctx(bmain, depsgraph.get(), params);
  if (!ctx.fbx) {
    BKE_report(params.reports, RPT_ERROR, "FBX Export: Could not allocate the FBX scene");
    return;
  }
  /* Geometry is in Blender coordinates. FBX expresses units in centimeters. */
  ufbxw_scene_set_coordinate_axes(ctx.fbx,
                                  {UFBXW_COORDINATE_AXIS_POSITIVE_X,
                                   UFBXW_COORDINATE_AXIS_POSITIVE_Z,
                                   UFBXW_COORDINATE_AXIS_NEGATIVE_Y});
  ufbxw_scene_set_unit_scale_factor(ctx.fbx, 100.0 * scene->unit.scale_length);

  FbxHierarchyIterator iterator(ctx);
  iterator.collect();
  find_skin_armatures(ctx);
  create_export_nodes(ctx);
  export_transforms(ctx);
  export_object_data(ctx);
  if (params.export_animation) {
    export_animation(ctx, iterator);
  }

  ufbxw_save_info info = {};
  info.document_url = ufbxw_str(params.filepath);
  info.application_name = ufbxw_str("Blender (experimental FBX IO)");
  info.application_vendor = ufbxw_str("Blender Foundation");
  info.application_version = ufbxw_str(BKE_blender_version_string_compact());
  ufbxw_set_save_info(ctx.fbx, &info);

  ufbxw_prepare_scene(ctx.fbx, nullptr);
  ufbxw_validate_scene(ctx.fbx);

  ufbxw_save_opts opts = {};
  opts.format = params.ascii_format ? UFBXW_SAVE_FORMAT_ASCII : UFBXW_SAVE_FORMAT_BINARY;

  const std::string creator = fmt::format("Blender (ufbx_write) - {}.{}.{} - {}",
                                          ufbxw_version_major(UFBXW_VERSION),
                                          ufbxw_version_minor(UFBXW_VERSION),
                                          ufbxw_version_patch(UFBXW_VERSION),
                                          BKE_blender_version_string_compact());
  opts.enable_override_creator = true;
  opts.override_creator = ufbxw_str(creator.c_str());
  opts.debug_comments = params.ascii_format;
  opts.compression_level = 4;
  opts.ascii_float_format = UFBXW_ASCII_FLOAT_FORMAT_ROUND_TRIP;
  ufbxw_fmtlib_setup(&opts.ascii_formatter);
  ufbxw_error error = {};
  if (ufbxw_get_error(ctx.fbx, &error) ||
      !ufbxw_save_file(ctx.fbx, params.filepath, &opts, &error))
  {
    BKE_reportf(params.reports, RPT_ERROR, "FBX Export: %s", error.description);
    return;
  }
  if (params.texture_mode == eFBXTextureMode::Copy) {
    path_reference_copy(ctx.texture_copies);
  }
}

}  // namespace blender::io::fbx
