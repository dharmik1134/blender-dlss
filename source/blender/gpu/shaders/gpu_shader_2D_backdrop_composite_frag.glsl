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
  float3 blur = texture(blur_tx, blur_rect.xy + t * blur_rect.zw).rgb;
  fragColor = float4(blur * m, m); /* Premultiplied. */
  // TODO(Tri): Temporarily pink tint the results:
  // fragColor = float4(float3(blur.r * 0.3f + 0.7f, blur.g * 0.3f, blur.b * 0.3f) * m, m);
}