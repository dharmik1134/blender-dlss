/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_math_vector_types.hh"
#include "BLI_span.hh"
#include "BLI_vector.hh"

#include "draw_meshlet.hh"

namespace blender::gpu {
class Batch;
class VertBuf;
class IndexBuf;
}  // namespace blender::gpu

namespace blender::draw::usd_direct {

enum class GeometryAttributeDomain {
  Auto,
  Point,
  Corner,
};

enum class GeometryMotionSource {
  None,
  AuthoredVelocity,
  DerivedVelocity,
};

enum class GeometryMotionDiagnostic {
  None,
  AuthoredVelocityMissing,
  AuthoredVelocitySizeMismatch,
  AuthoredAccelerationSizeMismatch,
  SparsePositionSamples,
  TopologyMismatch,
};

struct GeometryData {
  draw::Batch *batch = nullptr;
  gpu::VertBuf *vbo = nullptr;
  gpu::IndexBuf *ibo = nullptr;
  uint pos_id = 0;
  uint nor_id = 0;
  uint uv_id = 0;
  int vertex_capacity = 0;
  int index_capacity = 0;
  int vertex_count = 0;
  int index_count = 0;
  bool has_uv = false;
  bool bounds_valid = false;
  bool missing_bounds_warning_logged = false;
  float3 bounds_center = float3(0.0f);
  float3 bounds_half_extent = float3(1.0f);
  Vector<float3> velocities;
  Vector<float3> accelerations;
  Vector<float3> previous_positions;
  Vector<float3> next_positions;
  Vector<float3> mesh_positions;
  Vector<float3> mesh_normals;
  Vector<float2> mesh_uvs;
  Vector<int> mesh_indices;
  Vector<int> mesh_face_counts;
  Vector<int> mesh_face_indices;
  int mesh_source_vertex_count = 0;
  /* Cached corner-expansion layout. Populated the first time a face-varying corner
   * attribute forces #expand_corner_attributes. On a constant-topology deform frame the layout is
   * invariant, so #update_mesh gathers the new per-frame values through these maps instead of
   * re-running the split. The maps index into the *un-expanded* incoming arrays and have one entry
   * per expanded corner. `corner_position_map` also serves velocities/accelerations
   * (point-domain). The `*_expanded` flags record which attributes the cold expansion actually
   * emitted, so the gather reproduces it bit-for-bit. */
  bool corner_expanded = false;
  bool corner_normals_expanded = false;
  bool corner_uvs_expanded = false;
  bool corner_velocities_expanded = false;
  bool corner_accelerations_expanded = false;
  Vector<int> corner_position_map;
  Vector<int> corner_normal_map;
  Vector<int> corner_uv_map;
  /* Persistent capacity-sized scratch buffers for the under-capacity padding upload.
   * When a constant-topology deform mesh's live `vertex_count` is below its GPU `vertex_capacity`,
   * #update_mesh must still upload a full-capacity buffer (#GPU_vertbuf_attr_fill copies
   * `vertex_len`). Rather than allocate and zero-fill a fresh padded buffer every frame, these
   * buffers are sized to capacity and have their constant padding tail (zero position, `(0,0,1)`
   * normal, zero UV) filled once (or whenever capacity grows); each frame only the live
   * `[0, vertex_count)` slice is overwritten before the fill. */
  Vector<float3> padded_positions_scratch;
  Vector<short4> padded_normals_scratch;
  Vector<float2> padded_uvs_scratch;
  GeometryMotionSource motion_source = GeometryMotionSource::None;
  GeometryMotionDiagnostic motion_diagnostic = GeometryMotionDiagnostic::None;
  bool motion_diagnostic_logged = false;

  ~GeometryData();
};

/* Defined in usd_stage_reader.hh; only a reference is needed in the declaration below. */
struct MeshData;

class USDGeometryProcessor {
 public:
  USDGeometryProcessor() = default;
  ~USDGeometryProcessor() = default;

  /* Builds a triangle batch (position + packed normal + optional UV) and its bounds. */
  GeometryData *process_mesh(
      Span<float3> positions,
      Span<float3> normals,
      Span<float2> uvs,
      Span<int> indices,
      GeometryAttributeDomain normal_domain = GeometryAttributeDomain::Auto,
      GeometryAttributeDomain uv_domain = GeometryAttributeDomain::Auto,
      Span<float3> velocities = {},
      Span<float3> accelerations = {},
      GeometryMotionSource motion_source = GeometryMotionSource::None,
      GeometryMotionDiagnostic motion_diagnostic = GeometryMotionDiagnostic::None,
      Span<int> face_counts = {},
      Span<int> face_indices = {});
  /* Convenience overload that unpacks a #MeshData; the single place the field-to-argument mapping
   * lives, so the synchronous (reload_stage_data) and async (chunk adoption) paths can't drift. */
  GeometryData *process_mesh(const MeshData &mesh);
  GeometryData *copy_mesh(const GeometryData &geometry);

  /* Move owned source arrays into `geometry.mesh_*` instead of copying. Used by the cache-miss
   * publish/adoption path where the produced arrays are no longer needed elsewhere:
   * `Vector` move-assignment is O(1) (it steals the buffer), eliminating the per-frame linear copy
   * that the span-based #store_mesh_data performs. Must be called only after the GPU
   * `attr_fill`/`indexbuf` upload, so the spans the GPU reads stay valid. Pass arrays that are
   * still needed (non-owning views) through the span-based #store_mesh_data instead. */
  void store_mesh_data(GeometryData &geometry,
                       Vector<float3> &&positions,
                       Vector<float3> &&normals,
                       Vector<float2> &&uvs,
                       Vector<int> &&indices,
                       int source_vertex_count,
                       Vector<int> &&face_counts,
                       Vector<int> &&face_indices);
  bool topology_matches(const GeometryData &geometry,
                        Span<float3> positions,
                        Span<int> indices,
                        Span<int> face_counts = {},
                        Span<int> face_indices = {}) const;
  bool update_mesh(GeometryData &geometry,
                   Span<float3> positions,
                   Span<float3> normals,
                   Span<float2> uvs,
                   Span<int> indices,
                   GeometryAttributeDomain normal_domain = GeometryAttributeDomain::Auto,
                   GeometryAttributeDomain uv_domain = GeometryAttributeDomain::Auto,
                   Span<float3> velocities = {},
                   Span<float3> accelerations = {},
                   GeometryMotionSource motion_source = GeometryMotionSource::None,
                   GeometryMotionDiagnostic motion_diagnostic = GeometryMotionDiagnostic::None,
                   Span<int> face_counts = {},
                   Span<int> face_indices = {});

 private:
  bool compute_bounds(Span<float3> positions, float3 &center, float3 &half_extent);
  void compute_flat_normals(Span<float3> positions, Span<int> indices, Vector<float3> &normals);
  bool expand_corner_attributes(Span<float3> positions,
                                Span<float3> normals,
                                Span<float2> uvs,
                                Span<int> indices,
                                GeometryAttributeDomain normal_domain,
                                GeometryAttributeDomain uv_domain,
                                Vector<float3> &r_positions,
                                Vector<float3> &r_normals,
                                Vector<float2> &r_uvs,
                                Vector<int> &r_indices,
                                Span<float3> velocities,
                                Span<float3> accelerations,
                                Vector<float3> &r_velocities,
                                Vector<float3> &r_accelerations,
                                GeometryData *r_layout_cache = nullptr);
  /* Re-run the cached corner expansion by gathering this frame's un-expanded inputs
   * through `geometry`'s cached source maps into reused expanded buffers, instead of re-deriving
   * the layout. Reproduces #expand_corner_attributes output bit-for-bit when topology is
   * unchanged. Returns false (touching no buffers) when this frame's attribute domains no longer
   * match the cached layout (so the caller must fall back to a full #expand_corner_attributes). */
  bool gather_expanded_attributes(const GeometryData &geometry,
                                  Span<float3> positions,
                                  Span<float3> normals,
                                  Span<float2> uvs,
                                  Span<float3> velocities,
                                  Span<float3> accelerations,
                                  Vector<float3> &r_positions,
                                  Vector<float3> &r_normals,
                                  Vector<float2> &r_uvs,
                                  Vector<float3> &r_velocities,
                                  Vector<float3> &r_accelerations);
  bool prepare_mesh_data(Span<float3> positions,
                         Span<float3> normals,
                         Span<float2> uvs,
                         Span<int> indices,
                         Vector<short4> &r_normals_packed,
                         Vector<float2> &r_uvs,
                         Vector<uint32_t> &r_indices);
  /* Pack and validate per-vertex normals/uvs only (no index work). Split out of
   * #prepare_mesh_data so #update_mesh can refill vertex attributes while skipping the
   * redundant index validate/pack when topology is unchanged. */
  void prepare_vertex_data(Span<float3> positions,
                           Span<float3> normals,
                           Span<float2> uvs,
                           Span<int> indices,
                           Vector<short4> &r_normals_packed,
                           Vector<float2> &r_uvs);
  /* Validate triangle indices against `vert_count` and pack them to uint32. Returns false when
   * no valid triangle survives. Shared by #prepare_mesh_data and the #update_mesh rebuild path. */
  bool pack_triangle_indices(int vert_count, Span<int> indices, Vector<uint32_t> &r_indices);
  void prepare_motion_data(GeometryData &geometry,
                           Span<float3> positions,
                           Span<float3> velocities,
                           Span<float3> accelerations,
                           GeometryMotionSource motion_source,
                           GeometryMotionDiagnostic motion_diagnostic);
  void store_mesh_data(GeometryData &geometry,
                       Span<float3> positions,
                       Span<float3> normals,
                       Span<float2> uvs,
                       Span<int> indices,
                       int source_vertex_count,
                       Span<int> face_counts,
                       Span<int> face_indices);
};
}  // namespace blender::draw::usd_direct
