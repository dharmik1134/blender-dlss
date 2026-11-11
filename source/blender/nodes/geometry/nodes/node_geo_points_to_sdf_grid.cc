/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_volume.hh"
#include "BKE_volume_grid.hh"

#include "GEO_points_to_volume.hh"

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_points_to_sdf_grid_cc {

enum class Mode {
  /** Use a sphere for every point. */
  Spheres = 0,
  /** Fit an ellipsoid to the neighborhood of every point. */
  Anisotropic = 1,
};

static const EnumPropertyItem mode_items[] = {
    {int(Mode::Spheres),
     "SPHERES",
     0,
     N_("Spheres"),
     N_("Use a sphere with the given radius for every point")},
    {int(Mode::Anisotropic),
     "ANISOTROPIC",
     0,
     N_("Anisotropic"),
     N_("Stretch every point into an ellipsoid that follows the distribution of its neighbors. "
        "This gives flat surfaces and sharp edges, for example for fluid particles")},
    {0, nullptr, 0, nullptr, nullptr},
};

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Geometry>("Points"_ustr)
      .description("Points whose volume is converted to a signed distance field grid");
  b.add_input<decl::Float>("Radius"_ustr)
      .default_value(0.5f)
      .min(0.0f)
      .subtype(PROP_DISTANCE)
      .evaluated_geometry_field();
  b.add_input<decl::Float>("Voxel Size"_ustr)
      .default_value(0.3f)
      .min(0.01f)
      .subtype(PROP_DISTANCE);
  b.add_input<decl::Menu>("Mode"_ustr)
      .static_items(mode_items)
      .default_value(Mode::Spheres)
      .description("Shape that is used for every point");
  b.add_input<decl::Float>("Search Radius"_ustr)
      .default_value(1.5f)
      .min(0.0f)
      .subtype(PROP_DISTANCE)
      .usage_by_menu("Mode"_ustr, int(Mode::Anisotropic))
      .description(
          "Radius of the neighborhood that defines the shape of every point's ellipsoid. About "
          "three times the distance between points works well");
  b.add_input<decl::Float>("Max Stretch"_ustr)
      .default_value(4.0f)
      .min(1.0f)
      .usage_by_menu("Mode"_ustr, int(Mode::Anisotropic))
      .description(
          "Largest allowed ratio between the longest and the shortest axis of an "
          "ellipsoid");
  b.add_input<decl::Int>("Min Neighbors"_ustr)
      .default_value(20)
      .min(1)
      .usage_by_menu("Mode"_ustr, int(Mode::Anisotropic))
      .description(
          "Number of neighbors within the search radius needed for the full "
          "ellipsoid. Points with fewer neighbors blend towards a sphere, which is "
          "reached at half this number");
  b.add_input<decl::Float>("Smoothing"_ustr)
      .default_value(1.0f)
      .min(0.0f)
      .max(1.0f)
      .subtype(PROP_FACTOR)
      .usage_by_menu("Mode"_ustr, int(Mode::Anisotropic))
      .description(
          "Move points towards the weighted center of their neighborhood to reduce "
          "noise on the surface");
  b.add_output<decl::Float>("SDF Grid"_ustr).structure_type(StructureType::Grid);
}

#ifdef WITH_OPENVDB

static void gather_positions_from_component(const GeometryComponent &component,
                                            Vector<float3> &r_positions)
{
  if (component.is_empty()) {
    return;
  }
  const VArray<float3> positions = *component.attributes()->lookup<float3>("position");
  if (!positions) {
    return;
  }
  r_positions.resize(r_positions.size() + positions.size());
  positions.materialize(r_positions.as_mutable_span().take_back(positions.size()));
}

static void gather_radii_from_component(const GeometryComponent &component,
                                        const Field<float> radius_field,
                                        Vector<float> &r_radii)
{
  if (component.is_empty()) {
    return;
  }

  const bke::GeometryFieldContext field_context{component, AttrDomain::Point};
  const int domain_num = component.attribute_domain_size(AttrDomain::Point);

  r_radii.resize(r_radii.size() + domain_num);
  fn::FieldEvaluator evaluator{field_context, domain_num};
  evaluator.add_with_destination(radius_field, r_radii.as_mutable_span().take_back(domain_num));
  evaluator.evaluate();
}

/**
 * Initializes the VolumeComponent of a GeometrySet with a new Volume from points.
 * The grid class should be either openvdb::GRID_FOG_VOLUME or openvdb::GRID_LEVEL_SET.
 */
static bke::VolumeGrid<float> points_to_grid(
    const GeometrySet &geometry_set,
    const Field<float> &radius_field,
    const float voxel_size,
    const std::optional<geometry::PointEllipsoidParams> &ellipsoid_params)
{
  if (!BKE_volume_voxel_size_valid(float3(voxel_size))) {
    return {};
  }

  Vector<float3> positions;
  Vector<float> radii;
  for (const GeometryComponent::Type type : {GeometryComponent::Type::Mesh,
                                             GeometryComponent::Type::PointCloud,
                                             GeometryComponent::Type::Curve})
  {
    if (const GeometryComponent *component = geometry_set.get_component(type)) {
      gather_positions_from_component(*component, positions);
      gather_radii_from_component(*component, radius_field, radii);
    }
  }

  if (positions.is_empty()) {
    return {};
  }

  if (ellipsoid_params) {
    Array<float3> centers(positions.size());
    Array<float3x3> axes(positions.size());
    geometry::points_fit_ellipsoids(positions, radii, *ellipsoid_params, centers, axes);
    return geometry::ellipsoids_to_sdf_grid(centers, axes, voxel_size);
  }
  return geometry::points_to_sdf_grid(positions, radii, voxel_size);
}

#endif /* WITH_OPENVDB */

static void node_geo_exec(GeoNodeExecParams params)
{
#ifdef WITH_OPENVDB
  std::optional<geometry::PointEllipsoidParams> ellipsoid_params;
  if (params.extract_input<Mode>("Mode"_ustr) == Mode::Anisotropic) {
    ellipsoid_params.emplace();
    ellipsoid_params->search_radius = params.extract_input<float>("Search Radius"_ustr);
    ellipsoid_params->max_stretch = params.extract_input<float>("Max Stretch"_ustr);
    ellipsoid_params->min_neighbors = params.extract_input<int>("Min Neighbors"_ustr);
    ellipsoid_params->smoothing = params.extract_input<float>("Smoothing"_ustr);
  }
  bke::VolumeGrid<float> grid = points_to_grid(params.extract_input<GeometrySet>("Points"_ustr),
                                               params.extract_input<Field<float>>("Radius"_ustr),
                                               params.extract_input<float>("Voxel Size"_ustr),
                                               ellipsoid_params);
  if (grid) {
    params.set_output("SDF Grid"_ustr, std::move(grid));
  }

  params.set_default_remaining_outputs();
#else
  node_geo_exec_with_missing_openvdb(params);
#endif
}

static void node_register()
{
  static bke::bNodeType ntype;

  geo_node_type_base(&ntype, "GeometryNodePointsToSDFGrid"_ustr, GEO_NODE_POINTS_TO_SDF_GRID);
  ntype.ui_name = "Points to SDF Grid";
  ntype.ui_description = "Create a signed distance volume grid from points";
  ntype.enum_name_legacy = "POINTS_TO_SDF_GRID";
  ntype.nclass = NODE_CLASS_GEOMETRY;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_points_to_sdf_grid_cc
