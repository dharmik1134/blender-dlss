/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * Prototype: ray-query prepass.
 *
 * Fullscreen visibility pass replacing the rasterized gbuffer prepass. Supports solid (object)
 * shading with object or single color and flat lighting only.
 * TODO: per-material colors and normal-based lighting (fake or real normals) are future
 * extension points, along with cavity, curvature, shadows and outline.
 */

#pragma once

#include "draw_view.bsl.hh"
#include "gpu_shader_fullscreen.bsl.hh"
#include "workbench_common.bsl.hh"
#include "workbench_shader_shared.hh"

namespace workbench::prepass_rt {

struct Resources {
  [[storage(0, read)]] const float4 (&instance_colors)[];
  [[uniform(1)]] const PrepassRTData &pass_data;
  [[acceleration_structure(2)]] const accelerationStructure as;
};

[[vertex]] void vert([[vertex_id]] const int &vert_id, [[position]] float4 &out_pos)
{
  fullscreen_vertex(vert_id, out_pos);
}

struct FragOut {
  [[frag_color(0)]] float4 material;
  [[frag_color(1)]] float2 normal;
};

[[fragment]] void frag([[frag_coord]] const float4 &frag_coord,
                       [[resource_table]] Resources &srt,
                       [[resource_table]] const draw::View &views,
                       [[out]] FragOut &frag_out,
                       [[frag_depth(any)]] float &out_depth)
{
  const ViewMatrices view = views.get(0);
  const float2 screen_uv = frag_coord.xy / srt.pass_data.resolution;

  /* Camera ray through the pixel. */
  const float3 origin = view.position();
  const float3 dir = view.is_perspective() ?
                          normalize(view.point_screen_to_world(float3(screen_uv, 0.0f)) - origin) :
                          -view.forward();

  rayQuery query;
  /* Note #near()/#far() can be negative depending on the view matrix layout
   * (same usage as eevee_ray_trace). */
  rayQueryInitialize(query, srt.as, gpu_RayFlagsTerminateOnFirstHit, 0xFF, origin,
                     abs(view.near()), dir, abs(view.far()));
  rayQueryProceed(query);

  /* Placeholder normal: flat lighting does not use it, but the deferred composite samples
   * normal_tx unconditionally, so it must hold a defined value. Fake or real normals are a
   * future extension point. */
  frag_out.normal = normal_encode(true, float3(0.0f, 0.0f, 1.0f));

  if (rayQueryGetIntersectionType(query, true) != gpu_RayQueryCommittedIntersectionNone) {
    const float t = rayQueryGetIntersectionT(query, true);
    const float3 P = origin + dir * t;
    out_depth = view.point_world_to_screen(P).z;

    const uint instance_id = rayQueryGetIntersectionInstanceId(query, true);
    const float3 color = srt.instance_colors[instance_id].rgb;
    /* Same defaults as Material(float3): roughness 0.4, metallic 0.0. */
    frag_out.material = float4(color, float_pair_encode(0.4f, 0.0f));
  }
  else {
    /* Miss: keep the cleared background (depth 1.0). */
    out_depth = 1.0f;
    frag_out.material = float4(0.0f);
  }
}

PipelineGraphic prepass(vert, frag);

}  // namespace workbench::prepass_rt
