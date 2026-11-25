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
 * id. `rect_geom` is (xmin, ymin, xmax, ymax) in the pixel space of the bound projection. */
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

/* 2D Rotation. */
float2 rotate2D(float2 v, float angle)
{
  float c = cos(angle);
  float s = sin(angle);
  return float2(c * v.x - s * v.y, s * v.x + c * v.y);
}

/* Saturation, contrast, brightness and bloom on a blurred backdrop sample.
 * material: x saturation, y brightness, z bloom amount, w contrast factor. */
inline float3 grade(float3 c, const float4 material)
{
  float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
  c = mix(float3(luma), c, material.x);
  c = clamp((c - 0.5f) * material.w + 0.5f, 0.0f, 1.0f);
  c *= material.y;

  /* Bloom: bright areas of the backdrop glow a little more (soft-thresholded luminance). */
  float l = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
  float bloom = smoothstep(0.55f, 1.0f, l);
  return c + c * bloom * material.z;
}

}  // namespace builtin::backdrop