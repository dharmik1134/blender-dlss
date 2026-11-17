/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BKE_bake_geometry_nodes_modifier.hh"
#include "BKE_node_socket_value.hh"

#include "DNA_modifier_types.h"
#include "DNA_node_types.h"

#include "RNA_access.hh"

#include "FN_lazy_function.hh"

#include "NOD_geometry_nodes_lazy_function.hh"

namespace blender {

struct NodesModifierData;
struct SpaceNode;
struct Object;

namespace nodes {

/** Contextual data for the export node UI. */
struct ExportDrawContext {
  const bNode *node;
  int nested_node_id;
  SpaceNode *snode;
  const Object *object;
  const NodesModifierData *nmd;
  bool is_exportable_in_current_context;
};

[[nodiscard]] bool get_export_draw_context(const bContext *C,
                                           const bNode &node,
                                           ExportDrawContext &r_ctx);

void draw_common_export_settings(bContext *C, ExportDrawContext &ctx, ui::Layout &layout);
void draw_export_button_row(const ExportDrawContext &ctx,
                            ui::Layout &layout,
                            bool is_in_sidebar = false);

/** Common lazy function for export functions. */
class LazyFunctionForExportNode : public LazyFunction {
 public:
  using Exporter = bke::bake::NodeDataExporter;

 protected:
  const bNode &node_;
  int path_index;
  int data_index;

 public:
  LazyFunctionForExportNode(const bNode &node) : node_(node) {}

  /* Note: input usage should be set to lf::ValueUsage::Maybe so that input data is only calculated
   * when the export node itself is requested and in turn requests that input data. */
  int add_input(const UString identifier,
                GeometryNodesLazyFunctionGraphInfo &lf_graph_info,
                const lf::ValueUsage usage = lf::ValueUsage::Maybe)
  {
    const bNodeSocket *socket = node_.input_by_identifier(identifier);
    BLI_assert(socket);
    const int lf_index = inputs_.append_and_get_index_as(
        socket->identifier_ustr().c_str(), CPPType::get<bke::SocketValueVariant>(), usage);
    lf_graph_info.mapping.lf_index_by_bsocket[socket->index_in_tree()] = lf_index;
    return lf_index;
  }

  void execute_impl(lf::Params &params, const lf::Context &context) const final
  {
    GeoNodesUserData &user_data = *static_cast<GeoNodesUserData *>(context.user_data);
    if (!user_data.call_data->export_params) {
      this->set_default_outputs(params);
      return;
    }
    std::optional<FoundNestedNodeID> found_id = find_nested_node_id(user_data, node_.identifier);
    if (!found_id) {
      this->set_default_outputs(params);
      return;
    }
    if (found_id->is_in_loop || found_id->is_in_closure) {
      /* Unsupported node context, ignore. */
      this->ignore(params);
      return;
    }
    ExportNodeBehavior *behavior = user_data.call_data->export_params->get(found_id->id);
    if (!behavior) {
      this->set_default_outputs(params);
      return;
    }
    if (std::get_if<geo_export::Ignore>(&behavior->behavior)) {
      this->ignore(params);
    }
    else if (auto *info = std::get_if<geo_export::Export>(&behavior->behavior)) {
      this->store(params, *info);
    }
    else {
      BLI_assert_unreachable();
    }
  }

  void set_default_outputs(lf::Params &params) const
  {
    set_default_remaining_node_outputs(params, node_);
  }

  void ignore(lf::Params &params) const
  {
    /* Nothing to do. */
    this->set_default_outputs(params);
  }

  void store(lf::Params &params, const geo_export::Export &info) const
  {
    std::string *path = params.try_get_input_data_ptr_or_request<std::string>(path_index);
    bke::SocketValueVariant *data =
        params.try_get_input_data_ptr_or_request<bke::SocketValueVariant>(data_index);
    Exporter *exporter = this->try_get_exporter_or_request(params);
    if (!path || !data || !exporter) {
      /* Wait for requested inputs. */
      return;
    }
    info.store_fn(std::move(*path), std::move(*data), exporter);
  }

  virtual Exporter *try_get_exporter_or_request(lf::Params &params) const = 0;
};

/** Common lazy function for node socket usage in export nodes. */
class LazyFunctionForExportInputsUsage : public LazyFunction {
 private:
  const bNode &node_;

 public:
  LazyFunctionForExportInputsUsage(const bNode &node) : node_(node)
  {
    debug_name_ = "Export Inputs Usage";
    /* Only one output is needed, all node inputs get mapped to this.
     * Either all inputs are used or none of them. */
    outputs_.append_as("Used", CPPType::get<bool>());
  }

  void execute_impl(lf::Params &params, const lf::Context &context) const override
  {
    GeoNodesUserData &user_data = *static_cast<GeoNodesUserData *>(context.user_data);
    if (!user_data.call_data->export_params) {
      this->set_default_outputs(params);
      return;
    }
    std::optional<FoundNestedNodeID> found_id = find_nested_node_id(user_data, node_.identifier);
    if (!found_id) {
      this->set_default_outputs(params);
      return;
    }
    if (found_id->is_in_loop || found_id->is_in_closure) {
      /* Unsupported node context, ignore. */
      this->set_default_outputs(params);
      return;
    }
    ExportNodeBehavior *behavior = user_data.call_data->export_params->get(found_id->id);
    if (!behavior) {
      this->set_default_outputs(params);
      return;
    }
    const bool need_inputs = std::holds_alternative<geo_export::Export>(behavior->behavior);
    params.set_output(0, need_inputs);
  }

  void set_default_outputs(lf::Params &params) const
  {
    params.set_output(0, false);
  }
};

}  // namespace nodes
}  // namespace blender
