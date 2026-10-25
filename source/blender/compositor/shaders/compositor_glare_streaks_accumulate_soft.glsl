/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/compositor_glare_infos.hh"

COMPUTE_SHADER_CREATE_INFO(compositor_glare_streaks_accumulate_soft)

#include "gpu_shader_compositor_texture_utilities.glsl"

void main()
{
  int2 texel = int2(gl_GlobalInvocationID.xy);
  float2 size = float2(texture_size(streak_tx));
  float2 coordinates = (float2(texel) + 0.5f) / size;
  float2 step = perpendicular / size;

  /* The normalized symmetric Gaussian stores only its non-negative half. */
  float4 softened_streak = texture_load(streak_tx, texel) * texture_load(weights_tx, int2(0)).x;
  int weights_count = texture_size(weights_tx).x;
  for (int i = 1; i < weights_count; i++) {
    float2 offset = step * float(i);
    float4 positive = texture(streak_tx, coordinates + offset);
    float4 negative = texture(streak_tx, coordinates - offset);
    softened_streak += (positive + negative) * texture_load(weights_tx, int2(i, 0)).x;
  }

  float4 current = imageLoad(accumulated_streaks_img, texel);
  float4 combined = current + softened_streak * attenuation_factor;
  imageStore(accumulated_streaks_img, texel, float4(combined.rgb, 1.0f));
}
