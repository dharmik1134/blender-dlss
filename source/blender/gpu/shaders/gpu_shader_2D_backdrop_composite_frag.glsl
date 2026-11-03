/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/gpu_shader_2D_backdrop_blur_infos.hh"
FRAGMENT_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_composite)

float panel_mask(float2 t, float a)
{
  if (mask_info.y > 0.5f) {
    /* Rounded-rect coverage of the panel for *floating regions*, so the soft shadow
     * around it (which is also stored in the region alpha) never gets touched. */
    float2 offset_from_center = gl_FragCoord.xy - mask_rect.xy;
    float2 half_size = mask_rect.zw;
    float corner_radius = mask_info.x;

    /* Per-corner enable flags: x bottom-left, y bottom-right, z top-right, w top-left. */
    bool is_left = offset_from_center.x < 0.0f;
    bool is_bottom = offset_from_center.y < 0.0f;
    float corner_enabled = is_left ? (is_bottom ? mask_corners.x : mask_corners.w) :
                                     (is_bottom ? mask_corners.y : mask_corners.z);
    float active_radius = corner_radius * corner_enabled;

    /* Signed distance to a rounded box (negative inside). */
    float2 corner_offset = abs(offset_from_center) - (half_size - active_radius);
    float distance_to_edge = length(max(corner_offset, 0.0f)) +
                             min(max(corner_offset.x, corner_offset.y), 0.0f) - active_radius;
    /* Half-pixel anti-aliasing. */
    return clamp(0.5f - distance_to_edge, 0.0f, 1.0f);
  }
  /* TODO(Tri): TEMP HACK, only used for *overlapping regions* (sidebars, toolbars).
   * The region alpha holds both the panel and its drop shadow, and we can't tell
   * them apart. We treat everything above the shadow's maximum alpha (menu_shadow_fac) as "panel". 
   * As a result panels with alpha below ~25% are not blurred at all. */

  /* TODO(Tri): pass each panel's rect + radius (from Block) and use the
   * rounded-rect mask above, as already done for floating regions. */
  return smoothstep(material2.y, material2.y + 0.1f, a);
}

void main()
{
  /* texCoord_interp runs over rect_icon, like the stock region blend. */
  float2 t = (texCoord_interp - rect_icon.xy) / (rect_icon.zw - rect_icon.xy);
  float a = texture(region_tx, texCoord_interp).a;
  float m = panel_mask(t, a);

  float2 uv = blur_rect.xy + t * blur_rect.zw;
  /* Dispersion, scales from the center. */
  float2 distFromCenter = t - 0.5f;
  // float2 d = distFromCenter * material2.x * blur_rect.zw;
  float2 cubic = distFromCenter * distFromCenter * distFromCenter;
  float2 d = cubic * material2.x * blur_rect.zw;

  float3 c;
  c.r = texture(blur_tx, clamp(uv + d, blur_clamp.xy, blur_clamp.zw)).r;
  c.g = texture(blur_tx, clamp(uv, blur_clamp.xy, blur_clamp.zw)).g;
  c.b = texture(blur_tx, clamp(uv - d, blur_clamp.xy, blur_clamp.zw)).b;

  /* Saturation. */
  float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
  c = mix(float3(luma), c, material.x);
  /* Contrast */
  c = clamp((c - 0.5f) * material.w + 0.5f, 0.0f, 1.0f);
  /* Brightness. */
  c *= material.y;
  // TODO(Tri): Get rid of it, or replace with sth better
  // /* Cheap dither noise to hide banding in heavy blurs. */
  // float n = fract(sin(dot(gl_FragCoord.xy, float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f;
  /* Bayer Interleaved gradient noise. */
  float n = fract(52.9829189f * fract(dot(gl_FragCoord.xy, float2(0.06711056f, 0.00583715f)))) - 0.5f;
  c += n * material.z;

  fragColor = float4(c * m, m);
}