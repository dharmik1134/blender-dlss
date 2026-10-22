/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "eevee_defines.hh"

#include "eevee_acceleration_structure_shared.hh"
#include "gpu_shader_attribute_load.bsl.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"

namespace eevee {

struct AccelerationStructure {
  [[acceleration_structure(SCENE_TLAS_SLOT)]] const accelerationStructure scene_as;
  [[storage_array(NORMALS_BUFFERS_SLOT, read)]] const uint (&normals_buffers)[][];
  [[storage_array(INDEX_BUFFERS_SLOT, read)]] const uint (&indices_buffers)[][];
  [[storage(RAY_QUERY_MESH_INFO_BUF_SLOT, read)]] const RayQueryMeshInfo (&ray_query_mesh_infos)[];

  uint load_vertex_index(uint mesh_index, uint element_index) const
  {
    RayQueryMeshInfo info = ray_query_mesh_infos[mesh_index];

    uint index;
    if (info.index_is_32bit) {
      index = indices_buffers[mesh_index][element_index];
    }
    else {
      /* 16 bit indices. */
      index = indices_buffers[mesh_index][element_index >> 1u];
      index = ((element_index & 1u) == 0u) ? (index & 0xFFFFu) : (index >> 16u);
    }
    return index + info.index_base;
  }

  uint3 load_triangle_indices(uint mesh_index, uint primitive_id) const
  {
    uint element_index = primitive_id * 3u;
    return uint3(load_vertex_index(mesh_index, element_index + 0u),
                 load_vertex_index(mesh_index, element_index + 1u),
                 load_vertex_index(mesh_index, element_index + 2u));
  }

  float3 load_vertex_normal(uint mesh_index, uint vertex_index) const
  {
    switch (ray_query_mesh_infos[mesh_index].normal_format) {
      case NORMAL_FORMAT_SNORM_10_10_10_2: {
        uint data = normals_buffers[mesh_index][vertex_index];
        return gpu_attr_decode_1010102_snorm(data).xyz;
      }
      case NORMAL_FORMAT_SNORM_16_16_16_16: {
        uint data0 = normals_buffers[mesh_index][vertex_index * 2u + 0u];
        uint data1 = normals_buffers[mesh_index][vertex_index * 2u + 1u];
        return gpu_attr_decode_short4_to_float4_snorm(data0, data1).xyz;
      }
      case NORMAL_FORMAT_SFLOAT_32_32_32: {
        uint base = vertex_index * 3u;
        return uintBitsToFloat(uint3(normals_buffers[mesh_index][base + 0u],
                                     normals_buffers[mesh_index][base + 1u],
                                     normals_buffers[mesh_index][base + 2u]));
      }
      case NORMAL_FORMAT_NONE:
        return float3(0.0f, 0.0f, 0.0f);
    }
  }

  float3 load_interpolated_normal(uint mesh_index, uint primitive_id, float2 barycentrics) const
  {
    uint3 tri = load_triangle_indices(mesh_index, primitive_id);
    float3 n0 = load_vertex_normal(mesh_index, tri.x);
    float3 n1 = load_vertex_normal(mesh_index, tri.y);
    float3 n2 = load_vertex_normal(mesh_index, tri.z);
    float3 N = n0 * (1.0f - barycentrics.x - barycentrics.y) + n1 * barycentrics.x +
               n2 * barycentrics.y;
    return safe_normalize(N);
  }
};

}  // namespace eevee
