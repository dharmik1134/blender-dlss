/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_2D_backdrop_common.bsl.hh"
#include "gpu_shader_compat.hh"

namespace builtin::kawase {

struct Resource {
  [[push_constant]] float4x4 ModelViewProjectionMatrix;
  [[push_constant]] float4 rect_geom;
  [[push_constant]] float4 src_rect;
  [[push_constant]] float4 clamp_rect;
  [[push_constant]] float2 halfpixel;
  [[push_constant]] float offset;
  [[push_constant]] int mode;
  [[sampler(0)]]    sampler2D image;
};

struct FragOut {
  [[frag_color(0)]] float4 color;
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

/* dual Kawase */

float4 tap(const Resource &srt, float2 uv)
{
  // return texture(image, clamp(uv, srt.clamp_rect.xy, srt.clamp_rect.zw));
  return texture(srt.image, clamp(uv, srt.clamp_rect.xy, srt.clamp_rect.zw));
}

[[fragment]] void main_frag([[resource_table]] const Resource &srt,
                            [[in]] const backdrop::VertOut &v_out,
                            [[out]] FragOut &frag_out)
{
  float2 uv = srt.src_rect.xy + v_out.texCoord_interp * srt.src_rect.zw;
  float2 hp = srt.halfpixel * srt.offset;
  float4 sum;

  if (srt.mode == 0) { /* Downsample, 5 taps. */
    sum  = tap(srt, uv) * 4.0f;
    sum += tap(srt, uv - hp);
    sum += tap(srt, uv + hp);
    sum += tap(srt, uv + float2(hp.x, -hp.y));
    sum += tap(srt, uv - float2(hp.x, -hp.y));
    sum /= 8.0f;
  }
  else { /* Upsample, 8 taps. */
    sum  = tap(srt, uv + float2(-hp.x * 2.0f, 0.0f));
    sum += tap(srt, uv + float2(hp.x * 2.0f, 0.0f));
    sum += tap(srt, uv + float2(0.0f, hp.y * 2.0f));
    sum += tap(srt, uv + float2(0.0f, -hp.y * 2.0f));
    sum += tap(srt, uv + float2(-hp.x, hp.y)) * 2.0f;
    sum += tap(srt, uv + float2(hp.x, hp.y)) * 2.0f;
    sum += tap(srt, uv + float2(hp.x, -hp.y)) * 2.0f;
    sum += tap(srt, uv + float2(-hp.x, -hp.y)) * 2.0f;
    sum /= 12.0f;
  }

  frag_out.color = sum;
}

} // namespace builtin::kawase

PipelineGraphic gpu_shader_2D_backdrop_blur(builtin::kawase::main_vert, builtin::kawase::main_frag);