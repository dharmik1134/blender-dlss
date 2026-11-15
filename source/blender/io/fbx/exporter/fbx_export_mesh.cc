/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_mesh.hh"

#include <algorithm>

#include "BKE_attribute.hh"
#include "BKE_lib_id.hh"
#include "BKE_mesh.hh"
#include "BKE_mesh_mapping.hh"
#include "BKE_mesh_tangent.hh"
#include "BKE_mesh_types.hh"
#include "BLI_color.hh"
#include "BLI_hash.hh"
#include "BLI_math_vector.hh"
#include "BLI_vector_set.hh"
#include "DNA_mesh_types.h"
#include "GEO_mesh_triangulate.hh"
#include "IO_fbx.hh"

namespace blender::io::fbx {

static Mesh *triangulate_mesh(const Mesh &mesh)
{
  const OffsetIndices faces = mesh.faces();
  bool needs_triangulation = false;
  for (const int face : faces.index_range()) {
    if (faces[face].size() > 3) {
      needs_triangulation = true;
      break;
    }
  }
  if (!needs_triangulation) {
    return nullptr;
  }

  /* Carry decoded corner normals through triangulation to preserve the original shading. */
  Mesh *source = BKE_mesh_copy_for_eval(mesh);
  const StringRef normal_attribute = ".fbx_triangulate_normal";
  bke::SpanAttributeWriter<float3> normals =
      source->attributes_for_write().lookup_or_add_for_write_only_span<float3>(
          normal_attribute, bke::AttrDomain::Corner);
  normals.span.copy_from(mesh.corner_normals());
  normals.finish();

  Mesh *result = geometry::mesh_triangulate(*source,
                                            IndexMask(source->faces_num),
                                            geometry::TriangulateNGonMode::Beauty,
                                            geometry::TriangulateQuadMode::ShortEdge,
                                            {})
                     .value();
  BKE_id_free(nullptr, source);

  bke::MutableAttributeAccessor attributes = result->attributes_for_write();
  bke::SpanAttributeWriter<float3> result_normals = attributes.lookup_for_write_span<float3>(
      normal_attribute);
  bke::mesh_set_custom_normals_normalized(*result, result_normals.span);
  result_normals.finish();
  attributes.remove(normal_attribute);
  return result;
}

static ufbxw_vec3_buffer float3_span_to_vec3_buffer(ufbxw_scene *fscene, const Span<float3> input)
{
  ufbxw_vec3_buffer buffer = ufbxw_create_vec3_buffer(fscene, input.size());
  ufbxw_vec3_list dst = ufbxw_edit_vec3_buffer(fscene, buffer);
  for (int64_t i : input.index_range()) {
    dst.data[i] = {input[i].x, input[i].y, input[i].z};
  }
  return buffer;
}

static ufbxw_vec4_buffer color_span_to_vec4_buffer(ufbxw_scene *fscene,
                                                   const Span<ColorGeometry4f> input,
                                                   bool make_srgb)
{
  ufbxw_vec4_buffer buffer = ufbxw_create_vec4_buffer(fscene, input.size());
  ufbxw_vec4_list dst = ufbxw_edit_vec4_buffer(fscene, buffer);
  for (int64_t i : input.index_range()) {
    float4 color(input[i]);
    if (make_srgb) {
      linearrgb_to_srgb_v4(color, color);
    }
    dst.data[i] = {color.x, color.y, color.z, color.w};
  }
  return buffer;
}

struct UVIndexedBuffer {
  ufbxw_vec2_buffer values;
  ufbxw_int_buffer indices;
};

struct UVVertex {
  float2 uv;
  int vertex;

  uint64_t hash() const
  {
    return get_default_hash(uv, vertex);
  }
  bool operator==(const UVVertex &other) const
  {
    return uv == other.uv && vertex == other.vertex;
  }
};

static UVIndexedBuffer uv_span_to_buffer(ufbxw_scene *fscene,
                                         const Span<float2> uvs,
                                         const Span<int> corners)
{
  BLI_assert(uvs.size() == corners.size());

  /* Make an indexed UV list by deduplicating (U, V, vertex index).
   * Taking vertex index into account is needed so that separate UV islands
   * do not share UV entries, even if they happen to be with the same values,
   * see https://projects.blender.org/blender/blender-addons/issues/57308 */
  VectorSet<UVVertex> uv_triplets;
  uv_triplets.reserve(uvs.size());
  ufbxw_int_buffer indices = ufbxw_create_int_buffer(fscene, corners.size());
  ufbxw_int_list indices_dst = ufbxw_edit_int_buffer(fscene, indices);
  for (int64_t i : corners.index_range()) {
    const UVVertex triplet = {uvs[i], corners[i]};
    int64_t index = uv_triplets.index_of_or_add(triplet);
    indices_dst.data[i] = int(index);
  }

  ufbxw_vec2_buffer buffer = ufbxw_create_vec2_buffer(fscene, uv_triplets.size());
  ufbxw_vec2_list buffer_dst = ufbxw_edit_vec2_buffer(fscene, buffer);
  for (int64_t i : uv_triplets.index_range()) {
    buffer_dst.data[i] = {uv_triplets[i].uv.x, uv_triplets[i].uv.y};
  }
  return {buffer, indices};
}

static void export_normals(ufbxw_scene *fscene,
                           ufbxw_mesh fmesh,
                           const Mesh &mesh,
                           const Span<int> loose_vertices)
{
  /* Note: only use point or corner normals; not many other software understands
   * "by polygon" normals mapping (#117470). */
  const bool use_corners = mesh.normals_domain() != bke::MeshNormalDomain::Point;
  Span<float3> normals = use_corners ? mesh.corner_normals() : mesh.vert_normals();
  Array<float3> expanded_normals;
  if (use_corners && !loose_vertices.is_empty()) {
    expanded_normals.reinitialize(normals.size() + loose_vertices.size());
    expanded_normals.as_mutable_span().take_front(normals.size()).copy_from(normals);
    const Span<float3> vertex_normals = mesh.vert_normals();
    for (const int64_t i : loose_vertices.index_range()) {
      expanded_normals[normals.size() + i] = vertex_normals[loose_vertices[i]];
    }
    normals = expanded_normals;
  }
  ufbxw_mesh_attribute_desc desc = {};
  desc.mapping = use_corners ? UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX :
                               UFBXW_ATTRIBUTE_MAPPING_VERTEX;

  /* Unity requires unshared vertex normals (#123088) and shape-key normals (!126491). */
  if (use_corners && !mesh.key) {
    VectorSet<float3> unique_normals;
    unique_normals.reserve(normals.size());
    const ufbxw_int_buffer indices = ufbxw_create_int_buffer(fscene, normals.size());
    const ufbxw_int_list dst = ufbxw_edit_int_buffer(fscene, indices);
    for (const int64_t i : normals.index_range()) {
      dst.data[i] = int(unique_normals.index_of_or_add(normals[i]));
    }
    desc.values = float3_span_to_vec3_buffer(fscene, unique_normals.as_span()).id;
    desc.indices = indices.id;
  }
  else {
    desc.values = float3_span_to_vec3_buffer(fscene, normals).id;
    const ufbxw_int_buffer indices = ufbxw_create_int_buffer(fscene, normals.size());
    const ufbxw_int_list dst = ufbxw_edit_int_buffer(fscene, indices);
    for (const int64_t i : normals.index_range()) {
      dst.data[i] = int(i);
    }
    desc.indices = indices.id;
  }
  ufbxw_mesh_set_attribute(fscene, fmesh, UFBXW_MESH_ATTRIBUTE_NORMAL, 0, &desc);
}

/* FBX edges refer to the first corner of a polygon side, not to vertex pairs. */
static Vector<int> export_edges(ufbxw_scene *fscene,
                                ufbxw_mesh fmesh,
                                const Mesh &mesh,
                                const Span<int> loose_edges)
{
  VectorSet<int2> unique_edges;
  Vector<int> corners;
  Vector<int> edge_indices;
  for (const int corner : mesh.corner_edges().index_range()) {
    const int edge = mesh.corner_edges()[corner];
    const int2 vertices = mesh.edges()[edge];
    const int2 key = {std::min(vertices.x, vertices.y), std::max(vertices.x, vertices.y)};
    if (unique_edges.add(key)) {
      corners.append(corner);
      edge_indices.append(edge);
    }
  }
  for (const int64_t i : loose_edges.index_range()) {
    const int edge = loose_edges[i];
    const int2 vertices = mesh.edges()[edge];
    const int2 key = {std::min(vertices.x, vertices.y), std::max(vertices.x, vertices.y)};
    if (unique_edges.add(key)) {
      corners.append(mesh.corners_num + int(i) * 2);
      edge_indices.append(edge);
    }
  }
  ufbxw_mesh_set_fbx_edges(
      fscene, fmesh, ufbxw_view_int_array(fscene, corners.data(), corners.size()));
  return edge_indices;
}

static void export_smoothing(ufbxw_scene *fscene,
                             ufbxw_mesh fmesh,
                             const Mesh &mesh,
                             const Span<int> edge_indices,
                             const int loose_faces,
                             const eFBXSmoothingMode mode)
{
  if (mode == eFBXSmoothingMode::Normals) {
    return;
  }
  const bke::AttributeAccessor attributes = mesh.attributes();
  const VArraySpan sharp_faces = *attributes.lookup_or_default<bool>(
      "sharp_face", bke::AttrDomain::Face, false);
  const VArraySpan sharp_edges = *attributes.lookup_or_default<bool>(
      "sharp_edge", bke::AttrDomain::Edge, false);
  ufbxw_mesh_attribute_desc desc = {};
  if (mode == eFBXSmoothingMode::Edge) {
    Array<int> face_counts(mesh.edges_num, 0);
    Array<bool> flat_face_edges(mesh.edges_num, false);
    for (const int face : mesh.faces().index_range()) {
      for (const int corner : mesh.faces()[face]) {
        const int edge = mesh.corner_edges()[corner];
        face_counts[edge]++;
        flat_face_edges[edge] |= sharp_faces[face];
      }
    }
    const ufbxw_int_buffer values = ufbxw_create_int_buffer(fscene, edge_indices.size());
    const ufbxw_int_list dst = ufbxw_edit_int_buffer(fscene, values);
    for (const int64_t i : edge_indices.index_range()) {
      const int edge = edge_indices[i];
      dst.data[i] = !sharp_edges[edge] && !flat_face_edges[edge] && face_counts[edge] > 0 &&
                    face_counts[edge] <= 2;
    }
    desc.mapping = UFBXW_ATTRIBUTE_MAPPING_EDGE;
    desc.values = values.id;
  }
  else if (mode == eFBXSmoothingMode::Face) {
    const ufbxw_int_buffer values = ufbxw_create_int_buffer(fscene, mesh.faces_num + loose_faces);
    const ufbxw_int_list dst = ufbxw_edit_int_buffer(fscene, values);
    for (const int face : mesh.faces().index_range()) {
      dst.data[face] = !sharp_faces[face];
    }
    std::fill_n(dst.data + mesh.faces_num, loose_faces, 0);
    desc.mapping = UFBXW_ATTRIBUTE_MAPPING_POLYGON;
    desc.values = values.id;
  }
  else {
    int group_count;
    int *groups = BKE_mesh_calc_smoothgroups_bitflags(mesh.edges_num,
                                                      mesh.verts_num,
                                                      mesh.faces(),
                                                      mesh.corner_edges(),
                                                      mesh.corner_verts(),
                                                      sharp_edges,
                                                      sharp_faces,
                                                      true,
                                                      &group_count);
    desc.mapping = UFBXW_ATTRIBUTE_MAPPING_POLYGON;
    const ufbxw_int_buffer values = ufbxw_create_int_buffer(fscene, mesh.faces_num + loose_faces);
    const ufbxw_int_list dst = ufbxw_edit_int_buffer(fscene, values);
    std::copy_n(groups, mesh.faces_num, dst.data);
    std::fill_n(dst.data + mesh.faces_num, loose_faces, 0);
    desc.values = values.id;
    MEM_delete(groups);
  }
  ufbxw_mesh_set_attribute(fscene, fmesh, UFBXW_MESH_ATTRIBUTE_SMOOTHING, 0, &desc);
}

static void export_tangents(ufbxw_scene *fscene,
                            ufbxw_mesh fmesh,
                            const Mesh &mesh,
                            const Span<VArraySpan<float2>> uv_maps,
                            const Span<StringRefNull> uv_names,
                            const int loose_corners)
{
  if (uv_maps.is_empty() || mesh.corner_tris().is_empty()) {
    return;
  }
  Vector<Span<float2>> uv_spans;
  for (const VArraySpan<float2> &uv_map : uv_maps) {
    uv_spans.append(uv_map);
  }
  const VArraySpan sharp_faces = *mesh.attributes().lookup_or_default<bool>(
      "sharp_face", bke::AttrDomain::Face, false);
  const Array<Array<float4>> tangents = bke::mesh::calc_uv_tangents(mesh.vert_positions(),
                                                                    mesh.faces(),
                                                                    mesh.corner_verts(),
                                                                    mesh.corner_tris(),
                                                                    mesh.corner_tri_faces(),
                                                                    sharp_faces,
                                                                    mesh.vert_normals(),
                                                                    mesh.face_normals(),
                                                                    mesh.corner_normals(),
                                                                    uv_spans);
  const Span<float3> normals = mesh.corner_normals();
  for (const int set : tangents.index_range()) {
    const ufbxw_vec3_buffer tangent_buffer = ufbxw_create_vec3_buffer(
        fscene, normals.size() + loose_corners);
    const ufbxw_vec3_buffer binormal_buffer = ufbxw_create_vec3_buffer(
        fscene, normals.size() + loose_corners);
    const ufbxw_vec3_list tangent_dst = ufbxw_edit_vec3_buffer(fscene, tangent_buffer);
    const ufbxw_vec3_list binormal_dst = ufbxw_edit_vec3_buffer(fscene, binormal_buffer);
    for (const int corner : normals.index_range()) {
      const float4 tangent = tangents[set][corner];
      const float3 t(tangent.x, tangent.y, tangent.z);
      const float3 b = math::cross(normals[corner], t) * tangent.w;
      tangent_dst.data[corner] = {t.x, t.y, t.z};
      binormal_dst.data[corner] = {b.x, b.y, b.z};
    }
    for (const int corner : IndexRange(normals.size(), loose_corners)) {
      tangent_dst.data[corner] = {0, 0, 0};
      binormal_dst.data[corner] = {0, 0, 0};
    }
    ufbxw_mesh_set_tangents(
        fscene, fmesh, set, tangent_buffer, UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX);
    ufbxw_mesh_set_binormals(
        fscene, fmesh, set, binormal_buffer, UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX);
    ufbxw_mesh_set_attribute_name(
        fscene, fmesh, UFBXW_MESH_ATTRIBUTE_TANGENT, set, uv_names[set].c_str());
    ufbxw_mesh_set_attribute_name(
        fscene, fmesh, UFBXW_MESH_ATTRIBUTE_BINORMAL, set, uv_names[set].c_str());
  }
}

static void export_material_indices(ufbxw_scene *fscene,
                                    ufbxw_mesh fmesh,
                                    const Mesh &mesh,
                                    const int loose_faces)
{
  if (mesh.totcol == 0) {
    return;
  }
  const VArray<int> material_indices = *mesh.attributes().lookup_or_default<int>(
      "material_index", bke::AttrDomain::Face, 0);
  Vector<int> values;
  values.reserve(mesh.faces_num + loose_faces);
  bool all_same = true;
  for (const int face : mesh.faces().index_range()) {
    const int material = material_indices[face];
    const int index = material >= 0 && material < mesh.totcol ? material : 0;
    all_same &= values.is_empty() || values.first() == index;
    values.append(index);
  }
  if (loose_faces > 0) {
    all_same &= values.is_empty() || values.first() == 0;
    values.append_n_times(0, loose_faces);
  }
  if (all_same) {
    ufbxw_mesh_set_single_material(fscene, fmesh, values.is_empty() ? 0 : values.first());
  }
  else {
    ufbxw_mesh_set_face_material(
        fscene, fmesh, ufbxw_view_int_array(fscene, values.data(), values.size()));
  }
}

ufbxw_mesh export_mesh(ufbxw_scene *fscene, const Mesh *mesh, const FBXExportParams &params)
{
  ufbxw_mesh fmesh = ufbxw_create_mesh(fscene);
  ufbxw_set_name(fscene, fmesh.id, BKE_id_name(mesh->id));

  Mesh *triangulated = params.triangulate_meshes ? triangulate_mesh(*mesh) : nullptr;
  if (triangulated) {
    mesh = triangulated;
  }

  const Span<float3> positions = mesh->vert_positions();
  Span<int> corners = mesh->corner_verts();
  Span<int> face_offsets = mesh->face_offsets();
  Vector<int> loose_edges;
  Vector<int> loose_vertices;
  Vector<int> expanded_corners;
  Vector<int> expanded_offsets;
  if (params.export_loose_edges) {
    mesh->loose_edges().foreach_index([&](const int edge) {
      loose_edges.append(edge);
      const int2 vertices = mesh->edges()[edge];
      loose_vertices.append(vertices.x);
      loose_vertices.append(vertices.y);
    });
  }
  if (!loose_edges.is_empty()) {
    /* FBX represents loose edges as two-corner polygons appended after the faces. */
    expanded_corners.extend(corners);
    expanded_corners.extend(loose_vertices);
    expanded_offsets.extend(face_offsets);
    if (expanded_offsets.is_empty()) {
      expanded_offsets.append(0);
    }
    for (const int64_t i : loose_edges.index_range()) {
      expanded_offsets.append(mesh->corners_num + int(i + 1) * 2);
    }
    corners = expanded_corners;
    face_offsets = expanded_offsets;
  }

  ufbxw_vec3_buffer vertex_buffer = float3_span_to_vec3_buffer(fscene, positions);
  ufbxw_mesh_set_vertices(fscene, fmesh, vertex_buffer);

  export_normals(fscene, fmesh, *mesh, loose_vertices);

  ufbxw_int_buffer indices_buf = ufbxw_view_int_array(fscene, corners.data(), corners.size());
  ufbxw_int_buffer offsets_buf = ufbxw_view_int_array(
      fscene, face_offsets.data(), face_offsets.size());
  ufbxw_mesh_set_polygons(fscene, fmesh, indices_buf, offsets_buf);

  const Vector<int> edge_indices = export_edges(fscene, fmesh, *mesh, loose_edges);
  export_smoothing(fscene, fmesh, *mesh, edge_indices, loose_edges.size(), params.smoothing);

  /* Attributes */
  Vector<ufbxw_vec4_buffer> color_buffers;
  Vector<StringRefNull> color_names;
  Vector<UVIndexedBuffer> uv_buffers;
  Vector<VArraySpan<float2>> uv_maps;
  Vector<StringRefNull> uv_names;
  const bke::AttributeAccessor attributes = mesh->attributes();
  attributes.foreach_attribute([&](const bke::AttributeIter &iter) {
    if (iter.name[0] == '.' || iter.domain == bke::AttrDomain::Edge ||
        ELEM(iter.name,
             "position",
             "material_index",
             "velocity",
             "crease_vert",
             "custom_normal",
             "sharp_face"))
    {
      return;
    }
    if (iter.domain == bke::AttrDomain::Corner && iter.data_type == bke::AttrType::Float2) {
      /* UV coordinate. */
      VArraySpan attr_data = *iter.get<float2>(bke::AttrDomain::Corner);
      if (attr_data.is_empty() && loose_vertices.is_empty()) {
        return;
      }
      Span<float2> uvs = attr_data;
      Array<float2> expanded_uvs;
      if (!loose_vertices.is_empty()) {
        expanded_uvs.reinitialize(corners.size());
        expanded_uvs.as_mutable_span().take_front(uvs.size()).copy_from(uvs);
        expanded_uvs.as_mutable_span().drop_front(uvs.size()).fill(float2(0));
        uvs = expanded_uvs;
      }
      UVIndexedBuffer uv_buf = uv_span_to_buffer(fscene, uvs, corners);
      uv_buffers.append(uv_buf);
      if (params.export_tangents) {
        uv_maps.append(std::move(attr_data));
      }
      uv_names.append(iter.name);
    }
    else if (ELEM(iter.data_type, bke::AttrType::ColorFloat, bke::AttrType::ColorByte) &&
             params.vertex_colors != eFBXVertexColorMode::None)
    {
      /* Vertex color: always emit them at face corners, since ByVertex is not
       * properly understood by some software. */
      const VArraySpan attr_data = *iter.get<ColorGeometry4f>(bke::AttrDomain::Corner);
      if (attr_data.is_empty() && loose_vertices.is_empty()) {
        return;
      }
      Span<ColorGeometry4f> colors = attr_data;
      Array<ColorGeometry4f> expanded_colors;
      if (!loose_vertices.is_empty()) {
        expanded_colors.reinitialize(corners.size());
        expanded_colors.as_mutable_span().take_front(colors.size()).copy_from(colors);
        expanded_colors.as_mutable_span()
            .drop_front(colors.size())
            .fill(ColorGeometry4f(0, 0, 0, 0));
        /* Point colors also apply to loose-edge endpoints; corner colors have no source there. */
        if (iter.domain == bke::AttrDomain::Point) {
          const VArraySpan point_colors = *iter.get<ColorGeometry4f>(bke::AttrDomain::Point);
          for (const int64_t i : loose_vertices.index_range()) {
            expanded_colors[colors.size() + i] = point_colors[loose_vertices[i]];
          }
        }
        colors = expanded_colors;
      }
      ufbxw_vec4_buffer color_buf = color_span_to_vec4_buffer(
          fscene, colors, params.vertex_colors == eFBXVertexColorMode::sRGB);
      if (iter.name == StringRef(mesh->active_color_attribute)) {
        /* Make active color always be exported first, since some
         * software only takes in the first vertex color. */
        color_buffers.prepend(color_buf);
        color_names.prepend(iter.name);
      }
      else {
        color_buffers.append(color_buf);
        color_names.append(iter.name);
      }
    }
  });
  for (int i = 0; i < color_buffers.size(); i++) {
    ufbxw_mesh_set_colors(
        fscene, fmesh, i, color_buffers[i], UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX);
    ufbxw_mesh_set_attribute_name(
        fscene, fmesh, UFBXW_MESH_ATTRIBUTE_COLOR, i, color_names[i].c_str());
  }
  for (int i = 0; i < uv_buffers.size(); i++) {
    ufbxw_mesh_set_uvs_indexed(fscene,
                               fmesh,
                               i,
                               uv_buffers[i].values,
                               uv_buffers[i].indices,
                               UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX);
    ufbxw_mesh_set_attribute_name(fscene, fmesh, UFBXW_MESH_ATTRIBUTE_UV, i, uv_names[i].c_str());
  }
  if (params.export_tangents) {
    export_tangents(fscene, fmesh, *mesh, uv_maps, uv_names, loose_vertices.size());
  }

  export_material_indices(fscene, fmesh, *mesh, loose_edges.size());

  //@TODO: shape keys

  if (triangulated) {
    BKE_id_free(nullptr, triangulated);
  }
  return fmesh;
}

}  // namespace blender::io::fbx
