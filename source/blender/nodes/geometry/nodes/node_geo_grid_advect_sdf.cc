/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "NOD_socket_search_link.hh"

#include "RNA_enum_types.hh"

#include "node_geometry_util.hh"

#include "UI_interface_layout.hh"

#include "BKE_volume_grid.hh"
#include "BKE_volume_openvdb.hh"

#ifdef WITH_OPENVDB
#  include "openvdb/tools/LevelSetAdvect.h"
#endif

namespace blender::nodes::node_geo_grid_advect_sdf_cc {

/** Spatial finite difference scheme. */
enum class SpatialScheme : int8_t {
  /** Forward and backward first order scheme. */
  First,
  /** Forward and backward second order scheme. */
  Second,
  /** Forward and backward third order scheme. */
  Third,
  /** Weighted essentially non-oscillatory fifth order scheme. */
  WENO,
  /** Hamilton-Jacobi weighted essentially non-oscillatory fifth order scheme. */
  HJWENO,
};

/** Temporal finite difference scheme. */
enum class TemporalScheme : int8_t {
  /** Runge-Kutta first order scheme, same as explicit Euler integration. */
  RungeKutta1,
  /** Runge-Kutta second order scheme. */
  RungeKutta2,
  /** Runge-Kutta third order scheme. */
  RungeKutta3,
};

enum class LimiterType : int8_t {
  None = 0,
  Clamp = 1,
  Revert = 2,
};

static const EnumPropertyItem spatial_scheme_items[] = {
    {int(SpatialScheme::First),
     "FIRST",
     0,
     N_("1st order"),
     N_("Forward and backward first order scheme")},
    {int(SpatialScheme::Second),
     "SECOND",
     0,
     N_("2nd order"),
     N_("Forward and backward second order scheme")},
    {int(SpatialScheme::Third),
     "THIRD",
     0,
     N_("3rd order"),
     N_("Forward and backward third order scheme")},
    {int(SpatialScheme::WENO),
     "WENO",
     0,
     N_("WENO"),
     N_("Weighted essentially non-oscillatory fifth order scheme")},
    {int(SpatialScheme::HJWENO),
     "HJWENO",
     0,
     N_("HJWENO"),
     N_("Hamilton-Jacobi weighted essentially non-oscillatory fifth order scheme")},
    {0, nullptr, 0, nullptr, nullptr},
};

static const EnumPropertyItem temporal_scheme_items[] = {
    {int(TemporalScheme::RungeKutta1),
     "RK1",
     0,
     N_("Runge-Kutta 1"),
     N_("Runge-Kutta first order scheme, same as explicit Euler integration")},
    {int(TemporalScheme::RungeKutta2),
     "RK2",
     0,
     N_("Runge-Kutta 2"),
     N_("Runge-Kutta second order scheme")},
    {int(TemporalScheme::RungeKutta3),
     "RK3",
     0,
     N_("Runge-Kutta 3"),
     N_("Runge-Kutta third order scheme")},
};

static void node_declare(NodeDeclarationBuilder &b)
{
  b.use_custom_socket_order();
  b.allow_any_socket_order();

  b.add_input<decl::Float>("Grid"_ustr)
      .hide_value()
      .structure_type(StructureType::Grid)
      .is_default_link_socket();
  b.add_output<decl::Float>("Grid"_ustr).structure_type(StructureType::Grid).align_with_previous();
  b.add_input<decl::Vector>("Velocity"_ustr).hide_value().structure_type(StructureType::Grid);
  b.add_input<decl::Float>("Time Step"_ustr)
      .subtype(PROP_TIME_ABSOLUTE)
      .default_value(1.0f)
      .description("Time step for advection in seconds");
  b.add_input<decl::Menu>("Spatial Integration Scheme"_ustr)
      .static_items(spatial_scheme_items)
      .default_value(SpatialScheme::HJWENO)
      .optional_label()
      .description("Spatial integration scheme");
}

static void node_gather_link_search_ops(GatherLinkSearchOpParams &params)
{
  if (params.in_out() == SOCK_IN) {
    if (params.node_tree().typeinfo->validate_link(params.other_socket().type, SOCK_VECTOR)) {
      params.add_item(IFACE_("Velocity"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeGridAdvectSDF"_ustr);
        params.update_and_connect_available_socket(node, "Velocity"_ustr);
      });
    }
    if (params.node_tree().typeinfo->validate_link(params.other_socket().type, SOCK_FLOAT)) {
      params.add_item(IFACE_("Time Step"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeGridAdvectSDF"_ustr);
        params.update_and_connect_available_socket(node, "Time Step"_ustr);
      });
    }
  }
  if (params.node_tree().typeinfo->validate_link(params.other_socket().type, SOCK_FLOAT)) {
    params.add_item(IFACE_("Grid"), [](LinkSearchOpParams &params) {
      bNode &node = params.add_node("GeometryNodeGridAdvectSDF"_ustr);
      params.update_and_connect_available_socket(node, "Grid"_ustr);
    });
  }
}

#ifdef WITH_OPENVDB
static openvdb::math::BiasedGradientScheme to_openvdb_spatial_scheme(const SpatialScheme scheme)
{
  switch (scheme) {
    case SpatialScheme::First:
      return openvdb::math::BiasedGradientScheme::FIRST_BIAS;
    case SpatialScheme::Second:
      return openvdb::math::BiasedGradientScheme::SECOND_BIAS;
    case SpatialScheme::Third:
      return openvdb::math::BiasedGradientScheme::THIRD_BIAS;
    case SpatialScheme::WENO:
      return openvdb::math::BiasedGradientScheme::WENO5_BIAS;
    case SpatialScheme::HJWENO:
      return openvdb::math::BiasedGradientScheme::HJWENO5_BIAS;
  }
  BLI_assert_unreachable();
  return openvdb::math::BiasedGradientScheme::FIRST_BIAS;
}

static openvdb::math::TemporalIntegrationScheme to_openvdb_temporal_scheme(
    const TemporalScheme scheme)
{
  switch (scheme) {
    case TemporalScheme::RungeKutta1:
      return openvdb::math::TemporalIntegrationScheme::TVD_RK1;
    case TemporalScheme::RungeKutta2:
      return openvdb::math::TemporalIntegrationScheme::TVD_RK2;
    case TemporalScheme::RungeKutta3:
      return openvdb::math::TemporalIntegrationScheme::TVD_RK3;
  }
  BLI_assert_unreachable();
  return openvdb::math::TemporalIntegrationScheme::TVD_RK1;
}

template<typename SamplerType = openvdb::tools::Sampler<1>>
static void advect_grid(openvdb::FloatGrid &grid,
                        const openvdb::Vec3SGrid &velocity_grid,
                        const float time_step,
                        const SpatialScheme spatial_scheme = SpatialScheme::HJWENO,
                        const SpatialScheme tracker_spatial_scheme = SpatialScheme::HJWENO,
                        const TemporalScheme temporal_scheme = TemporalScheme::RungeKutta2,
                        const TemporalScheme tracker_temporal_scheme = TemporalScheme::RungeKutta1)
{
  using VelocityField = openvdb::tools::DiscreteField<openvdb::Vec3fGrid, SamplerType>;
  using Interrupter = openvdb::util::NullInterrupter;
  using Advection =
      openvdb::tools::LevelSetAdvection<openvdb::FloatGrid, VelocityField, Interrupter>;

  Interrupter *interrupt = nullptr;
  Advection advection(grid, velocity_grid, interrupt);

  advection.setSpatialScheme(to_openvdb_spatial_scheme(spatial_scheme));
  advection.setTemporalScheme(to_openvdb_temporal_scheme(temporal_scheme));
  advection.setTrackerSpatialScheme(to_openvdb_spatial_scheme(tracker_spatial_scheme));
  advection.setTrackerTemporalScheme(to_openvdb_temporal_scheme(tracker_temporal_scheme));
  advection.advect(0.0f, time_step);
}
#endif

static void node_geo_exec(GeoNodeExecParams params)
{
#ifdef WITH_OPENVDB
  bke::VolumeGrid<float> grid = params.extract_input<bke::VolumeGrid<float>>("Grid"_ustr);
  if (!grid) {
    params.set_default_remaining_outputs();
    return;
  }

  const bke::VolumeGrid<float3> velocity_grid = params.extract_input<bke::VolumeGrid<float3>>(
      "Velocity"_ustr);
  if (!velocity_grid) {
    params.set_output("Grid"_ustr, std::move(grid));
    return;
  }

  const float time_step = params.extract_input<float>("Time Step"_ustr);
  const SpatialScheme spatial_scheme = params.extract_input<SpatialScheme>(
      "Spatial Integration Scheme"_ustr);

  bke::VolumeTreeAccessToken tree_token;
  bke::VolumeTreeAccessToken velocity_token;
  openvdb::FloatGrid &vdb_grid = grid.grid_for_write(tree_token);
  const openvdb::Vec3SGrid &velocity_vdb_grid = velocity_grid.grid(velocity_token);

  /* OpenVDB's advection requires uniform voxel scale on the grid being advected
   * but not for the velocity grid being sampled. */
  if (!vdb_grid.hasUniformVoxels()) {
    params.error_message_add(
        NodeWarningType::Error,
        TIP_("The input grid must have a uniform voxel scale to be advected."));
    params.set_output("Grid"_ustr, std::move(grid));
    return;
  }

  advect_grid(vdb_grid, velocity_vdb_grid, time_step, spatial_scheme, spatial_scheme);
  tree_token.reset();

  params.set_output("Grid"_ustr, bke::GVolumeGrid(std::move(grid)));
#else
  node_geo_exec_with_missing_openvdb(params);
#endif
}

static const bNodeSocket *node_internally_linked_input(const bNodeTree & /*tree*/,
                                                       const bNode &node,
                                                       const bNodeSocket &output_socket)
{
  return node.input_by_identifier(output_socket.identifier_ustr());
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeGridAdvectSDF"_ustr);
  ntype.ui_name = "Advect Grid SDF";
  ntype.ui_description = "Move a SDF grid through a velocity field";
  ntype.nclass = NODE_CLASS_GEOMETRY;
  ntype.declare = node_declare;
  ntype.gather_link_search_ops = node_gather_link_search_ops;
  ntype.internally_linked_input = node_internally_linked_input;
  ntype.geometry_node_execute = node_geo_exec;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_grid_advect_sdf_cc
