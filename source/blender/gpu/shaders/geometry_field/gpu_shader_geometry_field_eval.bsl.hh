/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * Compute shader that evaluates a geometry nodes field, one invocation per element of the domain.
 */

#pragma once

#include "gpu_shader_geometry_field_defines.hh"
#include "gpu_shader_geometry_field_lib.bsl.hh"
#include "gpu_shader_geometry_field_nodetree_lib.bsl.hh"

namespace geometry_field {

[[compute]] [[local_size(GEOMETRY_FIELD_GROUP_SIZE)]]
void evaluate([[resource_table]] KernelGlobals &kg, [[global_invocation_id]] const uint3 global_id)
{
  const uint i = global_id.x;
  if (i >= uint(kg.element_count)) {
    return;
  }

  ShadingData sd;
  sd.index = i;
  nodetree_field(kg, sd);

  if (kg.field_output.output_type_0 == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
    kg.field_output.output_int_0[i] = sd.value_int_0;
  }
  else if (kg.field_output.output_type_0 == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
    if (kg.field_output.output_components_0 == 1) [[static_branch]] {
      kg.field_output.output_float_0[i] = sd.value_float_0;
    }
    else if (kg.field_output.output_components_0 == 3) [[static_branch]] {
      kg.field_output.output_float_0[i * 3u + 0u] = sd.value_float3_0.x;
      kg.field_output.output_float_0[i * 3u + 1u] = sd.value_float3_0.y;
      kg.field_output.output_float_0[i * 3u + 2u] = sd.value_float3_0.z;
    }
    else if (kg.field_output.output_components_0 == 4) [[static_branch]] {
      kg.field_output.output_float_0[i * 4u + 0u] = sd.value_float4_0.x;
      kg.field_output.output_float_0[i * 4u + 1u] = sd.value_float4_0.y;
      kg.field_output.output_float_0[i * 4u + 2u] = sd.value_float4_0.z;
      kg.field_output.output_float_0[i * 4u + 3u] = sd.value_float4_0.w;
    }
  }

  if (kg.field_output.output_type_1 == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
    kg.field_output.output_int_1[i] = sd.value_int_1;
  }
  else if (kg.field_output.output_type_1 == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
    if (kg.field_output.output_components_1 == 1) [[static_branch]] {
      kg.field_output.output_float_1[i] = sd.value_float_1;
    }
    else if (kg.field_output.output_components_1 == 3) [[static_branch]] {
      kg.field_output.output_float_1[i * 3u + 0u] = sd.value_float3_1.x;
      kg.field_output.output_float_1[i * 3u + 1u] = sd.value_float3_1.y;
      kg.field_output.output_float_1[i * 3u + 2u] = sd.value_float3_1.z;
    }
    else if (kg.field_output.output_components_1 == 4) [[static_branch]] {
      kg.field_output.output_float_1[i * 4u + 0u] = sd.value_float4_1.x;
      kg.field_output.output_float_1[i * 4u + 1u] = sd.value_float4_1.y;
      kg.field_output.output_float_1[i * 4u + 2u] = sd.value_float4_1.z;
      kg.field_output.output_float_1[i * 4u + 3u] = sd.value_float4_1.w;
    }
  }

  if (kg.field_output.output_type_2 == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
    kg.field_output.output_int_2[i] = sd.value_int_2;
  }
  else if (kg.field_output.output_type_2 == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
    if (kg.field_output.output_components_2 == 1) [[static_branch]] {
      kg.field_output.output_float_2[i] = sd.value_float_2;
    }
    else if (kg.field_output.output_components_2 == 3) [[static_branch]] {
      kg.field_output.output_float_2[i * 3u + 0u] = sd.value_float3_2.x;
      kg.field_output.output_float_2[i * 3u + 1u] = sd.value_float3_2.y;
      kg.field_output.output_float_2[i * 3u + 2u] = sd.value_float3_2.z;
    }
    else if (kg.field_output.output_components_2 == 4) [[static_branch]] {
      kg.field_output.output_float_2[i * 4u + 0u] = sd.value_float4_2.x;
      kg.field_output.output_float_2[i * 4u + 1u] = sd.value_float4_2.y;
      kg.field_output.output_float_2[i * 4u + 2u] = sd.value_float4_2.z;
      kg.field_output.output_float_2[i * 4u + 3u] = sd.value_float4_2.w;
    }
  }

  if (kg.field_output.output_type_3 == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
    kg.field_output.output_int_3[i] = sd.value_int_3;
  }
  else if (kg.field_output.output_type_3 == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
    if (kg.field_output.output_components_3 == 1) [[static_branch]] {
      kg.field_output.output_float_3[i] = sd.value_float_3;
    }
    else if (kg.field_output.output_components_3 == 3) [[static_branch]] {
      kg.field_output.output_float_3[i * 3u + 0u] = sd.value_float3_3.x;
      kg.field_output.output_float_3[i * 3u + 1u] = sd.value_float3_3.y;
      kg.field_output.output_float_3[i * 3u + 2u] = sd.value_float3_3.z;
    }
    else if (kg.field_output.output_components_3 == 4) [[static_branch]] {
      kg.field_output.output_float_3[i * 4u + 0u] = sd.value_float4_3.x;
      kg.field_output.output_float_3[i * 4u + 1u] = sd.value_float4_3.y;
      kg.field_output.output_float_3[i * 4u + 2u] = sd.value_float4_3.z;
      kg.field_output.output_float_3[i * 4u + 3u] = sd.value_float4_3.w;
    }
  }
}

}  // namespace geometry_field
