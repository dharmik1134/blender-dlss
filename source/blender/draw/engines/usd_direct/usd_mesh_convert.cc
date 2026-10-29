/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_mesh_convert.hh"

#include "BKE_attribute.hh"
#include "BKE_mesh.hh"

#include "BLI_array.hh"
#include "BLI_color.hh"
#include "BLI_offset_indices.hh"

#include "DNA_mesh_types.h"

namespace blender::draw::usd_direct {

Vector<MeshData> convert_mesh_to_mesh_data(const Mesh &mesh,
                                           Span<int> face_material_indices,
                                           Span<std::string> material_paths,
                                           StringRef prim_path,
                                           const bool keep_all_vertices)
{
  const Span<float3> positions = mesh.vert_positions();
  const OffsetIndices<int> faces = mesh.faces();
  const Span<int> corner_verts = mesh.corner_verts();
  const Span<int3> corner_tris = mesh.corner_tris();
  const Span<int> corner_tri_faces = mesh.corner_tri_faces();
  const bke::AttributeAccessor attributes = mesh.attributes();

  const bool point_normals = mesh.normals_domain() == bke::MeshNormalDomain::Point;
  const Span<float3> normals = point_normals ? mesh.vert_normals() : mesh.corner_normals();

  const StringRefNull uv_name = mesh.active_uv_map_name();
  const VArraySpan<float2> uvs = uv_name.is_empty() ?
                                     VArraySpan<float2>() :
                                     *attributes.lookup<float2>(uv_name, bke::AttrDomain::Corner);
  const VArraySpan<float3> velocities = *attributes.lookup<float3>("velocity",
                                                                   bke::AttrDomain::Point);

  float3 base_color = float3(0.8f);
  const bke::AttributeReader<ColorGeometry4f> display_color = attributes.lookup<ColorGeometry4f>(
      "displayColor");
  if (display_color && !display_color.varray.is_empty()) {
    const ColorGeometry4f color = display_color.varray[0];
    base_color = float3(color.r, color.g, color.b);
  }

  /* Chunk slot by material index + 1; slot 0 is for faces without a material. */
  Array<int> chunk_of_slot(material_paths.size() + 1, -1);
  Array<int> chunk_of_face(faces.size());
  Vector<MeshData> chunks;
  Vector<Array<int>> chunk_vert_maps;
  for (const int face_i : faces.index_range()) {
    int material = face_material_indices.is_empty() ? -1 : face_material_indices[face_i];
    if (material < 0 || material >= material_paths.size()) {
      material = -1;
    }
    int &chunk_i = chunk_of_slot[material + 1];
    if (chunk_i == -1) {
      chunk_i = int(chunks.size());
      chunks.append_as();
      MeshData &chunk = chunks.last();
      chunk.prim_path = prim_path;
      chunk.base_color = base_color;
      if (material >= 0) {
        chunk.material_path = material_paths[material];
      }
      chunk.normal_domain = point_normals ? GeometryAttributeDomain::Point :
                                            GeometryAttributeDomain::Corner;
      chunk.uv_domain = GeometryAttributeDomain::Corner;
      if (keep_all_vertices) {
        chunk.positions = Vector<float3>(positions);
        if (point_normals) {
          chunk.normals = Vector<float3>(normals);
        }
        if (!velocities.is_empty()) {
          chunk.velocities = Vector<float3>(Span<float3>(velocities));
        }
      }
      chunk_vert_maps.append(keep_all_vertices ? Array<int>() : Array<int>(positions.size(), -1));
    }
    chunk_of_face[face_i] = chunk_i;
  }

  /* Index of \a vert in the chunk's own vertex arrays, adding it on first use. */
  auto chunk_vertex = [&](const int chunk_i, const int vert) -> int {
    if (keep_all_vertices) {
      return vert;
    }
    int &index = chunk_vert_maps[chunk_i][vert];
    if (index == -1) {
      MeshData &chunk = chunks[chunk_i];
      index = int(chunk.positions.size());
      chunk.positions.append(positions[vert]);
      if (point_normals) {
        chunk.normals.append(normals[vert]);
      }
      if (!velocities.is_empty()) {
        chunk.velocities.append(velocities[vert]);
      }
    }
    return index;
  };

  for (const int face_i : faces.index_range()) {
    MeshData &chunk = chunks[chunk_of_face[face_i]];
    const IndexRange face = faces[face_i];
    chunk.face_counts.append(int(face.size()));
    for (const int corner : face) {
      chunk.face_indices.append(chunk_vertex(chunk_of_face[face_i], corner_verts[corner]));
    }
  }

  for (const int tri_i : corner_tris.index_range()) {
    const int chunk_i = chunk_of_face[corner_tri_faces[tri_i]];
    MeshData &chunk = chunks[chunk_i];
    for (const int tri_corner : IndexRange(3)) {
      const int corner = corner_tris[tri_i][tri_corner];
      chunk.indices.append(chunk_vertex(chunk_i, corner_verts[corner]));
      if (!point_normals) {
        chunk.normals.append(normals[corner]);
      }
      if (!uvs.is_empty()) {
        chunk.uvs.append(uvs[corner]);
      }
    }
  }

  return chunks;
}

}  // namespace blender::draw::usd_direct
