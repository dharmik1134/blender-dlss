/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <fmt/format.h>

#include "BKE_bake_values.hh"
#include "BKE_context.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "ED_node.hh"

#include "RNA_access.hh"
#include "RNA_prototypes.hh"

#include "MOD_nodes.hh"

#include "NOD_geo_export.hh"

#include "WM_api.hh"

#include "node_geometry_util.hh"

namespace blender {

namespace nodes::node_geo_export_test_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.use_custom_socket_order();
  b.allow_any_socket_order();

  b.add_default_layout();

  // const bNodeTree *ntree = b.tree_or_null();
  const bNode *node = b.node_or_null();
  if (!node) {
    return;
  }

  b.add_input<decl::String>("Path"_ustr).subtype(PROP_FILEPATH).optional_label();
  b.add_input<decl::Geometry>("Geometry"_ustr);
}

static void node_operators()
{
  // socket_items::ops::make_common_operators<BakeItemsAccessor>();
}

static void node_layout(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  ExportDrawContext ctx;
  const bNode &node = *static_cast<const bNode *>(ptr->data);
  if (!get_export_draw_context(C, node, ctx)) {
    return;
  }
  layout.active_set(ctx.is_exportable_in_current_context);
  ui::Layout &col = layout.column(false);
  draw_export_button_row(ctx, col);
}

static void node_layout_ex(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  ExportDrawContext ctx;
  const bNode &node = *static_cast<const bNode *>(ptr->data);
  if (!get_export_draw_context(C, node, ctx)) {
    return;
  }

  layout.active_set(ctx.is_exportable_in_current_context);

  {
    ui::Layout &col = layout.column(false);

    draw_export_button_row(ctx, col, true);
  }

  draw_common_export_settings(C, ctx, layout);
}

// void exec_ignore(GeoNodeExecParams params)
// {
//   /* Nothing to do. */
//   params.set_default_remaining_outputs();
// }

// void exec_store(GeoNodeExecParams params, const geo_export::Export &info)
// {
//   std::string path = params.extract_input<std::string>("Path"_ustr);
//   GeometrySet geometry = params.extract_input<GeometrySet>("Geometry"_ustr);
//   info.store_fn(std::move(path), std::move(geometry));
// }

// static void node_geo_exec(GeoNodeExecParams params)
// {
//   const bNode &node = params.node();
//   GeoNodesUserData &user_data = *params.user_data();
//   // GeoNodesLocalUserData &local_user_data = *params.local_user_data();
//   if (!user_data.call_data->self_object()) {
//     /* The self object is currently required for generating anonymous attribute names. */
//     params.set_default_remaining_outputs();
//     return;
//   }
//   if (!user_data.call_data->export_params) {
//     params.set_default_remaining_outputs();
//     return;
//   }
//   std::optional<FoundNestedNodeID> found_id = find_nested_node_id(user_data, node.identifier);
//   if (!found_id) {
//     params.set_default_remaining_outputs();
//     return;
//   }
//   if (found_id->is_in_loop || found_id->is_in_closure) {
//     /* Unsupported node context, ignore. */
//     exec_ignore(params);
//     return;
//   }
//   ExportNodeBehavior *behavior = user_data.call_data->export_params->get(found_id->id);
//   if (!behavior) {
//     params.set_default_remaining_outputs();
//     return;
//   }
//   if (std::get_if<geo_export::Ignore>(&behavior->behavior)) {
//     exec_ignore(params);
//   }
//   else if (auto *info = std::get_if<geo_export::Export>(&behavior->behavior)) {
//     exec_store(params, *info);
//   }
//   else {
//     BLI_assert_unreachable();
//   }
// }

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeExportTest"_ustr);
  ntype.ui_name = "Export Test";
  ntype.ui_description = "Export input data to files";
  ntype.nclass = NODE_CLASS_OUTPUT;
  ntype.declare = node_declare;
  ntype.draw_buttons = node_layout;
  ntype.draw_buttons_ex = node_layout_ex;
  ntype.register_operators = node_operators;
  // ntype.geometry_node_execute = node_geo_exec;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace nodes::node_geo_export_test_cc

namespace nodes {

bool get_export_draw_context(const bContext *C, const bNode &node, ExportDrawContext &r_ctx)
{
  r_ctx.node = &node;
  r_ctx.snode = CTX_wm_space_node(C);
  if (!r_ctx.snode) {
    return false;
  }
  std::optional<ed::space_node::ObjectAndModifier> object_and_modifier =
      ed::space_node::get_geometry_nodes_modifier_for_node_editor(*r_ctx.snode);
  if (!object_and_modifier) {
    return false;
  }
  r_ctx.object = object_and_modifier->object;
  r_ctx.nmd = object_and_modifier->nmd;
  const std::optional<FoundNestedNodeID> export_id = ed::space_node::find_nested_node_id_in_root(
      *r_ctx.snode, *r_ctx.node);
  if (!export_id) {
    return false;
  }
  r_ctx.nested_node_id = export_id->id;
  r_ctx.is_exportable_in_current_context = !export_id->is_in_loop && !export_id->is_in_closure;

  // TODO gather parameters
  // const Scene *scene = CTX_data_scene(C);
  // r_ctx.frame_range = bke::bake::get_node_bake_frame_range(
  //     *scene, *r_ctx.object, *r_ctx.nmd, r_ctx.bake->id);
  // r_ctx.export_still = node.type_legacy == GEO_NODE_BAKE &&
  //                    r_ctx.bake->bake_mode == NODES_MODIFIER_BAKE_MODE_STILL;

  return true;
}

void draw_export_button_row(const ExportDrawContext &ctx,
                            ui::Layout &layout,
                            const bool /*is_in_sidebar*/)
{
  ui::Layout &col = layout.column(true);
  ui::Layout &row = col.row(true);
  {
    const char *export_label = IFACE_("Export");

    PointerRNA ptr = row.op("OBJECT_OT_geometry_node_export_single",
                            export_label,
                            ICON_NONE,
                            wm::OpCallContext::InvokeDefault,
                            UI_ITEM_NONE);
    WM_operator_properties_id_lookup_set_from_id(&ptr, &ctx.object->id);
    RNA_string_set(&ptr, "modifier_name", ctx.nmd->modifier.name);
    RNA_int_set(&ptr, "export_id", ctx.nested_node_id);
  }
}

void draw_common_export_settings(bContext *C, ExportDrawContext &ctx, ui::Layout &layout)
{
  layout.use_property_split_set(true);
  layout.use_property_decorate_set(false);

  // ui::Layout &settings_col = layout.column(false);
}

namespace node_geo_export_cc {

/* Note: Export nodes need a specialized lazy function because
 * 1. They need to be marked as a possible side effect node by the lazy function builder.
 * 2. They need to execute even without any "required" outputs, which the generic lazy function
 * does not allow.
 */

class LazyFunctionForExportNode final : public LazyFunction {
  const bNode &node_;

 public:
  LazyFunctionForExportNode(const bNode &node, GeometryNodesLazyFunctionGraphInfo &lf_graph_info)
      : node_(node)
  {
    debug_name_ = "Export";

    MutableSpan<int> lf_index_by_bsocket = lf_graph_info.mapping.lf_index_by_bsocket;
    const bNodeSocket &path_bsocket = node.input_socket(0);
    const bNodeSocket &geometry_bsocket = node.input_socket(1);
    lf_index_by_bsocket[path_bsocket.index_in_tree()] = inputs_.append_and_get_index_as(
        "Path", CPPType::get<SocketValueVariant>());
    lf_index_by_bsocket[geometry_bsocket.index_in_tree()] = inputs_.append_and_get_index_as(
        "Geometry", CPPType::get<SocketValueVariant>());
  }

  void execute_impl(lf::Params &params, const lf::Context &context) const final
  {
    GeoNodesUserData &user_data = *static_cast<GeoNodesUserData *>(context.user_data);
    // GeoNodesLocalUserData &local_user_data = *static_cast<GeoNodesLocalUserData *>(
    //     context.local_user_data);
    if (!user_data.call_data->self_object()) {
      /* The self object is currently required for generating anonymous attribute names. */
      this->set_default_outputs(params);
      return;
    }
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
    bke::SocketValueVariant *path_ptr =
        params.try_get_input_data_ptr_or_request<bke::SocketValueVariant>(0);
    bke::SocketValueVariant *geometry_ptr =
        params.try_get_input_data_ptr_or_request<bke::SocketValueVariant>(1);
    if (!path_ptr || !geometry_ptr) {
      /* Wait for inputs to be computed. */
      return;
    }
    info.store_fn(path_ptr->extract<std::string>(), geometry_ptr->extract<GeometrySet>());
  }
};

}  // namespace node_geo_export_cc

std::unique_ptr<LazyFunction> get_export_lazy_function(
    const bNode &node, GeometryNodesLazyFunctionGraphInfo &lf_graph_info)
{
  namespace file_ns = nodes::node_geo_export_cc;
  return std::make_unique<file_ns::LazyFunctionForExportNode>(node, lf_graph_info);
}

};  // namespace nodes

}  // namespace blender
