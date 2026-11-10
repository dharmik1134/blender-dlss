/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_compat.hh"
#include "gpu_shader_2D_backdrop_common.bsl.hh"

namespace builtin::backdrop_composite {

struct Resource {
  [[push_constant]] float4x4 ModelViewProjectionMatrix;
  [[push_constant]] float4 material;  /* x: saturation, y: brightness, z: noise, w: contrast */
  [[push_constant]] float4 material2; /* x: dispersion, y: shadow alpha threshold */

  [[push_constant]] float4 mask_rect;    /* Panel center in window pixels (xy), half-size (zw). */
  [[push_constant]] float4 mask_info;    /* x: corner radius px, y: use rect (0/1), zw: region size px. */
  [[push_constant]] float4 mask_corners; /* Per-corner rounding: BL, BR, TR, TL (1 = rounded). */
  [[push_constant]] float4 blur_clamp;   /* Valid UV range (min xy, max zw) for blur taps. */
  [[push_constant]] float4 rect_geom;    /* Quad rect (xmin, ymin, xmax, ymax), window px. */
  [[push_constant]] float4 rect_icon;    /* UV rect matching the quad (region texture). */
  [[push_constant]] float4 blur_rect;    /* Content origin (xy) and scale (zw) in the blur texture. */
  [[sampler(0)]]    sampler2D region_tx; /* Region color, its alpha drives the fallback mask. */
  [[sampler(1)]]    sampler2D blur_tx;   /* Blurred backdrop (Kawase level 0). */
};

[[vertex]] void main_vert([[resource_table]] const Resource &srt,
                          [[vertex_id]] const int vertex_id,
                          [[position]] float4 &out_pos,
                          [[out]] backdrop::VertOut &v_out)
{
  float2 co, uv;
  backdrop::quad_corner(srt.rect_geom, vertex_id, co, uv);
  out_pos = srt.ModelViewProjectionMatrix * float4(co, 0.0f, 1.0f);
  v_out.texCoord_interp = uv;
}

float panel_mask(const Resource &srt, float4 frag_co, float2 t, float a)
{
  if (srt.mask_info.y > 0.5f) {
    /* Rounded-rect coverage of the panel for *floating regions*, so the soft shadow
     * around it (which is also stored in the region alpha) never gets touched. */
    float2 offset_from_center = frag_co.xy - srt.mask_rect.xy;
    float2 half_size = srt.mask_rect.zw;
    float corner_radius = srt.mask_info.x;

    /* Per-corner enable flags: x bottom-left, y bottom-right, z top-right, w top-left. */
    bool is_left = offset_from_center.x < 0.0f;
    bool is_bottom = offset_from_center.y < 0.0f;
    float corner_enabled = is_left ? (is_bottom ? srt.mask_corners.x : srt.mask_corners.w) :
                                     (is_bottom ? srt.mask_corners.y : srt.mask_corners.z);
    float active_radius = corner_radius * corner_enabled;

    /* Signed distance to a rounded box (negative inside). */
    float2 corner_offset = abs(offset_from_center) - (half_size - active_radius);
    float distance_to_edge = length(max(corner_offset, 0.0f)) +
                             min(max(corner_offset.x, corner_offset.y), 0.0f) - active_radius;
    /* Half-pixel anti-aliasing. */
    return clamp(0.5f - distance_to_edge, 0.0f, 1.0f);
  }
  /* TODO(Tri): Only pies & tooltips reach this alpha-threshold fallback. The region alpha holds
   * both the panel and its drop shadow, so everything above menu_shadow_fac counts as "panel"
   * (alpha below ~25% is not blurred). Give them recorded rects... */
  return smoothstep(srt.material2.y, srt.material2.y + 0.1f, a);
}

struct FragOut {
  [[frag_color(0)]] float4 color;
};

[[fragment]] void main_frag([[resource_table]] const Resource &srt,
                            [[frag_coord]] const float4 frag_co,
                            [[in]] const builtin::backdrop::VertOut &v_out,
                            [[out]] FragOut &frag_out)
{
  /* texCoord_interp runs over rect_icon, like the stock region blend. */
  float2 t = (v_out.texCoord_interp - srt.rect_icon.xy) /
             (srt.rect_icon.zw - srt.rect_icon.xy);

  float a = texture(srt.region_tx, v_out.texCoord_interp).a;
  float m = panel_mask(srt, frag_co, t, a);

  /* Rect masks (overlap regions) ignore areas the region left transparent. */
  if (srt.material2.z > 0.0f) {
    m *= smoothstep(0.0f, srt.material2.z, a);
  }

  float2 uv = srt.blur_rect.xy + t * srt.blur_rect.zw;
  /* Dispersion, scales from the center. */
  float2 distFromCenter = t - 0.5f;
  // float2 d = distFromCenter * srt.material2.x * blur_rect.zw;
  float2 cubic = distFromCenter * distFromCenter * distFromCenter;
  float2 d = cubic * srt.material2.x * srt.blur_rect.zw;

  float3 c;
  c.r = texture(srt.blur_tx, clamp(uv + d, srt.blur_clamp.xy, srt.blur_clamp.zw)).r;
  c.g = texture(srt.blur_tx, clamp(uv, srt.blur_clamp.xy, srt.blur_clamp.zw)).g;
  c.b = texture(srt.blur_tx, clamp(uv - d, srt.blur_clamp.xy, srt.blur_clamp.zw)).b;

  /* Saturation. */
  float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
  c = mix(float3(luma), c, srt.material.x);
  /* Contrast */
  c = clamp((c - 0.5f) * srt.material.w + 0.5f, 0.0f, 1.0f);
  /* Brightness. */
  c *= srt.material.y;
  // TODO(Tri): Get rid of it, or replace with sth better
  // /* Cheap dither noise to hide banding in heavy blurs. */
  // float n = fract(sin(dot(frag_coord.xy, float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f;
  /* Bayer Interleaved gradient noise. */
  float n = fract(52.9829189f *
            fract(dot(frag_co.xy, float2(0.06711056f, 0.00583715f)))) - 0.5f;
  c += n * srt.material.z;

  frag_out.color = float4(c * m, m);
}

} // namespace builtin::backdrop_composite

PipelineGraphic gpu_shader_2D_backdrop_composite(builtin::backdrop_composite::main_vert,
                                                 builtin::backdrop_composite::main_frag);