/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/gpu_shader_2D_backdrop_blur_infos.hh"
FRAGMENT_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_blur)

/* dual Kawase */

float4 tap(float2 uv)
{
  return texture(image, clamp(uv, clamp_rect.xy, clamp_rect.zw));
}

void main()
{
  float2 uv = src_rect.xy + texCoord_interp * src_rect.zw;
  float2 hp = halfpixel * offset;
  float4 sum;
  if (mode == 0) { /* Downsample, 5 taps. */
    sum = tap(uv) * 4.0f;
    sum += tap(uv - hp);
    sum += tap(uv + hp);
    sum += tap(uv + float2(hp.x, -hp.y));
    sum += tap(uv - float2(hp.x, -hp.y));
    sum /= 8.0f;
  }
  else { /* Upsample, 8 taps. */
    sum = tap(uv + float2(-hp.x * 2.0f, 0.0f));
    sum += tap(uv + float2(hp.x * 2.0f, 0.0f));
    sum += tap(uv + float2(0.0f, hp.y * 2.0f));
    sum += tap(uv + float2(0.0f, -hp.y * 2.0f));
    sum += tap(uv + float2(-hp.x, hp.y)) * 2.0f;
    sum += tap(uv + float2(hp.x, hp.y)) * 2.0f;
    sum += tap(uv + float2(hp.x, -hp.y)) * 2.0f;
    sum += tap(uv + float2(-hp.x, -hp.y)) * 2.0f;
    sum /= 12.0f;
  }
  fragColor = sum;
}