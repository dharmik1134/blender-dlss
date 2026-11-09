/* SPDX-FileCopyrightText: 2022-2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * Light nodetree processing outputing only one value for the whole light.
 */

#pragma once

#include "eevee_attributes_light_lib.bsl.hh" /* IWYU pragma: export */
#include "eevee_nodetree_frag_lib.bsl.hh"
#include "eevee_pipeline.bsl.hh"
#include "eevee_surf_common.bsl.hh"

float4 closure_to_rgba_light(KernelGlobals &kg, ShadingData &sd, Closure /*cl*/)
{
  float3 transmittance = sd.transmittance;
  closure_weights_reset(kg, sd, 0.0f);
  return float4(0.0f, 0.0f, 0.0f, saturate(1.0f - average(transmittance)));
}

namespace eevee {

struct SurfLight {
  [[storage(LIGHT_BUF_SLOT, read_write)]] LightData (&lights_buf)[];

  [[push_constant]] int light_id;
};

[[fragment]]
void surf_light([[resource_table]] KernelGlobals &kg,
                [[resource_table]] PipelineConstants &pipe,
                [[resource_table]] SurfLight &srt,
                [[resource_table]] const Uniform &uni,
                [[resource_table]] const draw::View &views,
                [[frag_coord]] const float4 frag_co,
                [[in]] const VertOutCommon &interp,
                [[front_facing]] const bool front_face)
{
  const ViewMatrices view = views.get(0);

  ShadingData sd = init_globals(pipe, uni, interp, view, front_face, frag_co);

  sd.N = float3(1.0f, 0.0f, 0.0f);
  sd.Ng = sd.N;
  sd.P = -sd.N;
  attrib_load(LightPoint{sd.P});

  nodetree_surface(kg, sd, 0.0f);

  srt.lights_buf[srt.light_id].color *= sd.emission;
}
}  // namespace eevee
