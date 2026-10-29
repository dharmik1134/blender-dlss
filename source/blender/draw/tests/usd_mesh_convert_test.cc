/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#if defined(WITH_USD_DIRECT_VIEWPORT)

#  include "testing/testing.h"

#  include <string>

#  include "BKE_attribute.hh"
#  include "BKE_attribute_math.hh"
#  include "BKE_lib_id.hh"
#  include "BKE_mesh.h"
#  include "BKE_mesh.hh"

#  include "BLI_math_vector.hh"
#  include "BLI_span.hh"
#  include "BLI_vector.hh"

#  include "DNA_mesh_types.h"

#  include "draw_testing.hh"

#  include "engines/usd_direct/usd_geometry_processor.hh"
#  include "engines/usd_direct/usd_mesh_convert.hh"

namespace blender::draw::usd_direct {

/** Build a mesh from \a positions and faces given as vertex index lists. */
static Mesh *make_mesh(Span<float3> positions, Span<Vector<int>> faces)
{
  int corners_num = 0;
  for (const Vector<int> &face : faces) {
    corners_num += int(face.size());
  }
  Mesh *mesh = BKE_mesh_new_nomain(int(positions.size()), 0, int(faces.size()), corners_num);
  mesh->vert_positions_for_write().copy_from(positions);
  MutableSpan<int> offsets = mesh->face_offsets_for_write();
  MutableSpan<int> corner_verts = mesh->corner_verts_for_write();
  int corner = 0;
  for (const int face_i : faces.index_range()) {
    offsets[face_i] = corner;
    for (const int vert : faces[face_i]) {
      corner_verts[corner++] = vert;
    }
  }
  offsets[faces.size()] = corner;
  bke::mesh_calc_edges(*mesh, false, false);
  return mesh;
}

/** Two quads sharing an edge, in the XY plane. */
static Mesh *make_two_quads()
{
  const Vector<float3> positions = {
      {0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {0, 1, 0}, {1, 1, 0}, {2, 1, 0}};
  const Vector<Vector<int>> faces = {{0, 1, 4, 3}, {1, 2, 5, 4}};
  return make_mesh(positions, faces);
}

static void set_sharp_faces(Mesh &mesh, const bool sharp)
{
  bke::MutableAttributeAccessor attributes = mesh.attributes_for_write();
  bke::SpanAttributeWriter<bool> sharp_face = attributes.lookup_or_add_for_write_span<bool>(
      "sharp_face", bke::AttrDomain::Face);
  sharp_face.span.fill(sharp);
  sharp_face.finish();
}

static void add_xy_uvs(Mesh &mesh, const char *name)
{
  bke::MutableAttributeAccessor attributes = mesh.attributes_for_write();
  bke::SpanAttributeWriter<float2> uvs = attributes.lookup_or_add_for_write_only_span<float2>(
      name, bke::AttrDomain::Corner);
  const Span<float3> positions = mesh.vert_positions();
  const Span<int> corner_verts = mesh.corner_verts();
  for (const int corner : corner_verts.index_range()) {
    uvs.span[corner] = positions[corner_verts[corner]].xy();
  }
  uvs.finish();
}

TEST(usd_mesh_convert, triangulates_ngons_with_matching_corner_uvs)
{
  const Vector<float3> positions = {{0, 0, 0}, {2, 0, 0}, {3, 1, 0}, {1, 2, 0}, {-1, 1, 0}};
  const Vector<Vector<int>> faces = {{0, 1, 2, 3, 4}};
  Mesh *mesh = make_mesh(positions, faces);
  add_xy_uvs(*mesh, "UVMap");
  mesh->uv_maps_active_set("UVMap");

  const Vector<MeshData> chunks = convert_mesh_to_mesh_data(*mesh, {}, {}, "/Pentagon");

  ASSERT_EQ(chunks.size(), 1);
  const MeshData &chunk = chunks[0];
  EXPECT_EQ(chunk.indices.size(), 9);
  EXPECT_EQ(chunk.uv_domain, GeometryAttributeDomain::Corner);
  ASSERT_EQ(chunk.uvs.size(), chunk.indices.size());
  for (const int i : chunk.indices.index_range()) {
    const float3 &pos = chunk.positions[chunk.indices[i]];
    EXPECT_EQ(chunk.uvs[i], pos.xy());
  }
  EXPECT_EQ(chunk.face_counts.as_span(), Span<int>({5}));
  EXPECT_EQ(chunk.face_indices.size(), 5);
  EXPECT_EQ(chunk.prim_path, "/Pentagon");

  BKE_id_free(nullptr, mesh);
}

TEST(usd_mesh_convert, splits_chunks_by_material_and_keeps_triangle_membership)
{
  Mesh *mesh = make_two_quads();
  const Vector<int> face_materials = {1, 0};
  const Vector<std::string> paths = {"/Mat/A", "/Mat/B"};

  const Vector<MeshData> chunks = convert_mesh_to_mesh_data(
      *mesh, face_materials, paths, "/Quads");

  ASSERT_EQ(chunks.size(), 2);
  Vector<float> max_x_by_path;
  for (const MeshData &chunk : chunks) {
    EXPECT_EQ(chunk.indices.size(), 6);
    EXPECT_EQ(chunk.face_counts.as_span(), Span<int>({4}));
    EXPECT_EQ(chunk.positions.size(), 4);
    float min_x = 1e9f;
    for (const float3 &pos : chunk.positions) {
      min_x = math::min(min_x, pos.x);
    }
    /* Material A is on the second quad (x in [1, 2]), B on the first (x in [0, 1]). */
    if (chunk.material_path == "/Mat/A") {
      EXPECT_EQ(min_x, 1.0f);
    }
    else {
      EXPECT_EQ(chunk.material_path, "/Mat/B");
      EXPECT_EQ(min_x, 0.0f);
    }
    for (const int index : chunk.indices) {
      EXPECT_LT(index, chunk.positions.size());
    }
  }
  BKE_id_free(nullptr, mesh);
}

TEST(usd_mesh_convert, smooth_mesh_uses_point_normals_and_sharp_mesh_corner_normals)
{
  Mesh *smooth = make_two_quads();
  set_sharp_faces(*smooth, false);
  const Vector<MeshData> smooth_chunks = convert_mesh_to_mesh_data(*smooth, {}, {}, "/Smooth");
  ASSERT_EQ(smooth_chunks.size(), 1);
  EXPECT_EQ(smooth_chunks[0].normal_domain, GeometryAttributeDomain::Point);
  EXPECT_EQ(smooth_chunks[0].normals.size(), smooth_chunks[0].positions.size());
  BKE_id_free(nullptr, smooth);

  Mesh *sharp = make_two_quads();
  set_sharp_faces(*sharp, true);
  const Vector<MeshData> sharp_chunks = convert_mesh_to_mesh_data(*sharp, {}, {}, "/Sharp");
  ASSERT_EQ(sharp_chunks.size(), 1);
  EXPECT_EQ(sharp_chunks[0].normal_domain, GeometryAttributeDomain::Corner);
  EXPECT_EQ(sharp_chunks[0].normals.size(), sharp_chunks[0].indices.size());
  for (const float3 &normal : sharp_chunks[0].normals) {
    EXPECT_NEAR(math::abs(normal.z), 1.0f, 1e-4f);
  }
  BKE_id_free(nullptr, sharp);
}

TEST(usd_mesh_convert, mesh_without_uvs_or_bindings_yields_single_chunk_without_uvs)
{
  Mesh *mesh = make_two_quads();

  const Vector<MeshData> chunks = convert_mesh_to_mesh_data(*mesh, {}, {}, "/Plain");

  ASSERT_EQ(chunks.size(), 1);
  EXPECT_TRUE(chunks[0].uvs.is_empty());
  EXPECT_TRUE(chunks[0].material_path.empty());
  EXPECT_EQ(chunks[0].indices.size(), 12);
  EXPECT_EQ(chunks[0].base_color, float3(0.8f));
  BKE_id_free(nullptr, mesh);
}

static void test_usd_mesh_convert_output_is_accepted_by_geometry_processor()
{
  Mesh *mesh = make_two_quads();
  add_xy_uvs(*mesh, "UVMap");
  mesh->uv_maps_active_set("UVMap");
  const Vector<MeshData> chunks = convert_mesh_to_mesh_data(*mesh, {}, {}, "/Quads");
  ASSERT_EQ(chunks.size(), 1);

  USDGeometryProcessor processor;
  GeometryData *geom = processor.process_mesh(chunks[0]);

  ASSERT_NE(geom, nullptr);
  EXPECT_TRUE(geom->bounds_valid);
  EXPECT_NEAR(geom->bounds_center.x, 1.0f, 1e-4f);
  EXPECT_NEAR(geom->bounds_center.y, 0.5f, 1e-4f);
  EXPECT_NEAR(geom->bounds_half_extent.x, 1.0f, 1e-4f);
  EXPECT_NEAR(geom->bounds_half_extent.y, 0.5f, 1e-4f);
  EXPECT_TRUE(geom->has_uv);

  delete geom;
  BKE_id_free(nullptr, mesh);
}
DRAW_TEST(usd_mesh_convert_output_is_accepted_by_geometry_processor)

}  // namespace blender::draw::usd_direct

#endif
