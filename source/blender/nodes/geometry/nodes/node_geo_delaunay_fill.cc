/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_bounds.hh"
#include "BLI_delaunay_2d.hh"
#include "BLI_index_mask.hh"
#include "BLI_math_geom.hh"
#include "BLI_math_geom_c.hh"
#include "BLI_ordered_edge.hh"

#include "BKE_attribute_math.hh"
#include "BKE_curves.hh"
#include "BKE_grease_pencil.hh"
#include "BKE_grease_pencil_fills.hh"
#include "BKE_instances.hh"

#include "FN_field.hh"

#include "GEO_foreach_geometry.hh"
#include "GEO_join_geometries.hh"
#include "GEO_mesh_selection.hh"

#include "NOD_socket_usage_inference.hh"

#include "node_geometry_util.hh"

#include <queue>

namespace blender::nodes::node_geo_delaunay_fill_cc {

enum class ProjectionMode : int8_t {
  Front = 0,
  Side = 1,
  Top = 2,
  Camera = 3,
  Direction = 4,
};

static const EnumPropertyItem projection_items[] = {
    {int(ProjectionMode::Front), "FRONT", 0, N_("Front"), N_("Project points on to the XZ plane")},
    {int(ProjectionMode::Side), "SIDE", 0, N_("Side"), N_("Project points on to the YZ plane")},
    {int(ProjectionMode::Top), "TOP", 0, N_("Top"), N_("Project points on to the XY plane")},
    {int(ProjectionMode::Camera),
     "CAMERA",
     0,
     N_("Camera"),
     N_("Project points on to the camera's view plane")},
    {int(ProjectionMode::Direction),
     "DIRECTION",
     0,
     N_("Direction"),
     N_("Project points on to the plane formed by the direction")},
    {0, nullptr, 0, nullptr, nullptr},
};

enum Side : uint8_t { Start = 0, End = 1 };

using EncodedConnection = int;
static constexpr EncodedConnection EDGE_CONNECTION_NULL = 0;

/* We store the side as sign, but because a segment with index zero is valid, we shift by one. */
static EncodedConnection encode_index_and_side(const int index, const Side side)
{
  return side == Side::Start ? index + 1 : -(index + 1);
}

static int decode_index(const EncodedConnection encoded)
{
  return math::abs(encoded) - 1;
}

static Side decode_side(const EncodedConnection encoded)
{
  return encoded < 0 ? Side::End : Side::Start;
}

/* Both the start and end of every segment is connected to two other edges or null. */
using EdgeConnections = VecBase<EncodedConnection, 2>;

constexpr int NULL_INDEX = -1;

struct EdgeCurves {
  Vector<int> edges;
  Vector<int> offset_data;
  Vector<bool> reversed;
};

static EdgeCurves follow_edge_connections(const Span<int> all_edges,
                                          const Span<bool> edges_to_keep,
                                          const Span<EdgeConnections> edge_connections)
{
  BLI_assert(all_edges.size() == edges_to_keep.size());
  BLI_assert(all_edges.size() == edge_connections.size());

  EdgeCurves edge_curves;
  edge_curves.offset_data.append(0);

  Array<bool> processed_edges(all_edges.size(), false);
  int start_edge = 0;

  auto get_next_unprocessed_edge = [&]() {
    /* All segment before `start_edge` are guaranteed to be processed, so skip search them.
     * This optimization make the algorithm `O(N)` instead of `O(N^2)`.*/
    const int empty_num = start_edge;
    const int first_segment = processed_edges.as_span().drop_front(empty_num).first_index_try(
        false);

    if (first_segment == -1) {
      return NULL_INDEX;
    }
    return first_segment + empty_num;
  };

  /* Mark all edges that are not to keep as processed. */
  for (const int seg_i : all_edges.index_range()) {
    if (!edges_to_keep[seg_i]) {
      processed_edges[seg_i] = true;
    }
  }

  start_edge = get_next_unprocessed_edge();

  /* Follow each segment until it loops or ends. */
  while (start_edge != NULL_INDEX) {
    bool current_backwards = false;
    int current_i = start_edge;
    const int first_segment = current_i;

    /* Loop through forwards, adding edges until ending or looping. */
    bool curve_done = false;
    while (!curve_done) {
      if (processed_edges[current_i] == true) {
        BLI_assert_unreachable();
        break;
      }

      const int current_edge = all_edges[current_i];
      processed_edges[current_i] = true;
      edge_curves.edges.append(current_edge);
      edge_curves.reversed.append(current_backwards);

      const EncodedConnection next_encoded =
          edge_connections[current_i][current_backwards ? Side::Start : Side::End];

      if (next_encoded == EDGE_CONNECTION_NULL) {
        curve_done = true;
        break;
      }

      const int next_segment = decode_index(next_encoded);
      const Side next_side = decode_side(next_encoded);

      /* Check if we are back to the start. */
      if (next_segment == first_segment) {
        curve_done = true;

        BLI_assert(next_side == Side::Start);
        break;
      }

      BLI_assert(edges_to_keep[next_segment]);
      BLI_assert(!processed_edges[next_segment]);

      current_i = next_segment;
      current_backwards = next_side == Side::End;
    }

    edge_curves.offset_data.append(edge_curves.edges.size());

    start_edge = get_next_unprocessed_edge();
  }

  return edge_curves;
}

static Array<int3> get_all_triangle_edges(const Span<int2> edges, const Span<Vector<int>> tris)
{
  Array<int3> tri_edges(tris.size(), int3(NULL_INDEX));

  Map<OrderedEdge, int> edge_to_index;
  for (const int edge_index : edges.index_range()) {
    edge_to_index.add_new(edges[edge_index], edge_index);
  }

  threading::parallel_for(tris.index_range(), 512, [&](const IndexRange range) {
    for (const int64_t tri_index : range) {
      const Vector<int> &face = tris[tri_index];
      tri_edges[tri_index] = int3(edge_to_index.lookup(OrderedEdge(face[0], face[1])),
                                  edge_to_index.lookup(OrderedEdge(face[1], face[2])),
                                  edge_to_index.lookup(OrderedEdge(face[2], face[0])));
    }
  });

  return tri_edges;
}

static Array<int3> get_all_triangle_adjacency(const int num_edges,
                                              const Span<Vector<int>> tris,
                                              const Span<int3> tri_edges)
{
  Array<int3> tri_adjacency(tris.size(), int3(NULL_INDEX));

  Array<std::pair<int, int>> edge_to_tris(num_edges, std::pair<int, int>(NULL_INDEX, NULL_INDEX));

  for (const int tri_index : tris.index_range()) {
    for (const int j : IndexRange(3)) {
      const int edge_index = tri_edges[tri_index][j];

      BLI_assert(edge_index != NULL_INDEX);

      if (edge_to_tris[edge_index].first == NULL_INDEX) {
        edge_to_tris[edge_index].first = tri_index;
      }
      else {
        edge_to_tris[edge_index].second = tri_index;
      }
    }
  }

  threading::parallel_for(tris.index_range(), 512, [&](const IndexRange range) {
    for (const int64_t tri_index : range) {
      for (const int j : IndexRange(3)) {
        const int edge = tri_edges[tri_index][j];

        const int index_0 = edge_to_tris[edge].first;
        if (!ELEM(index_0, tri_index, NULL_INDEX)) {
          tri_adjacency[tri_index][j] = index_0;
          continue;
        }

        const int index_1 = edge_to_tris[edge].second;
        if (!ELEM(index_1, tri_index, NULL_INDEX)) {
          tri_adjacency[tri_index][j] = index_1;
          continue;
        }

        tri_adjacency[tri_index][j] = NULL_INDEX;
      }
    }
  });

  return tri_adjacency;
}

static Array<float> get_edge_weights(const Span<int2> edges, const Span<double2> verts)
{
  Array<float> edge_weights(edges.size());

  threading::parallel_for(edges.index_range(), 512, [&](const IndexRange range) {
    for (const int64_t edge_index : range) {
      const int2 &edge = edges[edge_index];
      const double2 &v1 = verts[edge[0]];
      const double2 &v2 = verts[edge[1]];
      edge_weights[edge_index] = math::distance(v1, v2);
    }
  });

  return edge_weights;
}

static Array<float> get_tri_max_weight(const int num_tris,
                                       const Span<int3> tri_adjacency,
                                       const Span<int3> tri_edges,
                                       const Span<float> edge_weights,
                                       const Span<bool> is_source_edge)
{
  Array<float> tri_max_weight(num_tris, 0.0f);

  threading::parallel_for(IndexRange(num_tris), 512, [&](const IndexRange range) {
    for (const int64_t tri_index : range) {
      for (const int j : IndexRange(3)) {
        const int next_tri = tri_adjacency[tri_index][j];
        const int edge_index = tri_edges[tri_index][j];

        if (next_tri == NULL_INDEX) {
          continue;
        }

        if (is_source_edge[edge_index]) {
          continue;
        }

        tri_max_weight[tri_index] = math::max(tri_max_weight[tri_index], edge_weights[edge_index]);
      }
    }
  });

  return tri_max_weight;
}

static void add_weights_for_tri(const Span<int3> tri_adjacency,
                                const Span<int3> tri_edges,
                                const Span<float> edge_weights,
                                const Span<float> tri_max_weight,
                                const Span<bool> is_source_edge,
                                const int hint_tri_index,
                                const int hint_index,
                                MutableSpan<int> r_tri_hint_index,
                                MutableSpan<float> r_tri_weights)
{
  r_tri_hint_index[hint_tri_index] = hint_index;
  r_tri_weights[hint_tri_index] = tri_max_weight[hint_tri_index];

  std::queue<int> tris_to_check;

  tris_to_check.push(hint_tri_index);

  while (!tris_to_check.empty()) {
    const int tri_index = tris_to_check.front();
    tris_to_check.pop();

    for (const int j : IndexRange(3)) {
      const int next_tri = tri_adjacency[tri_index][j];
      const int edge_index = tri_edges[tri_index][j];

      if (next_tri == NULL_INDEX) {
        continue;
      }
      if (is_source_edge[edge_index]) {
        continue;
      }

      const float weight = std::min(edge_weights[edge_index], r_tri_weights[tri_index]);

      const float next_tri_weight = r_tri_weights[next_tri];
      const int next_tri_hint = r_tri_hint_index[next_tri];
      if (weight > next_tri_weight || (weight == next_tri_weight && next_tri_hint != hint_index)) {
        tris_to_check.push(next_tri);
        r_tri_hint_index[next_tri] = hint_index;
        r_tri_weights[next_tri] = weight;
      }
    }
  }
}

static std::optional<EdgeCurves> create_connected_edges_from_fill(const Span<bool> tri_to_fill,
                                                                  const bool invert,
                                                                  const Span<int3> tri_adjacency,
                                                                  const Span<int3> tri_edges,
                                                                  const Span<int2> edges)
{
  Set<int> boundary_edges;

  for (const int tri_index : tri_to_fill.index_range()) {
    if (!tri_to_fill[tri_index]) {
      continue;
    }

    for (const int j : IndexRange(3)) {
      const int next_tri = tri_adjacency[tri_index][j];
      const int edge_index = tri_edges[tri_index][j];

      if (next_tri == NULL_INDEX) {
        if (!invert) {
          /* Return no geometry if we try to fill all of space. */
          return std::nullopt;
        }
        /* When inverting just skip the edge without returning. */
        continue;
      }

      if (tri_to_fill[next_tri]) {
        continue;
      }

      boundary_edges.add_new(edge_index);
    }
  }

  Array<EdgeConnections> edge_connections(edges.size(), EdgeConnections(EDGE_CONNECTION_NULL));

  Array<int> all_edges(edges.size());
  Array<bool> edges_to_keep(edges.size(), false);
  array_utils::fill_index_range<int>(all_edges);

  for (const int edge_index : boundary_edges) {
    edges_to_keep[edge_index] = true;
  }

  auto connect = [&](const EncodedConnection point_1, const EncodedConnection point_2) {
    edge_connections[decode_index(point_1)][decode_side(point_1)] = encode_index_and_side(
        decode_index(point_2), decode_side(point_2));
    edge_connections[decode_index(point_2)][decode_side(point_2)] = encode_index_and_side(
        decode_index(point_1), decode_side(point_1));
  };

  MultiValueMap<int, EncodedConnection> vert_to_edge_ends;

  for (const int edge_index : boundary_edges) {
    const int2 edge = edges[edge_index];

    const EncodedConnection point_1 = encode_index_and_side(edge_index, Side::Start);
    const EncodedConnection point_2 = encode_index_and_side(edge_index, Side::End);

    vert_to_edge_ends.add(edge[0], point_1);
    vert_to_edge_ends.add(edge[1], point_2);
  }

  for (Span<EncodedConnection> edge_ends : vert_to_edge_ends.values()) {
    BLI_assert(edge_ends.size() % 2 == 0);
    for (const int edge_pair_index : IndexRange(edge_ends.size() / 2)) {
      const EncodedConnection end_1 = edge_ends[edge_pair_index * 2];
      const EncodedConnection end_2 = edge_ends[edge_pair_index * 2 + 1];

      connect(end_1, end_2);
    }
  }

  return std::make_optional(follow_edge_connections(all_edges, edges_to_keep, edge_connections));
}

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Geometry>("Geometry"_ustr)
      .supported_type({GeometryComponent::Type::Curve, GeometryComponent::Type::GreasePencil})
      .description("TODO");
  b.add_input<decl::Int>("Group ID"_ustr)
      .evaluated_geometry_field()
      .hide_value()
      .structure_type(StructureType::Dynamic)
      .default_input_type(NODE_DEFAULT_INPUT_ID_INDEX_FIELD)
      .description("TODO");
  b.add_input<decl::Bool>("Is Hint"_ustr)
      .evaluated_geometry_field()
      .hide_value()
      .description("TODO");

  b.add_input<decl::Menu>("Projection"_ustr)
      .static_items(projection_items)
      .default_value(MenuValue(ProjectionMode::Front))
      .optional_label();
  b.add_input<decl::Vector>("Direction"_ustr)
      .default_value({0.0f, 0.0f, -1.0f})
      .structure_type(StructureType::Single)
      .usage_inference(
          [](const socket_usage_inference::SocketUsageParams &params) -> std::optional<bool> {
            return params.menu_input_may_be("Projection"_ustr, int(ProjectionMode::Direction));
          });
  b.add_input<decl::Object>("Camera"_ustr)
      .optional_label()
      .usage_inference(
          [](const socket_usage_inference::SocketUsageParams &params) -> std::optional<bool> {
            return params.menu_input_may_be("Projection"_ustr, int(ProjectionMode::Camera));
          });

  b.add_output<decl::Geometry>("Geometry"_ustr).propagate_all_geometry();
}

static void node_geo_exec(GeoNodeExecParams params)
{
  GeometrySet geometry = params.extract_input<GeometrySet>("Geometry"_ustr);
  Field<int> group_index = params.extract_input<Field<int>>("Group ID"_ustr);
  Field<bool> is_hint = params.extract_input<Field<bool>>("Is Hint"_ustr);

  const ProjectionMode projection_mode = params.extract_input<ProjectionMode>("Projection"_ustr);
  const Object *camera_obj = params.extract_input<Object *>("Camera"_ustr);
  float3 direction_vector = params.extract_input<float3>("Direction"_ustr);

  float4x4 viewinv = float4x4::identity();
  switch (projection_mode) {
    case ProjectionMode::Front:
      viewinv = float4x4({1.0f, 0.0f, 0.0f, 0.0f},
                         {0.0f, 0.0f, 1.0f, 0.0f},
                         {0.0f, 1.0f, 0.0f, 0.0f},
                         {0.0f, 0.0f, 0.0f, 1.0f});
      break;
    case ProjectionMode::Side:
      viewinv = float4x4({0.0f, 0.0f, 1.0f, 0.0f},
                         {0.0f, 1.0f, 0.0f, 0.0f},
                         {1.0f, 0.0f, 0.0f, 0.0f},
                         {0.0f, 0.0f, 0.0f, 1.0f});
      break;
    case ProjectionMode::Top:
      viewinv = float4x4::identity();
      break;
    case ProjectionMode::Direction: {
      if (math::length(direction_vector) < 1e-6f) {
        direction_vector = float3(0.0f, 0.0f, -1.0f);
      }
      direction_vector = math::normalize(direction_vector);

      viewinv = float4x4(math::axis_dominant_to_m3(direction_vector));
      break;
    }
    case ProjectionMode::Camera:
      if (!camera_obj) {
        params.set_default_remaining_outputs();
        return;
      }

      if (camera_obj->type != OB_CAMERA) {
        params.error_message_add(NodeWarningType::Error, TIP_("Object is not a camera"));
        params.set_default_remaining_outputs();
        return;
      }

      /* TODO. */
      viewinv = camera_obj->world_to_object();
      viewinv.location() = float3(0.0f);
      break;
    default:
      BLI_assert_unreachable();
      break;
  }

  const float4x4 view = math::invert(viewinv);

  auto projection_func = [&](const float3 position) {
    return float2(math::transform_point(viewinv, position));
  };

  auto reprojection_func = [&](const float2 position) {
    return math::transform_point(view, float3(position, 0.0f));
  };

  geometry::foreach_real_geometry(geometry, [&](GeometrySet &geometry) {
    if (GreasePencil *grease_pencil = geometry.get_grease_pencil_for_write()) {

      Vector<double2> r_cdt_verts;
      Vector<int2> r_cdt_edges;

      using namespace bke::greasepencil;

      IndexMaskMemory memory;
      Vector<IndexMask> hints_per_layer;
      Vector<Vector<float2>> hints_points;

      for (const int layer_index : grease_pencil->layers().index_range()) {
        Drawing *drawing = grease_pencil->get_eval_drawing(grease_pencil->layer(layer_index));
        if (drawing == nullptr) {
          continue;
        }
        bke::CurvesGeometry &curves = drawing->strokes_for_write();
        const OffsetIndices<int> points_by_curve = curves.points_by_curve();
        const Span<float3> positions = curves.positions();
        const VArray<bool> cyclic = curves.cyclic();

        std::optional<FieldEvaluator> curve_evaluator;
        std::optional<bke::CurvesFieldContext> curves_field_context;

        curves_field_context.emplace(bke::CurvesFieldContext(curves, bke::AttrDomain::Curve));
        curve_evaluator.emplace(*curves_field_context, curves.curves_num());
        curve_evaluator->add(group_index);
        curve_evaluator->add(is_hint);
        curve_evaluator->evaluate();

        const VArray<int> groups = curve_evaluator->get_evaluated<int>(0);
        const VArray<bool> is_hint_ = curve_evaluator->get_evaluated<bool>(1);

        const IndexMask hint_curves = IndexMask::from_bools(is_hint_, memory);
        hints_per_layer.append(hint_curves);

        hint_curves.foreach_index([&](const int curve_i) {
          const IndexRange points = points_by_curve[curve_i];

          hints_points.append({});
          for (const int point_i : points) {
            const float3 position_i = positions[point_i];
            hints_points.last().append(projection_func(position_i));
          }
        });

        const IndexMask not_hint_curves = IndexMask::from_bools_inverse(is_hint_, memory);
        not_hint_curves.foreach_index([&](const int curve_i) {
          const IndexRange points = points_by_curve[curve_i];

          const int edge_offset = r_cdt_verts.size();

          for (const int point_i : points) {
            const float3 position_i = positions[point_i];
            r_cdt_verts.append(double2(projection_func(position_i)));
          }

          for (const int i : points.index_range().drop_back(1)) {
            r_cdt_edges.append(int2(i + edge_offset, i + 1 + edge_offset));
          }
          if (cyclic[curve_i]) {
            r_cdt_edges.append(int2(points.size() - 1 + edge_offset, edge_offset));
          }
        });
      }

      if (r_cdt_verts.is_empty()) {
        return;
      }

      Bounds<double2> bound = *bounds::min_max(r_cdt_verts.as_span());

      /* Pad by enough that all edges connected to the boundary are longer than any edge inside the
       * shape. */
      bound.pad(math::max(bound.size().x, bound.size().y) * 1.1f);

      const std::array<double2, 4> corners = bounds::corners(bound);
      r_cdt_verts.extend(corners);

      std::optional<meshintersect::CDT_input<double>> input;
      {
        meshintersect::CDT_input<double> input_temp;
        input_temp.needed_ids = CDT_ORIG_EDGES | CDT_ORIG_VERTS;
        input_temp.vert = r_cdt_verts;
        input_temp.edge = r_cdt_edges;

        input = std::make_optional(input_temp);
      }

      meshintersect::CDT_result<double> result = delaunay_2d_calc(*input, CDT_FULL);

      const IndexRange src_boundary_points = input->vert.index_range().take_back(4);

      Array<bool> is_source_edge(result.edge.size(), false);

      threading::parallel_for(is_source_edge.index_range(), 512, [&](const IndexRange range) {
        for (const int64_t edge_index : range) {
          for (const uint32_t orig_id : result.edge_orig[edge_index]) {
            if (orig_id < result.face_edge_offset) {
              is_source_edge[edge_index] = true;
            }
          }
        }
      });

      const Array<int3> tri_edges = get_all_triangle_edges(result.edge.as_span(),
                                                           result.face.as_span());
      const Array<int3> tri_adjacency = get_all_triangle_adjacency(
          result.edge.size(), result.face.as_span(), tri_edges);
      const Array<float> edge_weights = get_edge_weights(result.edge.as_span(),
                                                         result.vert.as_span());

      auto get_tri_for_point = [&](const float2 &v) {
        for (const int tri_index : result.face.index_range()) {
          const Vector<int> &tri = result.face[tri_index];
          const float2 pos_0 = float2(result.vert[tri[0]]);
          const float2 pos_1 = float2(result.vert[tri[1]]);
          const float2 pos_2 = float2(result.vert[tri[2]]);

          /* Skip triangles that have points too close together. */
          if (math::almost_equal_relative(pos_0, pos_1, 1e-4f) ||
              math::almost_equal_relative(pos_1, pos_2, 1e-4f) ||
              math::almost_equal_relative(pos_2, pos_0, 1e-4f))
          {
            continue;
          }

          if (isect_point_tri_v2(v, pos_0, pos_1, pos_2) != 0) {
            return tri_index;
          }
        }

        return NULL_INDEX;
      };

      /* Check if a triangle is touches the boundary. */
      auto is_tri_connected_to_boundary = [&](const int tri_index) {
        const Vector<int> &tri = result.face[tri_index];

        for (const int j : IndexRange(3)) {
          for (const int orig_point : result.vert_orig[tri[j]]) {
            if (src_boundary_points.contains(orig_point)) {
              return true;
            }
          }
        }

        return false;
      };

      /* Get the first triangle that is touching the bounding box. */
      auto get_first_boundary_tri = [&]() {
        for (const int tri_index : result.face.index_range()) {
          if (is_tri_connected_to_boundary(tri_index)) {
            return tri_index;
          }
        }
        BLI_assert_unreachable();
        return NULL_INDEX;
      };

      Array<float> tri_max_weight = get_tri_max_weight(result.face.size(),
                                                       tri_adjacency.as_span(),
                                                       tri_edges.as_span(),
                                                       edge_weights.as_span(),
                                                       is_source_edge.as_span());

      Array<int> tri_hint_index(result.face.size(), NULL_INDEX);
      Array<float> tri_weights(result.face.size(), 0.0f);

      /* Each `hint` is the source of a fill region, each `hint` can have multiple points in it. */
      int hint_index = 0;

      /* Boundary. */
      int hint_tri_index = get_first_boundary_tri();
      add_weights_for_tri(tri_adjacency.as_span(),
                          tri_edges.as_span(),
                          edge_weights.as_span(),
                          tri_max_weight.as_span(),
                          is_source_edge.as_span(),
                          hint_tri_index,
                          hint_index,
                          tri_hint_index.as_mutable_span(),
                          tri_weights.as_mutable_span());
      hint_index++;

      for (const int hints_curve_i : hints_points.index_range()) {
        const Span<float2> hint_points = hints_points[hints_curve_i];

        Set<int> tris_for_hint;
        for (const int i : hint_points.index_range()) {
          const int hint_tri_index = get_tri_for_point(hint_points[i]);
          if (hint_tri_index != NULL_INDEX && !is_tri_connected_to_boundary(hint_tri_index)) {
            tris_for_hint.add(hint_tri_index);
          }
        }

        for (const int hint_tri_index : tris_for_hint) {
          /* Add the mouse fill again to make sure it as highest priority. */
          add_weights_for_tri(tri_adjacency.as_span(),
                              tri_edges.as_span(),
                              edge_weights.as_span(),
                              tri_max_weight.as_span(),
                              is_source_edge.as_span(),
                              hint_tri_index,
                              hint_index,
                              tri_hint_index.as_mutable_span(),
                              tri_weights.as_mutable_span());
        }
        hint_index++;
      }

      for (const int layer_index : grease_pencil->layers().index_range()) {
        Drawing *drawing = grease_pencil->get_eval_drawing(grease_pencil->layer(layer_index));
        if (drawing == nullptr) {
          continue;
        }
        bke::CurvesGeometry &curves = drawing->strokes_for_write();

        const IndexMask &hints = hints_per_layer[layer_index];

        if (hints.is_empty()) {
          continue;
        }

        hints.foreach_index([&](const int hints_curve_i, const int hint_pos) {
          /* TODO. */
          const int hint_index = hint_pos + 1;

          Array<bool> tri_to_fill(result.face.size(), false);

          threading::parallel_for(result.face.index_range(), 512, [&](const IndexRange range) {
            for (const int64_t tri_index : range) {
              if (tri_hint_index[tri_index] == hint_index) {
                tri_to_fill[tri_index] = true;
              }
            }
          });

          const std::optional<EdgeCurves> edge_curves = create_connected_edges_from_fill(
              tri_to_fill, false, tri_adjacency, tri_edges, result.edge.as_span());

          if (!edge_curves) {
            return;
          }

          /* Because all of the curves are cyclical and have more than 2 points:
           * They have the same number of edges as vertices. */
          const OffsetIndices<int> output_verts_offset = OffsetIndices<int>(
              edge_curves->offset_data);

          if (output_verts_offset.total_size() == 0) {
            return;
          }

          const int src_num_points = curves.points_num();
          const int src_num_curves = curves.curves_num();
          const int added_num_points = output_verts_offset.total_size();
          const int added_num_curves = output_verts_offset.size();

          curves.resize(src_num_points + added_num_points, src_num_curves + added_num_curves);
          MutableSpan<int> offsets = curves.offsets_for_write();
          for (const int i : output_verts_offset.index_range()) {
            offsets[i + src_num_curves] = output_verts_offset.data()[i] + src_num_points;
          }

          MutableSpan<float3> positions = curves.positions_for_write();

          threading::parallel_for(
              output_verts_offset.index_range(), 512, [&](const IndexRange range) {
                for (const int64_t curve_i : range) {
                  const IndexRange edges_range = output_verts_offset[curve_i];
                  for (const int point_i : edges_range) {
                    const int edge_index = edge_curves->edges[point_i];
                    const bool reversed = edge_curves->reversed[point_i];
                    const int2 edge = result.edge[edge_index];
                    const int vert_id = reversed ? edge[1] : edge[0];

                    const float2 pos_2d = float2(result.vert[vert_id]);
                    positions[src_num_points + point_i] = reprojection_func(pos_2d);
                  }
                }
              });

          const int src_curve = hints_curve_i;
          const IndexRange dst_curves = IndexRange::from_begin_size(src_num_curves,
                                                                    added_num_curves);

          curves.cyclic_for_write().slice(dst_curves).fill(true);
          curves.fill_curve_types(dst_curves, CURVE_TYPE_POLY);

          bke::MutableAttributeAccessor attributes = curves.attributes_for_write();

          bke::SpanAttributeWriter<int> fill_ids = attributes.ensure_for_write_span<int>(
              "fill_id", bke::AttrDomain::Curve);
          /* Set new fill ids to zero, because it will have uninitialized memory otherwise.
           * Then get the #VArray of all fill ids to compute a new one. */
          fill_ids.span.slice(dst_curves).fill(0);
          fill_ids.span.slice(dst_curves)
              .fill(bke::greasepencil::get_next_available_fill_id(fill_ids.span.varray()));
          fill_ids.finish();

          bke::SpanAttributeWriter<bool> hide_strokes = attributes.ensure_for_write_span<bool>(
              "hide_stroke", bke::AttrDomain::Curve);
          hide_strokes.span.slice(dst_curves).fill(true);
          hide_strokes.finish();

          const OffsetIndices<int> points_by_curve = curves.points_by_curve();

          attributes.foreach_attribute([&](const bke::AttributeIter &iter) {
            if (iter.domain != bke::AttrDomain::Point) {
              return;
            }
            if (iter.data_type == bke::AttrType::String) {
              return;
            }
            if (iter.name == "position") {
              return;
            }
            bke::GSpanAttributeWriter dst = attributes.lookup_for_write_span(iter.name);
            if (!dst) {
              return;
            }

            GMutableSpan attribute_data = dst.span;
            bke::attribute_math::to_static_type(attribute_data.type(), [&]<typename T>() {
              MutableSpan<T> span_data = attribute_data.typed<T>();

              span_data.slice(points_by_curve[dst_curves])
                  .fill(span_data[points_by_curve[src_curve].first()]);
            });

            dst.finish();
          });

          attributes.foreach_attribute([&](const bke::AttributeIter &iter) {
            if (iter.domain != bke::AttrDomain::Curve) {
              return;
            }
            if (iter.data_type == bke::AttrType::String) {
              return;
            }
            if (ELEM(iter.name, "fill_id", "hide_stroke")) {
              return;
            }
            bke::GSpanAttributeWriter dst = attributes.lookup_for_write_span(iter.name);
            if (!dst) {
              return;
            }

            GMutableSpan attribute_data = dst.span;
            bke::attribute_math::to_static_type(attribute_data.type(), [&]<typename T>() {
              MutableSpan<T> span_data = attribute_data.typed<T>();

              span_data.slice(dst_curves).fill(span_data[src_curve]);
            });

            dst.finish();
          });
        });

        drawing->tag_topology_changed();
      }
    }
  });

  params.set_output("Geometry"_ustr, std::move(geometry));
}

static void node_register()
{
  static blender::bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeDelaunayFill"_ustr);
  ntype.ui_name = "Delaunay Fill";
  ntype.ui_description = "Generate fills curves";
  ntype.nclass = NODE_CLASS_GEOMETRY;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.default_width = bke::NodeWidth::_160;
  blender::bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_delaunay_fill_cc
