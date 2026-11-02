/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_button_event_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::String>("Event"_ustr)
      .structure_type(StructureType::Single)
      .optional_label()
      .description("Name of one of the tool's button events");
  b.add_output<decl::Bool>("State"_ustr)
      .structure_type(StructureType::Single)
      .description("Whether the button is currently pressed");
  b.add_output<decl::Bool>("Changed"_ustr)
      .structure_type(StructureType::Single)
      .description("Whether the button was pressed or released since the last execution");
}

static void node_geo_exec(GeoNodeExecParams params)
{
  const GeoNodesModalEventState *state = get_modal_event_state_or_error(
      params, GeometryNodeToolEventType::Button);
  if (!state) {
    return;
  }
  params.set_output("State"_ustr, std::get<bool>(state->state));
  params.set_output("Changed"_ustr, state->state != state->prev_state);
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeButtonEvent"_ustr);
  ntype.ui_name = "Button Event";
  ntype.ui_description = "Retrieve the state of a button that a modal tool reacts to";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.gather_link_search_ops = search_link_ops_for_modal_tool_node;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_button_event_cc
