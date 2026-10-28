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

  [[resource_table]] Output &field_output = kg.field_output;
  if (field_output.output_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
    field_output.output_int[i] = sd.value_int;
  }
  else if (field_output.output_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
    if (field_output.output_components == 1) [[static_branch]] {
      field_output.output_float[i] = sd.value_float;
    }
    else if (field_output.output_components == 3) [[static_branch]] {
      field_output.output_float[i * 3u + 0u] = sd.value_float3.x;
      field_output.output_float[i * 3u + 1u] = sd.value_float3.y;
      field_output.output_float[i * 3u + 2u] = sd.value_float3.z;
    }
    else if (field_output.output_components == 4) [[static_branch]] {
      field_output.output_float[i * 4u + 0u] = sd.value_float4.x;
      field_output.output_float[i * 4u + 1u] = sd.value_float4.y;
      field_output.output_float[i * 4u + 2u] = sd.value_float4.z;
      field_output.output_float[i * 4u + 3u] = sd.value_float4.w;
    }
  }
}

}  // namespace geometry_field
