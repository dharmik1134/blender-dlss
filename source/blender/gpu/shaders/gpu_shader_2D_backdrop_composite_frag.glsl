/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/gpu_shader_2D_backdrop_blur_infos.hh"
FRAGMENT_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_composite)

void main()
{
  /* texCoord_interp runs over rect_icon, like the stock region blend. */
  float2 t = (texCoord_interp - rect_icon.xy) / (rect_icon.zw - rect_icon.xy);
  float4 region = texture(region_tx, texCoord_interp);
  float m = clamp(region.a * 16.0f, 0.0f, 1.0f);
  float3 c = texture(blur_tx, blur_rect.xy + t * blur_rect.zw).rgb;

  /* Saturation. */
  float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
  c = mix(float3(luma), c, material.x);
  /* Brightness. */
  c *= material.y;
  /* Noise. */
  float n = fract(sin(dot(gl_FragCoord.xy, float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f;
  c += n * material.z;
  fragColor = float4(c * m, m);
}