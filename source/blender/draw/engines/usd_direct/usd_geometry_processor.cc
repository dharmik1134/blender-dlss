/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_geometry_processor.hh"
#include "usd_stage_reader.hh"

#include "CLG_log.h"

#include "BLI_math_vector_c.hh"
#include "BLI_span.hh"

#include "GPU_attribute_convert.hh"
#include "GPU_batch.hh"
#include "GPU_index_buffer.hh"
#include "GPU_vertex_buffer.hh"
#include "GPU_vertex_format.hh"

#include <algorithm>
#include <limits>
#include <utility>

static CLG_LogRef LOG = {"draw.usd_direct"};

namespace blender::draw::usd_direct {

static bool attribute_domain_is_corner(const int value_count,
                                       const int position_count,
                                       const int index_count,
                                       const GeometryAttributeDomain domain)
{
  if (value_count == 0) {
    return false;
  }
  if (domain == GeometryAttributeDomain::Corner) {
    return value_count == index_count;
  }
  if (domain == GeometryAttributeDomain::Auto) {
    return value_count == index_count && value_count != position_count;
  }
  return false;
}

static bool attribute_domain_is_point(const int value_count,
                                      const int position_count,
                                      const GeometryAttributeDomain domain)
{
  if (value_count == 0) {
    return false;
  }
  if (domain == GeometryAttributeDomain::Corner) {
    return false;
  }
  return value_count == position_count;
}

static bool int_spans_equal(const Span<int> a, const Span<int> b)
{
  if (a.size() != b.size()) {
    return false;
  }
  for (const int i : a.index_range()) {
    if (a[i] != b[i]) {
      return false;
    }
  }
  return true;
}

GeometryData::~GeometryData()
{
  if (batch) {
    MEM_delete(batch);
    batch = nullptr;
  }
}

bool USDGeometryProcessor::compute_bounds(Span<float3> positions,
                                          float3 &center,
                                          float3 &half_extent)
{
  if (positions.is_empty()) {
    center = float3(0.0f);
    half_extent = float3(1.0f);
    return false;
  }

  float3 min = float3(std::numeric_limits<float>::max());
  float3 max = float3(std::numeric_limits<float>::lowest());

  for (const float3 &pos : positions) {
    if (!is_finite_v3(pos)) {
      center = float3(0.0f);
      half_extent = float3(1.0f);
      return false;
    }
    min = math::min(min, pos);
    max = math::max(max, pos);
  }

  center = (min + max) * 0.5f;
  half_extent = (max - min) * 0.5f;

  half_extent = math::max(half_extent, float3(0.0001f));
  return is_finite_v3(center) && is_finite_v3(half_extent);
}

void USDGeometryProcessor::compute_flat_normals(Span<float3> positions,
                                                Span<int> indices,
                                                Vector<float3> &normals)
{
  normals.reinitialize(positions.size());
  normals.fill(float3(0.0f));

  for (int i = 0; i < indices.size(); i += 3) {
    if (i + 2 >= indices.size()) {
      break;
    }

    const int i0 = indices[i];
    const int i1 = indices[i + 1];
    const int i2 = indices[i + 2];

    if (i0 < 0 || i0 >= positions.size() || i1 < 0 || i1 >= positions.size() || i2 < 0 ||
        i2 >= positions.size())
    {
      continue;
    }

    const float3 &v0 = positions[i0];
    const float3 &v1 = positions[i1];
    const float3 &v2 = positions[i2];

    const float3 normal = math::normalize(math::cross(v1 - v0, v2 - v0));

    normals[i0] += normal;
    normals[i1] += normal;
    normals[i2] += normal;
  }

  for (float3 &normal : normals) {
    normal = math::normalize(normal);
  }
}

bool USDGeometryProcessor::expand_corner_attributes(Span<float3> positions,
                                                    Span<float3> normals,
                                                    Span<float2> uvs,
                                                    Span<int> indices,
                                                    const GeometryAttributeDomain normal_domain,
                                                    const GeometryAttributeDomain uv_domain,
                                                    Vector<float3> &r_positions,
                                                    Vector<float3> &r_normals,
                                                    Vector<float2> &r_uvs,
                                                    Vector<int> &r_indices,
                                                    Span<float3> velocities,
                                                    Span<float3> accelerations,
                                                    Vector<float3> &r_velocities,
                                                    Vector<float3> &r_accelerations,
                                                    GeometryData *r_layout_cache)
{
  const bool normals_are_corners = attribute_domain_is_corner(
      normals.size(), positions.size(), indices.size(), normal_domain);
  const bool uvs_are_corners = attribute_domain_is_corner(
      uvs.size(), positions.size(), indices.size(), uv_domain);
  if (!normals_are_corners && !uvs_are_corners) {
    return false;
  }

  const bool normals_are_points = attribute_domain_is_point(
      normals.size(), positions.size(), normal_domain);
  const bool uvs_are_points = attribute_domain_is_point(uvs.size(), positions.size(), uv_domain);

  r_positions.clear();
  r_normals.clear();
  r_uvs.clear();
  r_indices.clear();
  r_velocities.clear();
  r_accelerations.clear();
  r_positions.reserve(indices.size());
  if (normals_are_corners || normals_are_points) {
    r_normals.reserve(indices.size());
  }
  if (uvs_are_corners || uvs_are_points) {
    r_uvs.reserve(indices.size());
  }
  const bool velocities_are_points = velocities.size() == positions.size();
  const bool accelerations_are_points = accelerations.size() == positions.size();
  if (velocities_are_points) {
    r_velocities.reserve(indices.size());
  }
  if (accelerations_are_points) {
    r_accelerations.reserve(indices.size());
  }
  r_indices.reserve(indices.size());

  /* Capture the topology/domain-derived corner-expansion layout once so a later
   * constant-topology deform frame can gather new values through these maps instead of re-running
   * the split below. The maps index into the *un-expanded* inputs and have one entry per emitted
   * expanded corner. `corner_position_map` covers positions plus point-domain velocities and
   * accelerations; the normal/uv maps differ only when their domains differ (corner uses
   * `index_offset`, point uses `src_index`). */
  if (r_layout_cache != nullptr) {
    r_layout_cache->corner_position_map.clear();
    r_layout_cache->corner_normal_map.clear();
    r_layout_cache->corner_uv_map.clear();
    r_layout_cache->corner_position_map.reserve(indices.size());
    if (normals_are_corners || normals_are_points) {
      r_layout_cache->corner_normal_map.reserve(indices.size());
    }
    if (uvs_are_corners || uvs_are_points) {
      r_layout_cache->corner_uv_map.reserve(indices.size());
    }
    r_layout_cache->corner_normals_expanded = normals_are_corners || normals_are_points;
    r_layout_cache->corner_uvs_expanded = uvs_are_corners || uvs_are_points;
    r_layout_cache->corner_velocities_expanded = velocities_are_points;
    r_layout_cache->corner_accelerations_expanded = accelerations_are_points;
  }

  int skipped_tris = 0;
  for (int i = 0; i + 2 < indices.size(); i += 3) {
    const int src_indices[3] = {indices[i], indices[i + 1], indices[i + 2]};
    bool valid_tri = true;
    for (const int src_index : src_indices) {
      if (src_index < 0 || src_index >= positions.size()) {
        valid_tri = false;
        break;
      }
    }
    if (!valid_tri) {
      skipped_tris++;
      continue;
    }

    for (int corner = 0; corner < 3; corner++) {
      const int index_offset = i + corner;
      const int src_index = src_indices[corner];
      r_positions.append(positions[src_index]);
      if (normals_are_corners) {
        r_normals.append(normals[index_offset]);
      }
      else if (normals_are_points) {
        r_normals.append(normals[src_index]);
      }
      if (uvs_are_corners) {
        r_uvs.append(uvs[index_offset]);
      }
      else if (uvs_are_points) {
        r_uvs.append(uvs[src_index]);
      }
      if (velocities_are_points) {
        r_velocities.append(velocities[src_index]);
      }
      if (accelerations_are_points) {
        r_accelerations.append(accelerations[src_index]);
      }
      if (r_layout_cache != nullptr) {
        r_layout_cache->corner_position_map.append(src_index);
        if (normals_are_corners) {
          r_layout_cache->corner_normal_map.append(index_offset);
        }
        else if (normals_are_points) {
          r_layout_cache->corner_normal_map.append(src_index);
        }
        if (uvs_are_corners) {
          r_layout_cache->corner_uv_map.append(index_offset);
        }
        else if (uvs_are_points) {
          r_layout_cache->corner_uv_map.append(src_index);
        }
      }
      r_indices.append(r_positions.size() - 1);
    }
  }

  if (skipped_tris > 0) {
    CLOG_WARN(&LOG, "Skipped %d triangle(s) while expanding corner attributes", skipped_tris);
  }

  const bool produced = !r_indices.is_empty();
  if (r_layout_cache != nullptr) {
    /* Only mark the layout cached when the split actually produced an expansion; a no-output run
     * (all triangles skipped) leaves the gather path disabled so the cold path keeps running. */
    r_layout_cache->corner_expanded = produced;
  }
  return produced;
}

bool USDGeometryProcessor::gather_expanded_attributes(const GeometryData &geometry,
                                                      Span<float3> positions,
                                                      Span<float3> normals,
                                                      Span<float2> uvs,
                                                      Span<float3> velocities,
                                                      Span<float3> accelerations,
                                                      Vector<float3> &r_positions,
                                                      Vector<float3> &r_normals,
                                                      Vector<float2> &r_uvs,
                                                      Vector<float3> &r_velocities,
                                                      Vector<float3> &r_accelerations)
{
  const Span<int> position_map = geometry.corner_position_map.as_span();
  const int expanded_count = position_map.size();

  /* Bail to the full-expansion fallback if this frame's normal/uv inputs are smaller than the
   * cached layout indexes. The maps were captured for a specific attribute domain
   * (corner -> `index_offset` up to corner count, point -> `src_index` up to vertex count); a
   * frame that flips a domain on otherwise-unchanged topology (e.g. drops authored corner normals
   * so they are recomputed point-domain) would otherwise read out of range. Positions always index
   * the un-expanded vertex range, which a topology match guarantees is present, so they need no
   * check. The maps are non-decreasing in source index only per triangle, so check the precise
   * extent. */
  auto map_fits = [](const Span<int> map, const int source_size) {
    for (const int src : map) {
      if (src >= source_size) {
        return false;
      }
    }
    return true;
  };
  if (geometry.corner_normals_expanded &&
      !map_fits(geometry.corner_normal_map.as_span(), int(normals.size())))
  {
    return false;
  }
  if (geometry.corner_uvs_expanded && !map_fits(geometry.corner_uv_map.as_span(), int(uvs.size())))
  {
    return false;
  }

  /* Positions (and point-domain velocities/accelerations) gather through `corner_position_map`. */
  r_positions.reinitialize(expanded_count);
  for (const int i : position_map.index_range()) {
    r_positions[i] = positions[position_map[i]];
  }

  r_normals.clear();
  if (geometry.corner_normals_expanded) {
    const Span<int> normal_map = geometry.corner_normal_map.as_span();
    r_normals.reinitialize(normal_map.size());
    for (const int i : normal_map.index_range()) {
      r_normals[i] = normals[normal_map[i]];
    }
  }

  r_uvs.clear();
  if (geometry.corner_uvs_expanded) {
    const Span<int> uv_map = geometry.corner_uv_map.as_span();
    r_uvs.reinitialize(uv_map.size());
    for (const int i : uv_map.index_range()) {
      r_uvs[i] = uvs[uv_map[i]];
    }
  }

  /* Gather velocities/accelerations only when this frame's input still matches the point domain
   * the layout was captured for (size == source vertex count). The position map indexes the
   * un-expanded source range, so a size mismatch would both diverge from the cold predicate and
   * risk out-of-range reads; fall back to leaving them empty (the cold path emits nothing then).
   */
  const int source_vertex_count = positions.size();
  r_velocities.clear();
  if (geometry.corner_velocities_expanded && velocities.size() == source_vertex_count) {
    r_velocities.reinitialize(expanded_count);
    for (const int i : position_map.index_range()) {
      r_velocities[i] = velocities[position_map[i]];
    }
  }

  r_accelerations.clear();
  if (geometry.corner_accelerations_expanded && accelerations.size() == source_vertex_count) {
    r_accelerations.reinitialize(expanded_count);
    for (const int i : position_map.index_range()) {
      r_accelerations[i] = accelerations[position_map[i]];
    }
  }
  return true;
}

void USDGeometryProcessor::prepare_motion_data(GeometryData &geometry,
                                               Span<float3> positions,
                                               Span<float3> velocities,
                                               Span<float3> accelerations,
                                               const GeometryMotionSource motion_source,
                                               const GeometryMotionDiagnostic motion_diagnostic)
{
  geometry.velocities.clear();
  geometry.accelerations.clear();
  geometry.previous_positions.clear();
  geometry.next_positions.clear();
  geometry.motion_source = motion_source;
  geometry.motion_diagnostic = motion_diagnostic;
  geometry.motion_diagnostic_logged = false;

  if (motion_source == GeometryMotionSource::None || velocities.size() != positions.size()) {
    geometry.motion_source = GeometryMotionSource::None;
    if (!velocities.is_empty() && geometry.motion_diagnostic == GeometryMotionDiagnostic::None) {
      geometry.motion_diagnostic = GeometryMotionDiagnostic::AuthoredVelocitySizeMismatch;
    }
    return;
  }

  geometry.velocities.extend(velocities.data(), velocities.size());
  geometry.previous_positions.reserve(positions.size());
  geometry.next_positions.reserve(positions.size());
  const bool has_acceleration = accelerations.size() == positions.size();
  for (const int i : positions.index_range()) {
    const float3 acceleration_delta = has_acceleration ? 0.5f * accelerations[i] : float3(0.0f);
    geometry.previous_positions.append(positions[i] - velocities[i] + acceleration_delta);
    geometry.next_positions.append(positions[i] + velocities[i] + acceleration_delta);
  }
  if (!accelerations.is_empty()) {
    if (accelerations.size() == positions.size()) {
      geometry.accelerations.extend(accelerations.data(), accelerations.size());
    }
    else if (geometry.motion_diagnostic == GeometryMotionDiagnostic::None) {
      geometry.motion_diagnostic = GeometryMotionDiagnostic::AuthoredAccelerationSizeMismatch;
    }
  }
}

void USDGeometryProcessor::store_mesh_data(GeometryData &geometry,
                                           Span<float3> positions,
                                           Span<float3> normals,
                                           Span<float2> uvs,
                                           Span<int> indices,
                                           const int source_vertex_count,
                                           Span<int> face_counts,
                                           Span<int> face_indices)
{
  geometry.mesh_positions.clear();
  geometry.mesh_positions.extend(positions.data(), positions.size());
  geometry.mesh_normals.clear();
  geometry.mesh_normals.extend(normals.data(), normals.size());
  geometry.mesh_uvs.clear();
  geometry.mesh_uvs.extend(uvs.data(), uvs.size());
  geometry.mesh_indices.clear();
  geometry.mesh_indices.extend(indices.data(), indices.size());
  geometry.mesh_source_vertex_count = source_vertex_count;
  geometry.mesh_face_counts.clear();
  geometry.mesh_face_counts.extend(face_counts.data(), face_counts.size());
  geometry.mesh_face_indices.clear();
  geometry.mesh_face_indices.extend(face_indices.data(), face_indices.size());
}

void USDGeometryProcessor::store_mesh_data(GeometryData &geometry,
                                           Vector<float3> &&positions,
                                           Vector<float3> &&normals,
                                           Vector<float2> &&uvs,
                                           Vector<int> &&indices,
                                           const int source_vertex_count,
                                           Vector<int> &&face_counts,
                                           Vector<int> &&face_indices)
{
  geometry.mesh_positions = std::move(positions);
  geometry.mesh_normals = std::move(normals);
  geometry.mesh_uvs = std::move(uvs);
  geometry.mesh_indices = std::move(indices);
  geometry.mesh_source_vertex_count = source_vertex_count;
  geometry.mesh_face_counts = std::move(face_counts);
  geometry.mesh_face_indices = std::move(face_indices);
}

bool USDGeometryProcessor::prepare_mesh_data(Span<float3> positions,
                                             Span<float3> normals,
                                             Span<float2> uvs,
                                             Span<int> indices,
                                             Vector<short4> &r_normals_packed,
                                             Vector<float2> &r_uvs,
                                             Vector<uint32_t> &r_indices)
{
  if (positions.is_empty() || indices.is_empty()) {
    return false;
  }
  prepare_vertex_data(positions, normals, uvs, indices, r_normals_packed, r_uvs);
  return pack_triangle_indices(int(positions.size()), indices, r_indices);
}

void USDGeometryProcessor::prepare_vertex_data(Span<float3> positions,
                                               Span<float3> normals,
                                               Span<float2> uvs,
                                               Span<int> indices,
                                               Vector<short4> &r_normals_packed,
                                               Vector<float2> &r_uvs)
{
  Vector<float3> computed_normals;
  Span<float3> normals_to_use = normals;
  if (normals.is_empty()) {
    compute_flat_normals(positions, indices, computed_normals);
    normals_to_use = computed_normals;
  }

  r_normals_packed.reinitialize(positions.size());
  {
    MutableSpan<short4> dst(r_normals_packed.data(), r_normals_packed.size());
    const int n_len = math::min(int(normals_to_use.size()), int(positions.size()));
    gpu::convert_normals(Span<float3>(normals_to_use.data(), n_len), dst.slice(0, n_len));
    if (n_len < positions.size()) {
      const short4 default_nor = gpu::convert_normal<short4>(float3(0.0f, 0.0f, 1.0f));
      for (int i = n_len; i < positions.size(); i++) {
        r_normals_packed[i] = default_nor;
      }
    }
  }

  r_uvs.clear();
  if (!uvs.is_empty()) {
    r_uvs.reserve(positions.size());
    const int uv_len = math::min(int(uvs.size()), int(positions.size()));
    r_uvs.extend(uvs.data(), uv_len);
    for (int i = uv_len; i < positions.size(); i++) {
      r_uvs.append(float2(0.0f));
    }
  }
}

bool USDGeometryProcessor::pack_triangle_indices(const int vert_count,
                                                 Span<int> indices,
                                                 Vector<uint32_t> &r_indices)
{
  r_indices.clear();
  r_indices.reserve(indices.size());
  int skipped_tris = 0;
  for (int i = 0; i + 2 < indices.size(); i += 3) {
    const int a = indices[i];
    const int b = indices[i + 1];
    const int c = indices[i + 2];
    if (a < 0 || a >= vert_count || b < 0 || b >= vert_count || c < 0 || c >= vert_count) {
      skipped_tris++;
      continue;
    }
    r_indices.append(uint32_t(a));
    r_indices.append(uint32_t(b));
    r_indices.append(uint32_t(c));
  }

  if (skipped_tris > 0) {
    CLOG_WARN(&LOG, "Skipped %d triangle(s) with out-of-range indices", skipped_tris);
  }

  return !r_indices.is_empty();
}

GeometryData *USDGeometryProcessor::process_mesh(Span<float3> positions,
                                                 Span<float3> normals,
                                                 Span<float2> uvs,
                                                 Span<int> indices,
                                                 const GeometryAttributeDomain normal_domain,
                                                 const GeometryAttributeDomain uv_domain,
                                                 Span<float3> velocities,
                                                 Span<float3> accelerations,
                                                 const GeometryMotionSource motion_source,
                                                 const GeometryMotionDiagnostic motion_diagnostic,
                                                 Span<int> face_counts,
                                                 Span<int> face_indices)
{
  const int source_vertex_count = int(positions.size());

  /* When normals are not authored (for example the skel/blend-shape deform path clears them),
   * compute smooth point-domain normals from the shared, un-expanded topology *before* corner
   * expansion. Corner expansion splits every vertex per face when a corner-domain attribute (such
   * as face-varying UVs) is present; computing normals only afterwards would average a single
   * triangle per vertex and shade the surface faceted. */
  Vector<float3> computed_normals;
  GeometryAttributeDomain effective_normal_domain = normal_domain;
  if (normals.is_empty()) {
    compute_flat_normals(positions, indices, computed_normals);
    normals = computed_normals;
    effective_normal_domain = GeometryAttributeDomain::Point;
  }

  Vector<float3> expanded_positions;
  Vector<float3> expanded_normals;
  Vector<float2> expanded_uvs;
  Vector<int> expanded_indices;
  Vector<float3> expanded_velocities;
  Vector<float3> expanded_accelerations;
  /* Capture the corner-expansion layout so later constant-topology deform frames can
   * gather through it instead of re-running the split. The maps land on a stack receiver and are
   * moved onto the cache entry once it exists below; geom creation stays untouched. */
  GeometryData layout_cache;
  const bool expanded = expand_corner_attributes(positions,
                                                 normals,
                                                 uvs,
                                                 indices,
                                                 effective_normal_domain,
                                                 uv_domain,
                                                 expanded_positions,
                                                 expanded_normals,
                                                 expanded_uvs,
                                                 expanded_indices,
                                                 velocities,
                                                 accelerations,
                                                 expanded_velocities,
                                                 expanded_accelerations,
                                                 &layout_cache);
  if (expanded) {
    positions = expanded_positions;
    normals = expanded_normals;
    uvs = expanded_uvs;
    indices = expanded_indices;
    velocities = expanded_velocities;
    accelerations = expanded_accelerations;
  }

  Vector<short4> normals_packed;
  Vector<float2> packed_uvs;
  Vector<uint32_t> idx;
  if (!prepare_mesh_data(positions, normals, uvs, indices, normals_packed, packed_uvs, idx)) {
    return nullptr;
  }

  GeometryData *geom = new GeometryData();

  geom->bounds_valid = compute_bounds(positions, geom->bounds_center, geom->bounds_half_extent);
  prepare_motion_data(
      *geom, positions, velocities, accelerations, motion_source, motion_diagnostic);

  GPUVertFormat format{};
  const uint pos_id = GPU_vertformat_attr_add(&format, "pos", gpu::VertAttrType::SFLOAT_32_32_32);
  const uint nor_id = GPU_vertformat_attr_add(
      &format, "nor", gpu::VertAttrType::SNORM_16_16_16_16);
  const bool has_uv = !uvs.is_empty();
  const uint uv_id = has_uv ?
                         GPU_vertformat_attr_add(&format, "au", gpu::VertAttrType::SFLOAT_32_32) :
                         0u;
  if (has_uv) {
    GPU_vertformat_alias_add(&format, "a");
  }

  gpu::VertBuf *vbo = GPU_vertbuf_create_with_format_ex(format, GPU_USAGE_DYNAMIC);
  GPU_vertbuf_data_alloc(*vbo, positions.size());

  GPU_vertbuf_attr_fill(vbo, pos_id, positions.data());
  GPU_vertbuf_attr_fill(vbo, nor_id, normals_packed.data());
  if (has_uv) {
    GPU_vertbuf_attr_fill(vbo, uv_id, packed_uvs.data());
  }

  const uint32_t idx_min = *std::min_element(idx.begin(), idx.end());
  const uint32_t idx_max = *std::max_element(idx.begin(), idx.end());
  gpu::IndexBuf *ibo = GPU_indexbuf_build_from_memory(
      GPU_PRIM_TRIS, idx.data(), int(idx.size() / 3), int(idx_min), int(idx_max), false);

  geom->batch = MEM_new<draw::Batch>(
      __func__,
      GPU_batch_create_ex(GPU_PRIM_TRIS, vbo, ibo, GPU_BATCH_OWNS_VBO | GPU_BATCH_OWNS_INDEX));
  geom->vbo = vbo;
  geom->ibo = ibo;
  geom->pos_id = pos_id;
  geom->nor_id = nor_id;
  geom->uv_id = uv_id;
  geom->vertex_capacity = int(positions.size());
  geom->index_capacity = int(idx.size());
  geom->vertex_count = int(positions.size());
  geom->index_count = int(idx.size());
  geom->has_uv = has_uv;
  /* Adopt the captured corner-expansion layout. On a constant-topology deform frame
   * #update_mesh gathers new values through these maps instead of re-running the split. */
  geom->corner_expanded = layout_cache.corner_expanded;
  geom->corner_normals_expanded = layout_cache.corner_normals_expanded;
  geom->corner_uvs_expanded = layout_cache.corner_uvs_expanded;
  geom->corner_velocities_expanded = layout_cache.corner_velocities_expanded;
  geom->corner_accelerations_expanded = layout_cache.corner_accelerations_expanded;
  geom->corner_position_map = std::move(layout_cache.corner_position_map);
  geom->corner_normal_map = std::move(layout_cache.corner_normal_map);
  geom->corner_uv_map = std::move(layout_cache.corner_uv_map);
  /* Move the owned working arrays into the cache instead of copying them. The GPU
   * fills above already consumed `positions`/`packed_uvs`/`idx`, so stealing their buffers here is
   * safe. Corner-expanded arrays live in the `expanded_*` locals; the un-expanded `positions`,
   * un-expanded `indices`, and authored `normals` may still be non-owning views into the caller's
   * `MeshData`, so those fall back to a copy. `packed_uvs` is always an owned local. */
  Vector<float3> store_positions = expanded ? std::move(expanded_positions) :
                                              Vector<float3>(positions);
  Vector<float3> store_normals = expanded                     ? std::move(expanded_normals) :
                                 !computed_normals.is_empty() ? std::move(computed_normals) :
                                                                Vector<float3>(normals);
  Vector<int> store_indices = expanded ? std::move(expanded_indices) : Vector<int>(indices);
  store_mesh_data(*geom,
                  std::move(store_positions),
                  std::move(store_normals),
                  std::move(packed_uvs),
                  std::move(store_indices),
                  source_vertex_count,
                  Vector<int>(face_counts),
                  Vector<int>(face_indices));

  return geom;
}

GeometryData *USDGeometryProcessor::process_mesh(const MeshData &mesh)
{
  return process_mesh(mesh.positions.as_span(),
                      mesh.normals.as_span(),
                      mesh.uvs.as_span(),
                      mesh.indices.as_span(),
                      mesh.normal_domain,
                      mesh.uv_domain,
                      mesh.velocities.as_span(),
                      mesh.accelerations.as_span(),
                      mesh.motion_source,
                      mesh.motion_diagnostic,
                      mesh.face_counts.as_span(),
                      mesh.face_indices.as_span());
}

GeometryData *USDGeometryProcessor::copy_mesh(const GeometryData &geometry)
{
  GeometryData *copy = process_mesh(geometry.mesh_positions.as_span(),
                                    geometry.mesh_normals.as_span(),
                                    geometry.mesh_uvs.as_span(),
                                    geometry.mesh_indices.as_span(),
                                    GeometryAttributeDomain::Point,
                                    GeometryAttributeDomain::Point,
                                    geometry.velocities.as_span(),
                                    geometry.accelerations.as_span(),
                                    geometry.motion_source,
                                    geometry.motion_diagnostic,
                                    geometry.mesh_face_counts.as_span(),
                                    geometry.mesh_face_indices.as_span());
  if (copy != nullptr) {
    copy->mesh_source_vertex_count = geometry.mesh_source_vertex_count;
  }
  return copy;
}

bool USDGeometryProcessor::topology_matches(const GeometryData &geometry,
                                            Span<float3> positions,
                                            Span<int> indices,
                                            Span<int> face_counts,
                                            Span<int> face_indices) const
{
  const int source_vertex_count = geometry.mesh_source_vertex_count > 0 ?
                                      geometry.mesh_source_vertex_count :
                                      geometry.mesh_positions.size();
  if (source_vertex_count != positions.size()) {
    return false;
  }

  if (!geometry.mesh_face_counts.is_empty() || !face_counts.is_empty()) {
    if (!int_spans_equal(geometry.mesh_face_counts.as_span(), face_counts)) {
      return false;
    }
  }

  if (!geometry.mesh_face_indices.is_empty() || !face_indices.is_empty()) {
    if (!int_spans_equal(geometry.mesh_face_indices.as_span(), face_indices)) {
      return false;
    }
  }

  if (geometry.mesh_face_counts.is_empty() && geometry.mesh_face_indices.is_empty() &&
      face_counts.is_empty() && face_indices.is_empty())
  {
    return int_spans_equal(geometry.mesh_indices.as_span(), indices);
  }

  return true;
}

bool USDGeometryProcessor::update_mesh(GeometryData &geometry,
                                       Span<float3> positions,
                                       Span<float3> normals,
                                       Span<float2> uvs,
                                       Span<int> indices,
                                       const GeometryAttributeDomain normal_domain,
                                       const GeometryAttributeDomain uv_domain,
                                       Span<float3> velocities,
                                       Span<float3> accelerations,
                                       const GeometryMotionSource motion_source,
                                       const GeometryMotionDiagnostic motion_diagnostic,
                                       Span<int> face_counts,
                                       Span<int> face_indices)
{
  if (geometry.vbo == nullptr || geometry.ibo == nullptr || geometry.batch == nullptr) {
    return false;
  }
  if (!uvs.is_empty() && !geometry.has_uv) {
    return false;
  }

  const int source_vertex_count = int(positions.size());

  /* Self-guard for the index-buffer reuse fast path: compare the incoming, still
   * un-expanded topology against the cached topology *before* corner expansion rewrites the spans.
   * On a match the resident IBO is byte-identical to what is already uploaded (and `update_mesh`
   * never grows `index_capacity`), so the entire index validate/pack/upload below is redundant and
   * is skipped. Correctness does not depend on the caller's `topology_matches` precondition. */
  const bool topology_unchanged = topology_matches(
      geometry, positions, indices, face_counts, face_indices);

  /* See process_mesh: compute smooth point-domain normals from the un-expanded topology before
   * corner expansion when normals are not authored, so deformed meshes with face-varying UVs are
   * not shaded faceted. */
  Vector<float3> computed_normals;
  GeometryAttributeDomain effective_normal_domain = normal_domain;
  if (normals.is_empty()) {
    compute_flat_normals(positions, indices, computed_normals);
    normals = computed_normals;
    effective_normal_domain = GeometryAttributeDomain::Point;
  }

  Vector<float3> expanded_positions;
  Vector<float3> expanded_normals;
  Vector<float2> expanded_uvs;
  Vector<int> expanded_indices;
  Vector<float3> expanded_velocities;
  Vector<float3> expanded_accelerations;
  bool expanded = false;
  bool gathered = false;
  if (topology_unchanged && geometry.corner_expanded &&
      gather_expanded_attributes(geometry,
                                 positions,
                                 normals,
                                 uvs,
                                 velocities,
                                 accelerations,
                                 expanded_positions,
                                 expanded_normals,
                                 expanded_uvs,
                                 expanded_velocities,
                                 expanded_accelerations))
  {
    /* Constant-topology deform frame with a cached corner-expansion layout: the gather
     * pulled this frame's new values through the cached source maps instead of re-deriving the
     * split. The layout (and therefore `expanded_indices`) is invariant on this path, so the
     * cached expanded indices are reused directly; the index upload itself is already skipped
     * above. */
    expanded = true;
    gathered = true;
    positions = expanded_positions;
    normals = expanded_normals;
    uvs = expanded_uvs;
    velocities = expanded_velocities;
    accelerations = expanded_accelerations;
    /* The cached `mesh_indices` already hold the expanded indices from the cold build; reuse them
     * so the per-vertex counts match and the store below re-stores identical content. */
    indices = geometry.mesh_indices.as_span();
  }
  else {
    expanded = expand_corner_attributes(positions,
                                        normals,
                                        uvs,
                                        indices,
                                        effective_normal_domain,
                                        uv_domain,
                                        expanded_positions,
                                        expanded_normals,
                                        expanded_uvs,
                                        expanded_indices,
                                        velocities,
                                        accelerations,
                                        expanded_velocities,
                                        expanded_accelerations);
    if (expanded) {
      positions = expanded_positions;
      normals = expanded_normals;
      uvs = expanded_uvs;
      indices = expanded_indices;
      velocities = expanded_velocities;
      accelerations = expanded_accelerations;
    }
  }

  if (positions.is_empty() || indices.is_empty()) {
    return false;
  }
  Vector<short4> normals_packed;
  Vector<float2> packed_uvs;
  prepare_vertex_data(positions, normals, uvs, indices, normals_packed, packed_uvs);

  /* Only validate/pack the index buffer when topology actually changed; otherwise the cached IBO
   * already holds the correct indices. */
  Vector<uint32_t> idx;
  if (!topology_unchanged) {
    if (!pack_triangle_indices(int(positions.size()), indices, idx)) {
      return false;
    }
    if (idx.size() > geometry.index_capacity) {
      return false;
    }
  }
  if (positions.size() > geometry.vertex_capacity) {
    return false;
  }

  geometry.bounds_valid = compute_bounds(
      positions, geometry.bounds_center, geometry.bounds_half_extent);
  geometry.vertex_count = int(positions.size());
  if (!topology_unchanged) {
    geometry.index_count = int(idx.size());
  }
  prepare_motion_data(
      geometry, positions, velocities, accelerations, motion_source, motion_diagnostic);

  /* Upload positions/normals/uvs. #GPU_vertbuf_attr_fill copies `vertex_len` (==
   * `vertex_capacity`, fixed at the cold build) entries, so an under-capacity live buffer must be
   * padded out to capacity. Rather than allocate and zero-fill a fresh full-capacity buffer every
   * frame, each attribute keeps a persistent capacity-sized scratch on `geometry`
   * whose constant padding tail is filled once (or whenever capacity grows); per frame only the
   * live
   * `[0, vertex_count)` slice is overwritten. When the live count equals capacity the live buffer
   * is uploaded directly and no scratch is touched. */
  if (positions.size() < geometry.vertex_capacity) {
    Vector<float3> &scratch = geometry.padded_positions_scratch;
    if (scratch.size() != geometry.vertex_capacity) {
      scratch.reinitialize(geometry.vertex_capacity);
      scratch.fill(float3(0.0f));
    }
    scratch.as_mutable_span().slice(0, positions.size()).copy_from(positions);
    GPU_vertbuf_attr_fill(geometry.vbo, geometry.pos_id, scratch.data());
  }
  else {
    GPU_vertbuf_attr_fill(geometry.vbo, geometry.pos_id, positions.data());
  }

  if (normals_packed.size() < geometry.vertex_capacity) {
    Vector<short4> &scratch = geometry.padded_normals_scratch;
    if (scratch.size() != geometry.vertex_capacity) {
      const short4 default_nor = gpu::convert_normal<short4>(float3(0.0f, 0.0f, 1.0f));
      scratch.reinitialize(geometry.vertex_capacity);
      scratch.fill(default_nor);
    }
    scratch.as_mutable_span().slice(0, normals_packed.size()).copy_from(normals_packed.as_span());
    GPU_vertbuf_attr_fill(geometry.vbo, geometry.nor_id, scratch.data());
  }
  else {
    GPU_vertbuf_attr_fill(geometry.vbo, geometry.nor_id, normals_packed.data());
  }

  if (geometry.has_uv) {
    if (packed_uvs.size() < geometry.vertex_capacity) {
      Vector<float2> &scratch = geometry.padded_uvs_scratch;
      if (scratch.size() != geometry.vertex_capacity) {
        scratch.reinitialize(geometry.vertex_capacity);
        scratch.fill(float2(0.0f));
      }
      if (!packed_uvs.is_empty()) {
        scratch.as_mutable_span().slice(0, packed_uvs.size()).copy_from(packed_uvs.as_span());
      }
      else {
        /* UVs vanished on this frame (sampled UVs missing). The scratch may still hold prior-frame
         * UVs in the live region, so default the live `[0, vertex_count)` slice back to zero
         * rather than uploading stale data for referenced vertices. */
        scratch.as_mutable_span().slice(0, geometry.vertex_count).fill(float2(0.0f));
      }
      GPU_vertbuf_attr_fill(geometry.vbo, geometry.uv_id, scratch.data());
    }
    else {
      GPU_vertbuf_attr_fill(geometry.vbo, geometry.uv_id, packed_uvs.data());
    }
  }

  /* Skip the index pad/squeeze/upload entirely when topology is unchanged: the resident IBO
   * already holds the correct, validated indices. The cold IBO build happens in
   * #process_mesh, so this counter only tracks redundant per-frame rebuilds. */
  if (!topology_unchanged) {
    if (idx.size() < geometry.index_capacity) {
      const uint32_t degenerate_index = idx.is_empty() ? 0u : idx.first();
      const int old_size = idx.size();
      idx.resize(geometry.index_capacity);
      for (int i = old_size; i < geometry.index_capacity; i++) {
        idx[i] = degenerate_index;
      }
    }
    GPU_indexbuf_use(geometry.ibo);
    if (geometry.ibo->is_32bit()) {
      GPU_indexbuf_update_sub(geometry.ibo, 0, idx.size() * sizeof(uint32_t), idx.data());
    }
    else {
      Vector<uint16_t> idx_short;
      idx_short.reserve(idx.size());
      const uint32_t index_base = geometry.ibo->index_base_get();
      for (const uint32_t index : idx) {
        if (index < index_base) {
          return false;
        }
        const uint32_t squeezed_index = index - index_base;
        if (squeezed_index > 0xffffu) {
          return false;
        }
        idx_short.append(uint16_t(squeezed_index));
      }
      GPU_indexbuf_update_sub(
          geometry.ibo, 0, idx_short.size() * sizeof(uint16_t), idx_short.data());
    }
  }
  /* Move the owned working arrays into the cache instead of copying. The GPU fills
   * above already consumed them, so stealing their buffers is safe. Corner-expanded arrays live in
   * the `expanded_*` locals; un-expanded `positions`/`indices` and authored `normals` may still be
   * non-owning views into the caller's data, so those fall back to a copy. When `has_uv`, the
   * padded `packed_uvs` local is owned and moved. */
  Vector<float3> store_positions = expanded ? std::move(expanded_positions) :
                                              Vector<float3>(positions);
  Vector<float3> store_normals = expanded                     ? std::move(expanded_normals) :
                                 !computed_normals.is_empty() ? std::move(computed_normals) :
                                                                Vector<float3>(normals);
  /* On the gather path the cached expanded indices are unchanged; `indices` aliases
   * `geometry.mesh_indices`, so copy it (do not move from it) to re-store identical content. */
  Vector<int> store_indices = gathered ? Vector<int>(indices) :
                              expanded ? std::move(expanded_indices) :
                                         Vector<int>(indices);
  Vector<float2> store_uvs = geometry.has_uv ? std::move(packed_uvs) : Vector<float2>(uvs);
  store_mesh_data(geometry,
                  std::move(store_positions),
                  std::move(store_normals),
                  std::move(store_uvs),
                  std::move(store_indices),
                  source_vertex_count,
                  Vector<int>(face_counts),
                  Vector<int>(face_indices));
  return true;
}

}  // namespace blender::draw::usd_direct
