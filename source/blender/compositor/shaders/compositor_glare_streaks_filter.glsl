/* SPDX-FileCopyrightText: 2022-2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/compositor_glare_infos.hh"

COMPUTE_SHADER_CREATE_INFO(compositor_glare_streaks_filter)

#include "gpu_shader_compositor_texture_utilities.glsl"

void main()
{
  float b[3] = float_array(0.00025134892697809935f, 0.013325514282309485f, 0.9864231367907125f);
  float beta[3] = float_array(3.419218096908084f, 17.34725732897592f, 89.40032974257707f);
  int N = radius;
  float A = curve_extent;
  float q[3], w[3], qN[3];
  int y = int(gl_GlobalInvocationID.x);
  int2 input_size = texture_size(input_streak_tx);
  if (y >= input_size.y) {
    return;
  }
  if (A == 0.0f) {
    float3 S = float3(0.0f);
    float3 linear_value = float3(0.0f);

    for (int x = 0; x < input_size.x; x++) {
      int2 texel = int2(x, y);

      float3 incoming = texture_load(input_streak_tx, texel).rgb;
      float3 outgoing = texture_load(input_streak_tx, int2(x - N, y), float4(0.0f)).rgb;

      linear_value += incoming - S / float(N);
      S += incoming - outgoing;

      imageStore(output_streak_img, texel, float4(linear_value, 1.0f));
    }

    return;
  }
  for (int i = 0; i < 3; i++) {
    q[i] = exp(-beta[i] * A / N);
    qN[i] = pow(q[i], float(N));
  }
  float K = 0.0f;
  for (int i = 0; i < 3; i++) {
    K += b[i] * (1.0f - qN[i]);
  }
  for (int i = 0; i < 3; i++) {
    w[i] = b[i] / K;
  }
  float3 E[3];
  for (int j = 0; j < 3; j++) {
    E[j] = float3(0.0f);
  }
  float3 S = float3(0.0f);
  for (int x = 0; x < input_size.x; x++) {
    int2 texel = int2(x, y);
    float3 incoming = texture_load(input_streak_tx, texel).rgb;
    float3 outgoing = texture_load(input_streak_tx, int2(x - N, y), float4(0.0f)).rgb;
    for (int j = 0; j < 3; j++) {
      E[j] = q[j] * E[j] + incoming - qN[j] * outgoing;
    }

    S += incoming - outgoing;

    float3 value = float3(0.0f);
    for (int j = 0; j < 3; j++) {
      value += w[j] * (E[j] - qN[j] * S);
    }

    imageStore(output_streak_img, texel, float4(value, 1.0f));
  }
}
