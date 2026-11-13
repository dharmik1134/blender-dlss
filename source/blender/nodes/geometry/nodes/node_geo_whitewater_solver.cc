/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_pointcloud.hh"

#include "DNA_pointcloud_types.h"

#include "GEO_whitewater.hh"

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_whitewater_solver_cc {

namespace whitewater = geometry::whitewater;

/* Attributes of the whitewater points. Velocity uses the standard name, for motion blur. */
constexpr StringRefNull velocity_name = "velocity";
constexpr StringRefNull lifetime_name = "lifetime";
constexpr StringRefNull type_name = "whitewater_type";

static void node_declare(NodeDeclarationBuilder &b)
{
  const whitewater::Settings defaults;

  b.use_custom_socket_order();
  b.allow_any_socket_order();
  b.add_input<decl::Geometry>("Whitewater"_ustr)
      .description(
          "Spray, foam and bubble points from the previous step, usually from a simulation zone");
  b.add_output<decl::Geometry>("Whitewater"_ustr)
      .align_with_previous()
      .description(
          "Points with \"velocity\", \"lifetime\" and \"whitewater_type\" attributes. The type "
          "is 0 for spray, 1 for foam and 2 for bubbles. Only foam dissolves, so delete spray and "
          "bubbles that leave the scene");
  b.add_input<decl::Geometry>("Liquid"_ustr)
      .description("Liquid particles as points or mesh vertices, with a \"velocity\" attribute");
  b.add_input<decl::Float>("Delta Time"_ustr)
      .min(0.0f)
      .default_value(1.0f / 25.0f)
      .subtype(PROP_TIME_ABSOLUTE);
  b.add_input<decl::Float>("Search Radius"_ustr)
      .min(0.0f)
      .default_value(defaults.search_radius)
      .subtype(PROP_DISTANCE)
      .description(
          "Size of the neighborhood around every particle. About twice the distance between "
          "liquid particles works well");
  b.add_input<decl::Vector>("Gravity"_ustr)
      .default_value(defaults.gravity)
      .subtype(PROP_ACCELERATION);
  {
    auto &p = b.add_panel("Emission"_ustr);
    p.add_input<decl::Float>("Trapped Air"_ustr)
        .min(0.0f)
        .default_value(defaults.trapped_air_rate)
        .description(
            "Particles per second that a liquid particle emits where liquid collides, as in "
            "impacts and vortices");
    p.add_input<decl::Float>("Wave Crest"_ustr)
        .min(0.0f)
        .default_value(defaults.wave_crest_rate)
        .description("Particles per second that a liquid particle emits at the crest of a wave");
    p.add_input<decl::Int>("Seed"_ustr);
  }
  {
    auto &p = b.add_panel("Thresholds"_ustr).default_closed(true);
    p.add_input<decl::Float>("Trapped Air Min"_ustr)
        .min(0.0f)
        .default_value(defaults.trapped_air_range[0])
        .description("Relative speed of colliding liquid at which emission starts");
    p.add_input<decl::Float>("Trapped Air Max"_ustr)
        .min(0.0f)
        .default_value(defaults.trapped_air_range[1])
        .description("Relative speed of colliding liquid at which emission is at its maximum");
    p.add_input<decl::Float>("Wave Crest Min"_ustr)
        .min(0.0f)
        .default_value(defaults.wave_crest_range[0])
        .description("Surface curvature at which emission on wave crests starts");
    p.add_input<decl::Float>("Wave Crest Max"_ustr)
        .min(0.0f)
        .default_value(defaults.wave_crest_range[1])
        .description("Surface curvature at which emission on wave crests is at its maximum");
    p.add_input<decl::Float>("Energy Min"_ustr)
        .min(0.0f)
        .default_value(defaults.energy_range[0])
        .description(
            "Kinetic energy per mass (half the squared speed) below which nothing is emitted");
    p.add_input<decl::Float>("Energy Max"_ustr)
        .min(0.0f)
        .default_value(defaults.energy_range[1])
        .description("Kinetic energy per mass at which emission is at its maximum");
  }
  {
    auto &p = b.add_panel("Motion"_ustr);
    p.add_input<decl::Float>("Buoyancy"_ustr)
        .min(0.0f)
        .default_value(defaults.buoyancy)
        .description("How fast bubbles rise, as a multiple of gravity");
    p.add_input<decl::Float>("Drag"_ustr)
        .min(0.0f)
        .max(1.0f)
        .default_value(defaults.drag)
        .subtype(PROP_FACTOR)
        .description("How much bubbles follow the liquid in each step");
    p.add_input<decl::Float>("Lifetime Min"_ustr)
        .min(0.0f)
        .default_value(defaults.lifetime_range[0])
        .subtype(PROP_TIME_ABSOLUTE)
        .description("Shortest time foam stays on the surface before it dissolves");
    p.add_input<decl::Float>("Lifetime Max"_ustr)
        .min(0.0f)
        .default_value(defaults.lifetime_range[1])
        .subtype(PROP_TIME_ABSOLUTE)
        .description("Longest time foam stays on the surface, for the most energetic emission");
  }
}

/** Append the values of a point attribute of all components that have points. */
template<typename T>
static void gather_point_attribute(const GeometrySet &geometry,
                                   const StringRef name,
                                   const T &default_value,
                                   Vector<T> &r_values)
{
  for (const GeometryComponent::Type type :
       {GeometryComponent::Type::Mesh, GeometryComponent::Type::PointCloud})
  {
    const GeometryComponent *component = geometry.get_component(type);
    if (component == nullptr || component->is_empty()) {
      continue;
    }
    const int size = component->attribute_domain_size(AttrDomain::Point);
    const VArray<T> values = *component->attributes()->lookup_or_default<T>(
        name, AttrDomain::Point, default_value);
    r_values.resize(r_values.size() + size);
    values.materialize(r_values.as_mutable_span().take_back(size));
  }
}

static GeometrySet particles_to_geometry(const whitewater::Particles &particles)
{
  PointCloud *pointcloud = BKE_pointcloud_new_nomain(PointCloudType::Points, particles.size());
  pointcloud->positions_for_write().copy_from(particles.positions);
  bke::MutableAttributeAccessor attributes = pointcloud->attributes_for_write();
  attributes.add<float3>(
      velocity_name,
      AttrDomain::Point,
      bke::AttributeInitVArray(VArray<float3>::from_span(particles.velocities)));
  attributes.add<float>(lifetime_name,
                        AttrDomain::Point,
                        bke::AttributeInitVArray(VArray<float>::from_span(particles.lifetimes)));
  bke::SpanAttributeWriter types = attributes.lookup_or_add_for_write_only_span<int>(
      type_name, AttrDomain::Point);
  for (const int i : particles.types.index_range()) {
    types.span[i] = int(particles.types[i]);
  }
  types.finish();
  return GeometrySet::from_pointcloud(pointcloud);
}

static void node_geo_exec(GeoNodeExecParams params)
{
  const GeometrySet whitewater_geometry = params.extract_input<GeometrySet>("Whitewater"_ustr);
  const GeometrySet liquid_geometry = params.extract_input<GeometrySet>("Liquid"_ustr);
  const float delta_time = params.extract_input<float>("Delta Time"_ustr);

  whitewater::Settings settings;
  settings.search_radius = params.extract_input<float>("Search Radius"_ustr);
  settings.gravity = params.extract_input<float3>("Gravity"_ustr);
  settings.trapped_air_rate = params.extract_input<float>("Trapped Air"_ustr);
  settings.wave_crest_rate = params.extract_input<float>("Wave Crest"_ustr);
  settings.seed = uint32_t(params.extract_input<int>("Seed"_ustr));
  settings.trapped_air_range = {params.extract_input<float>("Trapped Air Min"_ustr),
                                params.extract_input<float>("Trapped Air Max"_ustr)};
  settings.wave_crest_range = {params.extract_input<float>("Wave Crest Min"_ustr),
                               params.extract_input<float>("Wave Crest Max"_ustr)};
  settings.energy_range = {params.extract_input<float>("Energy Min"_ustr),
                           params.extract_input<float>("Energy Max"_ustr)};
  settings.buoyancy = params.extract_input<float>("Buoyancy"_ustr);
  settings.drag = params.extract_input<float>("Drag"_ustr);
  settings.lifetime_range = {params.extract_input<float>("Lifetime Min"_ustr),
                             params.extract_input<float>("Lifetime Max"_ustr)};

  Vector<float3> liquid_positions;
  Vector<float3> liquid_velocities;
  gather_point_attribute<float3>(liquid_geometry, "position", float3(0.0f), liquid_positions);
  gather_point_attribute<float3>(liquid_geometry, velocity_name, float3(0.0f), liquid_velocities);

  whitewater::Particles particles;
  gather_point_attribute<float3>(
      whitewater_geometry, "position", float3(0.0f), particles.positions);
  gather_point_attribute<float3>(
      whitewater_geometry, velocity_name, float3(0.0f), particles.velocities);
  gather_point_attribute<float>(whitewater_geometry, lifetime_name, 0.0f, particles.lifetimes);
  /* The types are decided again in every step, from the new liquid. */
  particles.types.resize(particles.size(), whitewater::ParticleType::Foam);

  const whitewater::Liquid liquid(liquid_positions, liquid_velocities, settings.search_radius);
  whitewater::step(liquid, settings, delta_time, particles);

  params.set_output("Whitewater"_ustr, particles_to_geometry(particles));
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeWhitewaterSolver"_ustr);
  ntype.ui_name = "Whitewater Solver";
  ntype.ui_description =
      "Emit spray, foam and bubbles from liquid particles and move them by one time step";
  ntype.nclass = NODE_CLASS_GEOMETRY;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_whitewater_solver_cc
