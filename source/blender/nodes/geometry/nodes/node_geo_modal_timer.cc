/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_modal_timer_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Bool>("Is Timer Event"_ustr)
      .structure_type(StructureType::Single)
      .description(
          "True when this execution was started by the tool's timer instead of by user input");
}

static void node_geo_exec(GeoNodeExecParams params)
{
  if (!check_tool_context_and_error(params)) {
    return;
  }
  const GeoNodesModalData *modal = params.user_data()->call_data->operator_data->modal;
  params.set_output("Is Timer Event"_ustr, modal && modal->is_timer_event);
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeModalTimer"_ustr);
  ntype.ui_name = "Modal Timer";
  ntype.ui_description =
      "Detect whether a modal tool runs because of its timer. See the tool's options";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.gather_link_search_ops = search_link_ops_for_modal_tool_node;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_modal_timer_cc
