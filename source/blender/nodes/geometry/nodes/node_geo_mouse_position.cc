/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DNA_space_types.h"

#include "NOD_socket_search_link.hh"

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_mouse_position_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  /* The "Changed" output depends on an experimental option that can change at run-time. */
  b.node_or_null();

  b.add_output<decl::Int>("Mouse X"_ustr)
      .description("The region-space mouse X location, in pixels, increasing from 0 at the left");
  b.add_output<decl::Int>("Mouse Y"_ustr)
      .description(
          "The region-space mouse Y location, in pixels, increasing from 0 at the bottom");
  b.add_output<decl::Int>("Region Width"_ustr)
      .description("The total X size of the region in pixels");
  b.add_output<decl::Int>("Region Height"_ustr)
      .description("The total Y size of the region in pixels");
  b.add_output<decl::Bool>("Changed"_ustr)
      .available(USER_EXPERIMENTAL_TEST(&U, use_modal_node_tools))
      .description(
          "Whether the mouse moved since the last execution of a modal tool. A modal tool runs "
          "again automatically when the mouse moves");
}

static void node_gather_link_search_ops(GatherLinkSearchOpParams &params)
{
  if (params.space_node().node_tree_sub_type != SNODE_GEOMETRY_TOOL) {
    return;
  }
  /* The static declaration is built before the preferences are loaded, so the "Changed" output's
   * availability can't be used. */
  if (USER_EXPERIMENTAL_TEST(&U, use_modal_node_tools)) {
    search_link_ops_for_basic_node(params);
  }
  else {
    search_filtered_link_ops_for_basic_node(params, {"Changed"_ustr});
  }
}

static void node_geo_exec(GeoNodeExecParams params)
{
  if (!check_tool_context_and_error(params)) {
    return;
  }
  const nodes::GeoNodesOperatorData &operator_data = *params.user_data()->call_data->operator_data;
  const int2 mouse = operator_data.mouse_position;
  const int2 size = operator_data.region_size;
  params.set_output("Mouse X"_ustr, mouse.x);
  params.set_output("Mouse Y"_ustr, mouse.y);
  params.set_output("Region Width"_ustr, size.x);
  params.set_output("Region Height"_ustr, size.y);
  params.set_output("Changed"_ustr,
                    operator_data.modal && operator_data.modal->prev_mouse_position != mouse);
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeToolMousePosition"_ustr, GEO_NODE_TOOL_MOUSE_POSITION);
  ntype.ui_name = "Mouse Position";
  ntype.ui_description = "Retrieve the position of the mouse cursor";
  ntype.enum_name_legacy = "TOOL_MOUSE_POSITION";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.gather_link_search_ops = node_gather_link_search_ops;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_mouse_position_cc
