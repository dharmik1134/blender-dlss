/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edobj
 */

#include <fmt/format.h>

#include "BLI_fileops.hh"
#include "BLI_path_utils.hh"
#include "BLI_vector.hh"

#include "BLT_translation.hh"

#include "WM_api.hh"
#include "WM_types.hh"

#include "ED_object.hh"
#include "ED_screen.hh"

#include "DNA_modifier_types.h"
#include "DNA_windowmanager_types.h"

#include "BKE_bake_geometry_nodes_modifier.hh"
#include "BKE_context.hh"
#include "BKE_global.hh"
#include "BKE_lib_id.hh"
#include "BKE_library.hh"
#include "BKE_main.hh"
#include "BKE_modifier.hh"
#include "BKE_node_runtime.hh"
#include "BKE_packedFile.hh"
#include "BKE_path_templates.hh"
#include "BKE_report.hh"
#include "BKE_scene.hh"

#include "RNA_access.hh"
#include "RNA_define.hh"

#include "DEG_depsgraph.hh"

#include "MOD_nodes.hh"

#include "object_intern.hh"

#include "UI_interface.hh"
#include "UI_interface_layout.hh"

#include "CLG_log.h"

namespace blender {

namespace bake = bke::bake;

static CLG_LogRef LOG = {"nodes.export"};

namespace ed::object::nodes_export {

struct NodeExportRequest {
  Object *object;
  NodesModifierData *nmd;
  int export_id;
};

struct ExportGeometryNodesJob {
  wmWindowManager *wm;
  Main *bmain;
  Depsgraph *depsgraph;
  Scene *scene;
  Vector<NodeExportRequest> export_requests;
  wmOperator *op;
  std::string error_message;
};

enum class ExportFramesMode {
  /** Export only the current frame. */
  CurrentFrame,
  /** Export animation of the scene frame range. */
  SceneRange,
  /** Export animation of a custom frame range. */
  CustomRange,
};

static void request_exports_in_modifier_cache(ExportGeometryNodesJob &job)
{
  for (NodeExportRequest &request : job.export_requests) {
    nodes::geo_export::ModifierCache &cache = *request.nmd->runtime->export_cache;
    cache.requested_exports.add(request.export_id);
    /* Using #DEG_id_tag_update would tag this as user-modified which is not the case here and has
     * the issue that it invalidates simulation caches. */
    DEG_id_tag_update_for_side_effect_request(
        job.depsgraph, &request.object->id, ID_RECALC_GEOMETRY);
  }
}

static void clear_requested_exports_in_modifier_cache(ExportGeometryNodesJob &job)
{
  for (NodeExportRequest &request : job.export_requests) {
    nodes::geo_export::ModifierCache &cache = *request.nmd->runtime->export_cache;
    cache.requested_exports.clear();
  }
}

static std::pair<int, int> export_geometry_nodes_frame_range(const ExportGeometryNodesJob &job)
{
  const ExportFramesMode mode = ExportFramesMode(RNA_enum_get(job.op->ptr, "frames_mode"));
  switch (mode) {
    case ExportFramesMode::CurrentFrame:
      return {job.scene->r.cfra, job.scene->r.cfra};
    case ExportFramesMode::SceneRange:
      return {job.scene->r.sfra, job.scene->r.efra};
    case ExportFramesMode::CustomRange:
      return {RNA_int_get(job.op->ptr, "start_frame"), RNA_int_get(job.op->ptr, "end_frame")};
  }
  BLI_assert_unreachable();
  return {0, 0};
}

static void export_geometry_nodes_startjob(void *customdata, wmJobWorkerStatus *worker_status)
{
  ExportGeometryNodesJob &job = *static_cast<ExportGeometryNodesJob *>(customdata);
  G.is_rendering = true;
  G.is_break = false;

  const auto [export_start_frame, export_end_frame] = export_geometry_nodes_frame_range(job);
  const bool overwrite = RNA_boolean_get(job.op->ptr, "overwrite");

  worker_status->progress = 0.0f;
  worker_status->do_update = true;

  const int frames_to_export = export_end_frame - export_start_frame + 1;

  const float frame_step_size = 1.0f;
  const float progress_per_frame = frame_step_size / frames_to_export;
  const int old_frame = job.scene->r.cfra;
  /* Base path for relative file names. */
  const char *relbase = BKE_main_blendfile_path(job.bmain);

  for (float frame_f = export_start_frame; frame_f <= export_end_frame; frame_f += frame_step_size)
  {
    const SubFrame frame{frame_f};

    if (G.is_break || worker_status->stop) {
      break;
    }

    job.scene->r.cfra = frame.frame();
    job.scene->r.subframe = frame.subframe();

    request_exports_in_modifier_cache(job);

    BKE_scene_graph_update_for_newframe(job.depsgraph);

    clear_requested_exports_in_modifier_cache(job);

    CLOG_INFO(&LOG, "Exporting frame %d/%d", frame.frame(), frames_to_export);

    for (NodeExportRequest &request : job.export_requests) {
      NodesModifierData &nmd = *request.nmd;
      nodes::geo_export::ModifierCache &cache = *nmd.runtime->export_cache;
      nodes::geo_export::NodeExportCache *node_cache = cache.get_node_export_cache(
          request.export_id);
      if (node_cache == nullptr) {
        continue;
      }
      if (!node_cache->current_frame) {
        continue;
      }
      const nodes::geo_export::NodeExportCache::Frame &frame_cache = *node_cache->current_frame;
      if (frame_cache.frame != frame) {
        continue;
      }

      if (frame_cache.path.size() >= FILE_MAX) {
        job.error_message = "File path too long";
        continue;
      }
      char absolute_filepath[FILE_MAX];
      StringRef(frame_cache.path).copy_unsafe(absolute_filepath);
      BLI_path_abs(absolute_filepath, relbase);

      if (!overwrite) {
        if (BLI_access(absolute_filepath, F_OK) == 0) {
          /* File exists. */
          job.error_message = "File exists, overwrite disabled";
          continue;
        }
      }

      BLI_assert(frame_cache.exporter);
      const bool success = frame_cache.exporter->export_frame(
          absolute_filepath, frame_cache.data, job.bmain, job.op->reports, job.error_message);
      UNUSED_VARS(success);

      /* Reset cache after export. */
      node_cache->reset();
    }

    if (!job.error_message.empty()) {
      break;
    }

    worker_status->progress += progress_per_frame;
    worker_status->do_update = true;
  }

  job.scene->r.cfra = old_frame;
  DEG_time_tag_update(job.bmain);

  worker_status->progress = 1.0f;
  worker_status->do_update = true;
}

static void export_geometry_nodes_endjob(void *customdata)
{
  ExportGeometryNodesJob &job = *static_cast<ExportGeometryNodesJob *>(customdata);
  WM_locked_interface_set(job.wm, false);
  G.is_rendering = false;
  WM_main_add_notifier(NC_OBJECT | ND_MODIFIER, nullptr);
  WM_main_add_notifier(NC_NODE | ND_DISPLAY, nullptr);
  WM_main_add_notifier(NC_SPACE | ND_SPACE_VIEW3D | NS_VIEW3D_SHADING, nullptr);

  if (!job.error_message.empty()) {
    BKE_report(job.op->reports, RPT_ERROR, job.error_message.c_str());
  }
}

enum class ExportRequestsMode {
  /** Export all requests before returning from the function. */
  Sync,
  /** Start a parallel job and return before the export is done. */
  Async
};

static wmOperatorStatus start_export_job(bContext *C,
                                         Vector<NodeExportRequest> requests,
                                         wmOperator *op,
                                         const ExportRequestsMode mode)
{
  ExportGeometryNodesJob *job = MEM_new<ExportGeometryNodesJob>(__func__);
  job->wm = CTX_wm_manager(C);
  job->bmain = CTX_data_main(C);
  job->depsgraph = CTX_data_depsgraph_pointer(C);
  job->scene = CTX_data_scene(C);
  job->export_requests = std::move(requests);
  job->op = op;
  WM_locked_interface_set(job->wm, true);

  switch (mode) {
    case ExportRequestsMode::Sync: {
      wmJobWorkerStatus worker_status{};
      export_geometry_nodes_startjob(job, &worker_status);
      export_geometry_nodes_endjob(job);
      MEM_delete(job);
      return OPERATOR_FINISHED;
    }
    case ExportRequestsMode::Async: {
      wmJob *wm_job = WM_jobs_get(job->wm,
                                  CTX_wm_window(C),
                                  job->scene,
                                  "Exporting nodes...",
                                  WM_JOB_PROGRESS,
                                  WM_JOB_TYPE_EXPORT_GEOMETRY_NODES);

      WM_jobs_customdata_set(
          wm_job, job, [](void *job) { MEM_delete(static_cast<ExportGeometryNodesJob *>(job)); });
      WM_jobs_timer(wm_job, 0.1, NC_OBJECT | ND_MODIFIER, NC_OBJECT | ND_MODIFIER);
      WM_jobs_callbacks(
          wm_job, export_geometry_nodes_startjob, nullptr, nullptr, export_geometry_nodes_endjob);

      WM_jobs_start(CTX_wm_manager(C), wm_job);
      WM_event_add_modal_handler(C, op);
      return OPERATOR_RUNNING_MODAL;
    }
  }

  return OPERATOR_CANCELLED;
}

static Vector<NodeExportRequest> export_single_node_gather_export_request(bContext *C,
                                                                          wmOperator *op)
{
  Main *bmain = CTX_data_main(C);
  Scene *scene = CTX_data_scene(C);
  Object *object = reinterpret_cast<Object *>(
      WM_operator_properties_id_lookup_from_name_or_session_uid(bmain, op->ptr, ID_OB));
  if (object == nullptr) {
    return {};
  }
  std::string modifier_name = RNA_string_get(op->ptr, "modifier_name");
  ModifierData *md = BKE_modifiers_findby_name(object, modifier_name.c_str());
  if (md == nullptr) {
    return {};
  }
  NodesModifierData &nmd = *reinterpret_cast<NodesModifierData *>(md);
  if (!nmd.node_group || ID_MISSING(nmd.node_group)) {
    return {};
  }
  if (!BKE_modifier_is_enabled(scene, md, eModifierMode_Realtime)) {
    BKE_report(op->reports, RPT_ERROR, "Modifier containing the node is disabled");
    return {};
  }

  const int export_id = RNA_int_get(op->ptr, "export_id");
  const bNode *node = nmd.node_group->find_nested_node(export_id);
  if (node == nullptr) {
    return {};
  }

  NodeExportRequest request;
  request.object = object;
  request.nmd = &nmd;
  request.export_id = export_id;

  Vector<NodeExportRequest> requests;
  requests.append(std::move(request));
  return requests;
}

static wmOperatorStatus export_single_node_invoke(bContext *C,
                                                  wmOperator *op,
                                                  const wmEvent *event)
{
  RNA_boolean_set(op->ptr, "execute_async", true);
  return WM_operator_props_popup_confirm_ex(
      C, op, event, std::nullopt, /*confirm_text=*/IFACE_("Export"), /*cancel_default=*/true);
}

static wmOperatorStatus export_single_node_exec(bContext *C, wmOperator *op)
{
  Vector<NodeExportRequest> requests = export_single_node_gather_export_request(C, op);
  if (requests.is_empty()) {
    return OPERATOR_CANCELLED;
  }

  const ExportRequestsMode mode = RNA_boolean_get(op->ptr, "execute_async") ?
                                      ExportRequestsMode::Async :
                                      ExportRequestsMode::Sync;
  return start_export_job(C, std::move(requests), op, mode);
}

static wmOperatorStatus export_single_node_modal(bContext *C,
                                                 wmOperator * /*op*/,
                                                 const wmEvent * /*event*/)
{
  if (!WM_jobs_has_running(
          CTX_wm_manager(C), CTX_data_scene(C), WM_JOB_TYPE_EXPORT_GEOMETRY_NODES))
  {
    return OPERATOR_FINISHED | OPERATOR_PASS_THROUGH;
  }
  return OPERATOR_PASS_THROUGH;
}

static void single_export_operator_props(wmOperatorType *ot)
{
  static EnumPropertyItem frames_mode_items[] = {
      {int(ExportFramesMode::CurrentFrame),
       "CURRENT_FRAME",
       0,
       "Current Frame",
       "Export only the current frame"},
      {int(ExportFramesMode::SceneRange),
       "SCENE_RANGE",
       0,
       "Scene Range",
       "Export animation of the scene frame range"},
      {int(ExportFramesMode::CustomRange),
       "CUSTOM_RANGE",
       0,
       "Custom Range",
       "Export animation of a custom frame range"},
      {0, nullptr, 0, nullptr, nullptr},
  };

  WM_operator_properties_id_lookup(ot, false);

  PropertyRNA *prop;
  prop = RNA_def_string(ot->srna,
                        "modifier_name",
                        nullptr,
                        0,
                        "Modifier Name",
                        "Name of the modifier that contains the node");
  RNA_def_property_flag(prop, PROP_HIDDEN);
  prop = RNA_def_int(ot->srna,
                     "export_id",
                     0,
                     0,
                     INT32_MAX,
                     "Export ID",
                     "Nested node id of the node",
                     0,
                     INT32_MAX);
  RNA_def_property_flag(prop, PROP_HIDDEN);
  prop = RNA_def_boolean(ot->srna,
                         "execute_async",
                         false,
                         "Execute Async",
                         "Execute asynchronously as a modal operator");
  RNA_def_property_flag(prop, PROP_HIDDEN);

  RNA_def_enum(ot->srna,
               "frames_mode",
               frames_mode_items,
               int(ExportFramesMode::CurrentFrame),
               "Frames Mode",
               "Mode of selecting frames to export");
  RNA_def_int(ot->srna,
              "start_frame",
              1,
              INT_MIN,
              INT_MAX,
              "Start Frame",
              "Start frame used for custom frame range",
              INT_MIN,
              INT_MAX);
  RNA_def_int(ot->srna,
              "end_frame",
              250,
              INT_MIN,
              INT_MAX,
              "End Frame",
              "End frame used for custom frame range",
              INT_MIN,
              INT_MAX);

  prop = RNA_def_boolean(
      ot->srna, "overwrite", false, "Overwrite", "Allow overwriting existing files");
  RNA_def_property_flag(prop, PROP_SKIP_SAVE);
}

static void single_export_operator_ui(bContext * /*C*/, wmOperator *op)
{
  ui::Layout &layout = *op->layout;

  layout.use_property_split_set(true);
  layout.use_property_decorate_set(false);

  {
    ui::Layout &row = layout.row(true);
    row.use_property_split_set(false);
    row.prop(op->ptr, "frames_mode", ui::ITEM_R_EXPAND, std::nullopt, ICON_NONE);
  }

  const ExportFramesMode mode = ExportFramesMode(RNA_enum_get(op->ptr, "frames_mode"));
  if (mode == ExportFramesMode::CustomRange) {
    ui::Layout &row = layout.row(true);
    row.use_property_split_set(false);
    row.prop(op->ptr, "start_frame", UI_ITEM_NONE, std::nullopt, ICON_NONE);
    row.prop(op->ptr, "end_frame", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  }

  layout.prop(op->ptr, "overwrite", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

void OBJECT_OT_geometry_node_export_single(wmOperatorType *ot)
{
  ot->name = "Export Geometry Node";
  ot->description = "Export a single node";
  ot->idname = "OBJECT_OT_geometry_node_export_single";
  ot->flag = OPTYPE_REGISTER;

  ot->invoke = export_single_node_invoke;
  ot->exec = export_single_node_exec;
  ot->modal = export_single_node_modal;
  ot->poll = ED_operator_object_active_editable;
  ot->ui = single_export_operator_ui;

  single_export_operator_props(ot);
}

}  // namespace ed::object::nodes_export

}  // namespace blender
