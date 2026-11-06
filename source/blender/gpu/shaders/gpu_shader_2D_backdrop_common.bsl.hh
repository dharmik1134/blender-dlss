/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_compat.hh"

namespace builtin::backdrop {

struct VertOut {
  [[smooth]] float2 texCoord_interp;
};

/* Full-screen-style quad from a triangle strip, no vertex buffer: the corner is chosen by vertex
 * id. `rect_geom` is (xmin, ymin, xmax, ymax) in the pixel space of the bound projection.
 * Corner order: top-left, bottom-left, top-right, bottom-right; `uv` is the matching texture
 * coordinate (v up). */
inline void quad_corner(const float4 rect_geom, const int vertex_id, float2 &co, float2 &uv)
{
  if (vertex_id == 0) {
    co = rect_geom.xw; /* Top-left. */
    uv = float2(0, 1);
  }
  else if (vertex_id == 1) {
    co = rect_geom.xy; /* Bottom-left. */
    uv = float2(0, 0);
  }
  else if (vertex_id == 2) {
    co = rect_geom.zw; /* Top-right. */
    uv = float2(1, 1);
  }
  else {
    co = rect_geom.zy; /* Bottom-right. */
    uv = float2(1, 0);
  }
}

}  // namespace builtin::backdrop