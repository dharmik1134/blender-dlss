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
    float2 p = t * mask_info.zw;
    float2 q = abs(p - mask_rect.xy) - (mask_rect.zw - mask_info.x);
    float d = length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - mask_info.x;
    return clamp(0.5f - d, 0.0f, 1.0f);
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
  float2 d = (t - 0.5f) * material2.x * blur_rect.zw; /* Dispersion, scales from the center. */
  float3 c;
  c.r = texture(blur_tx, clamp(uv + d, blur_clamp.xy, blur_clamp.zw)).r;
  c.g = texture(blur_tx, clamp(uv, blur_clamp.xy, blur_clamp.zw)).g;
  c.b = texture(blur_tx, clamp(uv - d, blur_clamp.xy, blur_clamp.zw)).b;

  /* Saturation. */
  float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
  c = mix(float3(luma), c, material.x);
  /* Brightness. */
  c *= material.y;
  // TODO(Tri): Get rid of it, or replace with sth better
  /* Cheap dither noise to hide banding in heavy blurs. */
  float n = fract(sin(dot(gl_FragCoord.xy, float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f;
  c += n * material.z;
  fragColor = float4(c * m, m);
}