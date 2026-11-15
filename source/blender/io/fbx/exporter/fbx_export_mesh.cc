/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_mesh.hh"

#include "BKE_attribute.hh"
#include "BKE_lib_id.hh"
#include "BKE_mesh_types.hh"
#include "BLI_color.hh"
#include "BLI_vector_set.hh"
#include "DNA_mesh_types.h"
#include "IO_fbx.hh"

namespace blender::io::fbx {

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
                                                   const VArraySpan<ColorGeometry4f> &input,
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

static UVIndexedBuffer uv_span_to_buffer(ufbxw_scene *fscene,
                                         const Span<float2> uvs,
                                         const Span<int> corners)
{
  BLI_assert(uvs.size() == corners.size());

  /* Make an indexed UV list by deduplicating (U, V, vertex index) triplets.
   * Taking vertex index into account is needed so that separate UV islands
   * do not share UV entries, even if they happen to be with the same values,
   * see https://projects.blender.org/blender/blender-addons/issues/57308 */
  VectorSet<float3> uv_triplets;
  uv_triplets.reserve(uvs.size());
  ufbxw_int_buffer indices = ufbxw_create_int_buffer(fscene, corners.size());
  ufbxw_int_list indices_dst = ufbxw_edit_int_buffer(fscene, indices);
  for (int64_t i : corners.index_range()) {
    float3 triplet = {uvs[i].x, uvs[i].y, float(corners[i])};
    int64_t index = uv_triplets.index_of_or_add(triplet);
    indices_dst.data[i] = int(index);
  }

  ufbxw_vec2_buffer buffer = ufbxw_create_vec2_buffer(fscene, uv_triplets.size());
  ufbxw_vec2_list buffer_dst = ufbxw_edit_vec2_buffer(fscene, buffer);
  for (int64_t i : uv_triplets.index_range()) {
    buffer_dst.data[i] = {uv_triplets[i].x, uv_triplets[i].y};
  }
  return {buffer, indices};
}

ufbxw_mesh export_mesh(ufbxw_scene *fscene, const Mesh *mesh, const FBXExportParams &params)
{
  ufbxw_mesh fmesh = ufbxw_create_mesh(fscene);
  ufbxw_set_name(fscene, fmesh.id, BKE_id_name(mesh->id));

  const Span<float3> positions = mesh->vert_positions();
  const Span<int> corners = mesh->corner_verts();
  const Span<int> face_offsets = mesh->face_offsets();

  ufbxw_vec3_buffer vertex_buffer = float3_span_to_vec3_buffer(fscene, positions);
  ufbxw_mesh_set_vertices(fscene, fmesh, vertex_buffer);

  const bke::MeshNormalDomain normals_domain = mesh->normals_domain();
  /* Note: only use point or corner normals; not many other software understands
   * "by polygon" normals mapping (#117470). */
  const bool use_corner_normals = normals_domain != bke::MeshNormalDomain::Point;
  const Span<float3> normals = use_corner_normals ? mesh->corner_normals() : mesh->vert_normals();
  ufbxw_vec3_buffer normals_buffer = float3_span_to_vec3_buffer(fscene, normals);
  ufbxw_mesh_set_normals(fscene,
                         fmesh,
                         normals_buffer,
                         use_corner_normals ? UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX :
                                              UFBXW_ATTRIBUTE_MAPPING_VERTEX);
  //@TODO: Deduplicate corner normals using NormalsIndex.

  ufbxw_int_buffer indices_buf = ufbxw_view_int_array(fscene, corners.data(), corners.size());
  ufbxw_int_buffer offsets_buf = ufbxw_view_int_array(
      fscene, face_offsets.data(), face_offsets.size());
  ufbxw_mesh_set_polygons(fscene, fmesh, indices_buf, offsets_buf);

  //@TODO: Edges
  //@TODO: LayerElementSmoothing non-normals (face / smooth group) options
  //@TODO: LayerElementEdgeCrease for subdivision
  //@TODO: LayerElementTangent / LayerElementBinormal when use_tspace

  /* Attributes */
  Vector<ufbxw_vec4_buffer> color_buffers;
  Vector<StringRefNull> color_names;
  Vector<UVIndexedBuffer> uv_buffers;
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
      const VArraySpan attr_data = *iter.get<float2>(bke::AttrDomain::Corner);
      if (attr_data.is_empty()) {
        return;
      }
      UVIndexedBuffer uv_buf = uv_span_to_buffer(fscene, attr_data, corners);
      uv_buffers.append(uv_buf);
    }
    else if (ELEM(iter.data_type, bke::AttrType::ColorFloat, bke::AttrType::ColorByte) &&
             params.vertex_colors != eFBXVertexColorMode::None)
    {
      /* Vertex color: always emit them at face corners, since ByVertex is not
       * properly understood by some software. */
      const VArraySpan attr_data = *iter.get<ColorGeometry4f>(bke::AttrDomain::Corner);
      if (attr_data.is_empty()) {
        return;
      }
      ufbxw_vec4_buffer color_buf = color_span_to_vec4_buffer(
          fscene, attr_data, params.vertex_colors == eFBXVertexColorMode::sRGB);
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
  }

  /* Face material indices. */
  const VArray<int> material_indices = *attributes.lookup_or_default<int>(
      "material_index", bke::AttrDomain::Face, 0);
  if (!material_indices.is_single() && mesh->totcol > 1) {
    ufbxw_int_buffer buffer = ufbxw_create_int_buffer(fscene, material_indices.size());
    ufbxw_int_list dst = ufbxw_edit_int_buffer(fscene, buffer);
    for (int64_t i : material_indices.index_range()) {
      dst.data[i] = material_indices[i];
    }
    ufbxw_mesh_set_face_material(fscene, fmesh, buffer);
  }

  //@TODO: shape keys

  return fmesh;
}

}  // namespace blender::io::fbx
