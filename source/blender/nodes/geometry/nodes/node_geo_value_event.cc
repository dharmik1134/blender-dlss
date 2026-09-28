/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_value_event_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::String>("Event"_ustr)
      .structure_type(StructureType::Single)
      .optional_label()
      .description("Name of one of the tool's value events");
  b.add_output<decl::Float>("Value"_ustr)
      .structure_type(StructureType::Single)
      .description("The accumulated value since the tool started running");
  b.add_output<decl::Float>("Delta"_ustr)
      .structure_type(StructureType::Single)
      .description("The change of the value since the last execution");
}

static void node_geo_exec(GeoNodeExecParams params)
{
  const GeoNodesModalEventState *state = get_modal_event_state_or_error(params,
                                                                        GeometryNodeToolEventType::Value);
  if (!state) {
    return;
  }
  const float value = std::get<float>(state->state);
  params.set_output("Value"_ustr, value);
  params.set_output("Delta"_ustr, value - std::get<float>(state->prev_state));
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeValueEvent"_ustr);
  ntype.ui_name = "Value Event";
  ntype.ui_description =
      "Retrieve a value that a modal tool changes with inputs like the mouse wheel";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.gather_link_search_ops = search_link_ops_for_tool_node;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_value_event_cc
