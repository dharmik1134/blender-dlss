/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "eevee_defines.hh"

#include "draw_shader_shared.hh"
#include "eevee_acceleration_structure_shared.hh"
#include "gpu_shader_attribute_load.bsl.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"

namespace eevee {

struct AccelerationStructure {
  [[acceleration_structure(SCENE_TLAS_SLOT)]] const accelerationStructure scene_as;
  [[storage(NORMALS_BUFFERS_SLOT, read)]] const uint *(&normals_buffers)[];
  [[storage(INDEX_BUFFERS_SLOT, read)]] const uint *(&indices_buffers)[];
  [[storage(AS_MESH_INFO_BUF_SLOT, read)]] const RayQueryMeshInfo (&mesh_infos)[];
  [[storage(AS_INSTANCE_ID_MAP_BUF_SLOT, read)]] const uint (&instance_id_to_resource_id)[];
  [[storage(AS_OBJECT_BOUNDS_BUF_SLOT, read)]] const ObjectBounds (&object_bounds)[];

  uint load_vertex_index(uint mesh_index, uint element_index) const
  {
    RayQueryMeshInfo info = mesh_infos[mesh_index];

    uint index;
    if (info.index_is_32bit) {
      index = indices_buffers[mesh_index][element_index];
    }
    else {
      /* 16 bit indices. */
      index = indices_buffers[mesh_index][element_index >> 1u];
      index = ((element_index & 1u) == 0) ? (index & 0xFFFFu) : (index >> 16u);
    }
    return index + info.index_base;
  }

  uint3 load_triangle_indices(uint mesh_index, uint primitive_id) const
  {
    uint element_index = primitive_id * 3;
    return uint3(load_vertex_index(mesh_index, element_index + 0),
                 load_vertex_index(mesh_index, element_index + 1),
                 load_vertex_index(mesh_index, element_index + 2));
  }

  float3 load_vertex_normal(uint mesh_index, uint vertex_index) const
  {
    switch (mesh_infos[mesh_index].normal_format) {
      case NORMAL_FORMAT_SNORM_10_10_10_2: {
        uint data = normals_buffers[mesh_index][vertex_index];
        return gpu_attr_decode_1010102_snorm(data).xyz;
      }
      case NORMAL_FORMAT_SNORM_16_16_16_16: {
        uint data0 = normals_buffers[mesh_index][vertex_index * 2 + 0];
        uint data1 = normals_buffers[mesh_index][vertex_index * 2 + 1];
        return gpu_attr_decode_short4_to_float4_snorm(data0, data1).xyz;
      }
      case NORMAL_FORMAT_SFLOAT_32_32_32: {
        uint base = vertex_index * 3;
        return uintBitsToFloat(uint3(normals_buffers[mesh_index][base + 0],
                                     normals_buffers[mesh_index][base + 1],
                                     normals_buffers[mesh_index][base + 2]));
      }
    }
    return float3(0.0f);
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

/**
 * A Fast and Robust Method for Avoiding Self-Intersection
 * Carsten Wächter and Nikolaus Binder
 * https://www.realtimerendering.com/raytracinggems/unofficial_RayTracingGems_v1.6.pdf
 */

/* Normal points outward for rays exiting the surface, else is flipped. */
float3 offset_ray_origin(const float3 P, const float3 Ng)
{
  const float origin = 1.0f / 32.0f;
  const float float_scale = 1.0f / 65536.0f;
  const float int_scale = 256.0f;

  int3 of_i = int3(int_scale * Ng.x, int_scale * Ng.y, int_scale * Ng.z);

  float3 p_i = float3(intBitsToFloat(floatBitsToInt(P.x) + ((P.x < 0) ? -of_i.x : of_i.x)),
                      intBitsToFloat(floatBitsToInt(P.y) + ((P.y < 0) ? -of_i.y : of_i.y)),
                      intBitsToFloat(floatBitsToInt(P.z) + ((P.z < 0) ? -of_i.z : of_i.z)));

  return float3(abs(P.x) < origin ? P.x + float_scale * Ng.x : p_i.x,
                abs(P.y) < origin ? P.y + float_scale * Ng.y : p_i.y,
                abs(P.z) < origin ? P.z + float_scale * Ng.z : p_i.z);
}

}  // namespace eevee
