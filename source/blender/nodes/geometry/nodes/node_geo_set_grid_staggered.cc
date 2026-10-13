/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "node_geometry_util.hh"

#include "BKE_node_runtime.hh"
#include "BKE_volume_grid_process.hh"

#include "NOD_rna_define.hh"
#include "NOD_socket_search_link.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "RNA_enum_types.hh"

namespace blender::nodes::node_geo_set_grid_staggered {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Vector>("Grid"_ustr).hide_value().structure_type(StructureType::Grid);
  b.add_output<decl::Vector>("Grid"_ustr)
      .structure_type(StructureType::Grid)
      .align_with_previous();
  b.add_input<decl::Bool>("Staggered"_ustr)
      .default_value(true)
      .description("If true the output grid is declared as a staggered grid");
}

static void node_geo_exec(GeoNodeExecParams params)
{
#ifdef WITH_OPENVDB
  bke::VolumeGrid<float3> grid = params.extract_input<bke::VolumeGrid<float3>>("Grid"_ustr);
  if (!grid) {
    params.set_default_remaining_outputs();
    return;
  }

  const bool is_staggered = params.get_input<bool>("Staggered"_ustr);
  const auto grid_class = is_staggered ? openvdb::GridClass::GRID_STAGGERED :
                                         openvdb::GridClass::GRID_UNKNOWN;

  bke::VolumeTreeAccessToken tree_token;
  openvdb::Vec3SGrid &vdb_grid = grid.grid_for_write(tree_token);
  vdb_grid.setGridClass(grid_class);

  params.set_output("Grid"_ustr, std::move(grid));
#else
  node_geo_exec_with_missing_openvdb(params);
#endif
}

static void node_register()
{
  static bke::bNodeType ntype;

  geo_node_type_base(&ntype, "GeometryNodeSetGridStaggered"_ustr);
  ntype.ui_name = "Set Grid Staggered";
  ntype.ui_description = "Set a vector grid as staggered for face-centered vector components";
  ntype.nclass = NODE_CLASS_GEOMETRY;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.declare = node_declare;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_set_grid_staggered
