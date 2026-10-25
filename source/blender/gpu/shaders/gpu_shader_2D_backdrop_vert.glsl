/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/gpu_shader_2D_backdrop_blur_infos.hh"
VERTEX_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_blur)

void main()
{
  float2 co, uv;
  if (gl_VertexID == 0)      { co = rect_geom.xw; uv = float2(0, 1); }
  else if (gl_VertexID == 1) { co = rect_geom.xy; uv = float2(0, 0); }
  else if (gl_VertexID == 2) { co = rect_geom.zw; uv = float2(1, 1); }
  else                       { co = rect_geom.zy; uv = float2(1, 0); }
  gl_Position = ModelViewProjectionMatrix * float4(co, 0.0f, 1.0f);
  texCoord_interp = uv;
}