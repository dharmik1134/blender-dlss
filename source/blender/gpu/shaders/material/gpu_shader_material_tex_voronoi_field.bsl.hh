/* SPDX-FileCopyrightText: 2013 Inigo Quilez
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: MIT AND GPL-2.0-or-later */

/* Geometry-field Voronoi shader node functions matching CPU MultiFunction numerical semantics
 * without altering the shared shader node BSL functions used by Shader Nodes and EEVEE. */

#pragma once

#include "gpu_shader_material_voronoi.bsl.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"

bool voronoi_field_is_nan(float x)
{
  return (floatBitsToUint(x) & 0x7fffffffu) > 0x7f800000u;
}

bool voronoi_field_is_inf(float x)
{
  return (floatBitsToUint(x) & 0x7fffffffu) == 0x7f800000u;
}

float voronoi_field_clamp(float x, float lo, float hi)
{
  return voronoi_field_is_nan(x) ? x : clamp(x, lo, hi);
}

/* Matches IEEE 754 `std::pow(base, exponent)` for non-negative `base` (including `0^0 = 1`,
 * `0^neg = +Inf`, `1^any = 1`, `±Inf`, and `NaN`), avoiding undefined GLSL `pow(0, <=0)`. */
float voronoi_field_pow_nonneg(float base, float exponent)
{
  if (exponent == 0.0f || base == 1.0f) {
    return 1.0f;
  }
  if (voronoi_field_is_nan(base) || voronoi_field_is_nan(exponent)) {
    return uintBitsToFloat(0x7fc00000u);
  }
  if (base == 0.0f) {
    return (exponent > 0.0f) ? 0.0f : uintBitsToFloat(0x7f800000u);
  }
  if (voronoi_field_is_inf(exponent)) {
    if (exponent > 0.0f) {
      return (base > 1.0f) ? uintBitsToFloat(0x7f800000u) : 0.0f;
    }
    return (base > 1.0f) ? 0.0f : uintBitsToFloat(0x7f800000u);
  }
  if (voronoi_field_is_inf(base)) {
    return (exponent > 0.0f) ? uintBitsToFloat(0x7f800000u) : 0.0f;
  }
  return pow(base, exponent);
}

float voronoi_field_minkowski_finalize(float sum, float exponent)
{
  if (voronoi_field_is_nan(sum) || voronoi_field_is_nan(exponent)) {
    return uintBitsToFloat(0x7fc00000u);
  }
  if (exponent == 0.0f) {
    if (sum == 1.0f) {
      return 1.0f;
    }
    const bool neg_zero = (floatBitsToUint(exponent) & 0x80000000u) != 0u;
    if (neg_zero) {
      return (sum > 1.0f) ? 0.0f : uintBitsToFloat(0x7f800000u);
    }
    return (sum > 1.0f) ? uintBitsToFloat(0x7f800000u) : 0.0f;
  }
  return voronoi_field_pow_nonneg(sum, 1.0f / exponent);
}

float voronoi_field_max_distance(int dims, int metric, float randomness, float exponent)
{
  float d = 0.5f + 0.5f * randomness;
  if (dims == 1) {
    return d;
  }
  if (metric == SHD_VORONOI_EUCLIDEAN) {
    return d * sqrt(float(dims));
  }
  if (metric == SHD_VORONOI_MANHATTAN) {
    return float(dims) * d;
  }
  if (metric == SHD_VORONOI_CHEBYCHEV) {
    return d;
  }
  if (metric == SHD_VORONOI_MINKOWSKI) {
    float sum = float(dims) * voronoi_field_pow_nonneg(d, exponent);
    return voronoi_field_minkowski_finalize(sum, exponent);
  }
  return 0.0f;
}

VoronoiParams voronoi_field_init_params(int feature,
                                        float metric,
                                        float scale,
                                        float detail,
                                        float roughness,
                                        float lacunarity,
                                        float smoothness,
                                        float exponent,
                                        float randomness,
                                        float normalize)
{
  VoronoiParams params;
  params.feature = feature;
  params.metric = int(metric);
  params.scale = scale;
  /* Preserve CPU behavior for negative and NaN detail while bounding GPU loop iterations. */
  params.detail = voronoi_field_is_nan(detail) ? detail : min(detail, 15.0f);
  /* CPU Voronoi MultiFunctions do not clamp roughness to [0, 1]. */
  params.roughness = roughness;
  params.lacunarity = lacunarity;
  params.smoothness = voronoi_field_clamp(smoothness / 2.0f, 0.0f, 0.5f);
  params.exponent = exponent;
  params.randomness = voronoi_field_clamp(randomness, 0.0f, 1.0f);
  params.max_distance = 0.0f;
  params.normalize = bool(normalize);
  return params;
}

/* **** Distance Functions **** */

float voronoi_field_distance(float2 a, float2 b, VoronoiParams params)
{
  if (params.metric == SHD_VORONOI_EUCLIDEAN) {
    return distance(a, b);
  }
  if (params.metric == SHD_VORONOI_MANHATTAN) {
    return abs(a.x - b.x) + abs(a.y - b.y);
  }
  if (params.metric == SHD_VORONOI_CHEBYCHEV) {
    return max(abs(a.x - b.x), abs(a.y - b.y));
  }
  if (params.metric == SHD_VORONOI_MINKOWSKI) {
    float sum = voronoi_field_pow_nonneg(abs(a.x - b.x), params.exponent) +
                voronoi_field_pow_nonneg(abs(a.y - b.y), params.exponent);
    return voronoi_field_minkowski_finalize(sum, params.exponent);
  }
  return 0.0f;
}

float voronoi_field_distance(float3 a, float3 b, VoronoiParams params)
{
  if (params.metric == SHD_VORONOI_EUCLIDEAN) {
    return distance(a, b);
  }
  if (params.metric == SHD_VORONOI_MANHATTAN) {
    return abs(a.x - b.x) + abs(a.y - b.y) + abs(a.z - b.z);
  }
  if (params.metric == SHD_VORONOI_CHEBYCHEV) {
    return max(abs(a.x - b.x), max(abs(a.y - b.y), abs(a.z - b.z)));
  }
  if (params.metric == SHD_VORONOI_MINKOWSKI) {
    float sum = voronoi_field_pow_nonneg(abs(a.x - b.x), params.exponent) +
                voronoi_field_pow_nonneg(abs(a.y - b.y), params.exponent) +
                voronoi_field_pow_nonneg(abs(a.z - b.z), params.exponent);
    return voronoi_field_minkowski_finalize(sum, params.exponent);
  }
  return 0.0f;
}

float voronoi_field_distance(float4 a, float4 b, VoronoiParams params)
{
  if (params.metric == SHD_VORONOI_EUCLIDEAN) {
    return distance(a, b);
  }
  if (params.metric == SHD_VORONOI_MANHATTAN) {
    return abs(a.x - b.x) + abs(a.y - b.y) + abs(a.z - b.z) + abs(a.w - b.w);
  }
  if (params.metric == SHD_VORONOI_CHEBYCHEV) {
    return max(abs(a.x - b.x), max(abs(a.y - b.y), max(abs(a.z - b.z), abs(a.w - b.w))));
  }
  if (params.metric == SHD_VORONOI_MINKOWSKI) {
    float sum = voronoi_field_pow_nonneg(abs(a.x - b.x), params.exponent) +
                voronoi_field_pow_nonneg(abs(a.y - b.y), params.exponent) +
                voronoi_field_pow_nonneg(abs(a.z - b.z), params.exponent) +
                voronoi_field_pow_nonneg(abs(a.w - b.w), params.exponent);
    return voronoi_field_minkowski_finalize(sum, params.exponent);
  }
  return 0.0f;
}

float voronoi_field_distance_bound(float2 a, float2 b, VoronoiParams params)
{
  if (params.metric == SHD_VORONOI_EUCLIDEAN) {
    float2 d = a - b;
    return dot(d, d);
  }
  return voronoi_field_distance(a, b, params);
}

float voronoi_field_distance_bound(float3 a, float3 b, VoronoiParams params)
{
  if (params.metric == SHD_VORONOI_EUCLIDEAN) {
    float3 d = a - b;
    return dot(d, d);
  }
  return voronoi_field_distance(a, b, params);
}

float voronoi_field_distance_bound(float4 a, float4 b, VoronoiParams params)
{
  if (params.metric == SHD_VORONOI_EUCLIDEAN) {
    float4 d = a - b;
    return dot(d, d);
  }
  return voronoi_field_distance(a, b, params);
}

/* **** 2D Voronoi **** */

VoronoiOutput voronoi_field_f1(VoronoiParams params, float2 coord)
{
  float2 cellPosition_f = floor(coord);
  float2 localPosition = coord - cellPosition_f;
  int2 cellPosition = int2(cellPosition_f);

  float minDistance = FLT_MAX;
  int2 targetOffset = int2(0);
  float2 targetPosition = float2(0.0f);
  for (int j = -1; j <= 1; j++) {
    for (int i = -1; i <= 1; i++) {
      int2 cellOffset = int2(i, j);
      float2 pointPosition = float2(cellOffset) +
                             hash_int2_to_vec2(cellPosition + cellOffset) * params.randomness;
      float distanceToPoint = voronoi_field_distance_bound(pointPosition, localPosition, params);
      if (distanceToPoint < minDistance) {
        targetOffset = cellOffset;
        minDistance = distanceToPoint;
        targetPosition = pointPosition;
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = voronoi_field_distance(targetPosition, localPosition, params);
  octave.Color = hash_int2_to_vec3(cellPosition + targetOffset);
  octave.Position = voronoi_position(targetPosition + cellPosition_f);
  return octave;
}

VoronoiOutput voronoi_field_smooth_f1(VoronoiParams params, float2 coord)
{
  float2 cellPosition_f = floor(coord);
  float2 localPosition = coord - cellPosition_f;
  int2 cellPosition = int2(cellPosition_f);

  float smoothDistance = 0.0f;
  float3 smoothColor = float3(0.0f);
  float2 smoothPosition = float2(0.0f);
  float h = -1.0f;
  for (int j = -2; j <= 2; j++) {
    for (int i = -2; i <= 2; i++) {
      int2 cellOffset = int2(i, j);
      float2 pointPosition = float2(cellOffset) +
                             hash_int2_to_vec2(cellPosition + cellOffset) * params.randomness;
      float distanceToPoint = voronoi_field_distance(pointPosition, localPosition, params);
      h = h == -1.0f ?
              1.0f :
              smoothstep(0.0f,
                         1.0f,
                         0.5f + 0.5f * (smoothDistance - distanceToPoint) / params.smoothness);
      float correctionFactor = params.smoothness * h * (1.0f - h);
      smoothDistance = mix(smoothDistance, distanceToPoint, h) - correctionFactor;
      correctionFactor /= 1.0f + 3.0f * params.smoothness;
      float3 cellColor = hash_int2_to_vec3(cellPosition + cellOffset);
      smoothColor = mix(smoothColor, cellColor, h) - correctionFactor;
      smoothPosition = mix(smoothPosition, pointPosition, h) - correctionFactor;
    }
  }

  VoronoiOutput octave;
  octave.Distance = smoothDistance;
  octave.Color = smoothColor;
  octave.Position = voronoi_position(cellPosition_f + smoothPosition);
  return octave;
}

VoronoiOutput voronoi_field_f2(VoronoiParams params, float2 coord)
{
  float2 cellPosition_f = floor(coord);
  float2 localPosition = coord - cellPosition_f;
  int2 cellPosition = int2(cellPosition_f);

  float distanceF1 = FLT_MAX;
  float distanceF2 = FLT_MAX;
  int2 offsetF1 = int2(0);
  float2 positionF1 = float2(0.0f);
  int2 offsetF2 = int2(0);
  float2 positionF2 = float2(0.0f);
  for (int j = -1; j <= 1; j++) {
    for (int i = -1; i <= 1; i++) {
      int2 cellOffset = int2(i, j);
      float2 pointPosition = float2(cellOffset) +
                             hash_int2_to_vec2(cellPosition + cellOffset) * params.randomness;
      float distanceToPoint = voronoi_field_distance(pointPosition, localPosition, params);
      if (distanceToPoint < distanceF1) {
        distanceF2 = distanceF1;
        distanceF1 = distanceToPoint;
        offsetF2 = offsetF1;
        offsetF1 = cellOffset;
        positionF2 = positionF1;
        positionF1 = pointPosition;
      }
      else if (distanceToPoint < distanceF2) {
        distanceF2 = distanceToPoint;
        offsetF2 = cellOffset;
        positionF2 = pointPosition;
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = distanceF2;
  octave.Color = hash_int2_to_vec3(cellPosition + offsetF2);
  octave.Position = voronoi_position(positionF2 + cellPosition_f);
  return octave;
}

/* **** 3D Voronoi **** */

VoronoiOutput voronoi_field_f1(VoronoiParams params, float3 coord)
{
  float3 cellPosition_f = floor(coord);
  float3 localPosition = coord - cellPosition_f;
  int3 cellPosition = int3(cellPosition_f);

  float minDistance = FLT_MAX;
  int3 targetOffset = int3(0);
  float3 targetPosition = float3(0.0f);
  for (int k = -1; k <= 1; k++) {
    for (int j = -1; j <= 1; j++) {
      for (int i = -1; i <= 1; i++) {
        int3 cellOffset = int3(i, j, k);
        float3 pointPosition = float3(cellOffset) +
                               hash_int3_to_vec3(cellPosition + cellOffset) * params.randomness;
        float distanceToPoint = voronoi_field_distance_bound(pointPosition, localPosition, params);
        if (distanceToPoint < minDistance) {
          targetOffset = cellOffset;
          minDistance = distanceToPoint;
          targetPosition = pointPosition;
        }
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = voronoi_field_distance(targetPosition, localPosition, params);
  octave.Color = hash_int3_to_vec3(cellPosition + targetOffset);
  octave.Position = voronoi_position(targetPosition + cellPosition_f);
  return octave;
}

VoronoiOutput voronoi_field_smooth_f1(VoronoiParams params, float3 coord)
{
  float3 cellPosition_f = floor(coord);
  float3 localPosition = coord - cellPosition_f;
  int3 cellPosition = int3(cellPosition_f);

  float smoothDistance = 0.0f;
  float3 smoothColor = float3(0.0f);
  float3 smoothPosition = float3(0.0f);
  float h = -1.0f;
  for (int k = -2; k <= 2; k++) {
    for (int j = -2; j <= 2; j++) {
      for (int i = -2; i <= 2; i++) {
        int3 cellOffset = int3(i, j, k);
        float3 pointPosition = float3(cellOffset) +
                               hash_int3_to_vec3(cellPosition + cellOffset) * params.randomness;
        float distanceToPoint = voronoi_field_distance(pointPosition, localPosition, params);
        h = h == -1.0f ?
                1.0f :
                smoothstep(0.0f,
                           1.0f,
                           0.5f + 0.5f * (smoothDistance - distanceToPoint) / params.smoothness);
        float correctionFactor = params.smoothness * h * (1.0f - h);
        smoothDistance = mix(smoothDistance, distanceToPoint, h) - correctionFactor;
        correctionFactor /= 1.0f + 3.0f * params.smoothness;
        float3 cellColor = hash_int3_to_vec3(cellPosition + cellOffset);
        smoothColor = mix(smoothColor, cellColor, h) - correctionFactor;
        smoothPosition = mix(smoothPosition, pointPosition, h) - correctionFactor;
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = smoothDistance;
  octave.Color = smoothColor;
  octave.Position = voronoi_position(cellPosition_f + smoothPosition);
  return octave;
}

VoronoiOutput voronoi_field_f2(VoronoiParams params, float3 coord)
{
  float3 cellPosition_f = floor(coord);
  float3 localPosition = coord - cellPosition_f;
  int3 cellPosition = int3(cellPosition_f);

  float distanceF1 = FLT_MAX;
  float distanceF2 = FLT_MAX;
  int3 offsetF1 = int3(0);
  float3 positionF1 = float3(0.0f);
  int3 offsetF2 = int3(0);
  float3 positionF2 = float3(0.0f);
  for (int k = -1; k <= 1; k++) {
    for (int j = -1; j <= 1; j++) {
      for (int i = -1; i <= 1; i++) {
        int3 cellOffset = int3(i, j, k);
        float3 pointPosition = float3(cellOffset) +
                               hash_int3_to_vec3(cellPosition + cellOffset) * params.randomness;
        float distanceToPoint = voronoi_field_distance(pointPosition, localPosition, params);
        if (distanceToPoint < distanceF1) {
          distanceF2 = distanceF1;
          distanceF1 = distanceToPoint;
          offsetF2 = offsetF1;
          offsetF1 = cellOffset;
          positionF2 = positionF1;
          positionF1 = pointPosition;
        }
        else if (distanceToPoint < distanceF2) {
          distanceF2 = distanceToPoint;
          offsetF2 = cellOffset;
          positionF2 = pointPosition;
        }
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = distanceF2;
  octave.Color = hash_int3_to_vec3(cellPosition + offsetF2);
  octave.Position = voronoi_position(positionF2 + cellPosition_f);
  return octave;
}

/* **** 4D Voronoi **** */

VoronoiOutput voronoi_field_f1(VoronoiParams params, float4 coord)
{
  float4 cellPosition_f = floor(coord);
  float4 localPosition = coord - cellPosition_f;
  int4 cellPosition = int4(cellPosition_f);

  float minDistance = FLT_MAX;
  int4 targetOffset = int4(0);
  float4 targetPosition = float4(0.0f);
  for (int u = -1; u <= 1; u++) {
    for (int k = -1; k <= 1; k++) {
      for (int j = -1; j <= 1; j++) {
        for (int i = -1; i <= 1; i++) {
          int4 cellOffset = int4(i, j, k, u);
          float4 pointPosition = float4(cellOffset) +
                                 hash_int4_to_vec4(cellPosition + cellOffset) * params.randomness;
          float distanceToPoint = voronoi_field_distance_bound(
              pointPosition, localPosition, params);
          if (distanceToPoint < minDistance) {
            targetOffset = cellOffset;
            minDistance = distanceToPoint;
            targetPosition = pointPosition;
          }
        }
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = voronoi_field_distance(targetPosition, localPosition, params);
  octave.Color = hash_int4_to_vec3(cellPosition + targetOffset);
  octave.Position = voronoi_position(targetPosition + cellPosition_f);
  return octave;
}

VoronoiOutput voronoi_field_smooth_f1(VoronoiParams params, float4 coord)
{
  float4 cellPosition_f = floor(coord);
  float4 localPosition = coord - cellPosition_f;
  int4 cellPosition = int4(cellPosition_f);

  float smoothDistance = 0.0f;
  float3 smoothColor = float3(0.0f);
  float4 smoothPosition = float4(0.0f);
  float h = -1.0f;
  for (int u = -2; u <= 2; u++) {
    for (int k = -2; k <= 2; k++) {
      for (int j = -2; j <= 2; j++) {
        for (int i = -2; i <= 2; i++) {
          int4 cellOffset = int4(i, j, k, u);
          float4 pointPosition = float4(cellOffset) +
                                 hash_int4_to_vec4(cellPosition + cellOffset) * params.randomness;
          float distanceToPoint = voronoi_field_distance(pointPosition, localPosition, params);
          h = h == -1.0f ?
                  1.0f :
                  smoothstep(0.0f,
                             1.0f,
                             0.5f + 0.5f * (smoothDistance - distanceToPoint) / params.smoothness);
          float correctionFactor = params.smoothness * h * (1.0f - h);
          smoothDistance = mix(smoothDistance, distanceToPoint, h) - correctionFactor;
          correctionFactor /= 1.0f + 3.0f * params.smoothness;
          float3 cellColor = hash_int4_to_vec3(cellPosition + cellOffset);
          smoothColor = mix(smoothColor, cellColor, h) - correctionFactor;
          smoothPosition = mix(smoothPosition, pointPosition, h) - correctionFactor;
        }
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = smoothDistance;
  octave.Color = smoothColor;
  octave.Position = voronoi_position(cellPosition_f + smoothPosition);
  return octave;
}

VoronoiOutput voronoi_field_f2(VoronoiParams params, float4 coord)
{
  float4 cellPosition_f = floor(coord);
  float4 localPosition = coord - cellPosition_f;
  int4 cellPosition = int4(cellPosition_f);

  float distanceF1 = FLT_MAX;
  float distanceF2 = FLT_MAX;
  int4 offsetF1 = int4(0);
  float4 positionF1 = float4(0.0f);
  int4 offsetF2 = int4(0);
  float4 positionF2 = float4(0.0f);
  for (int u = -1; u <= 1; u++) {
    for (int k = -1; k <= 1; k++) {
      for (int j = -1; j <= 1; j++) {
        for (int i = -1; i <= 1; i++) {
          int4 cellOffset = int4(i, j, k, u);
          float4 pointPosition = float4(cellOffset) +
                                 hash_int4_to_vec4(cellPosition + cellOffset) * params.randomness;
          float distanceToPoint = voronoi_field_distance(pointPosition, localPosition, params);
          if (distanceToPoint < distanceF1) {
            distanceF2 = distanceF1;
            distanceF1 = distanceToPoint;
            offsetF2 = offsetF1;
            offsetF1 = cellOffset;
            positionF2 = positionF1;
            positionF1 = pointPosition;
          }
          else if (distanceToPoint < distanceF2) {
            distanceF2 = distanceToPoint;
            offsetF2 = cellOffset;
            positionF2 = pointPosition;
          }
        }
      }
    }
  }

  VoronoiOutput octave;
  octave.Distance = distanceF2;
  octave.Color = hash_int4_to_vec3(cellPosition + offsetF2);
  octave.Position = voronoi_position(positionF2 + cellPosition_f);
  return octave;
}

/* **** Fractal Voronoi **** */

template<typename T>
float voronoi_field_fractal_distance_to_edge(VoronoiParams params, T coord)
{
  float amplitude = 1.0f;
  float max_amplitude = params.max_distance;
  float scale = 1.0f;
  float distance = 8.0f;

  bool zero_input = params.detail == 0.0f || params.roughness == 0.0f;

  for (int i = 0; float(i) <= ceil(params.detail); ++i) {
    float octave_distance = voronoi_distance_to_edge(params, coord * scale);

    if (zero_input) {
      distance = octave_distance;
      break;
    }
    if (float(i) <= params.detail) {
      max_amplitude = mix(max_amplitude, params.max_distance / scale, amplitude);
      distance = mix(distance, min(distance, octave_distance / scale), amplitude);
      scale *= params.lacunarity;
      amplitude *= params.roughness;
    }
    else {
      float remainder = params.detail - floor(params.detail);
      if (remainder != 0.0f) {
        float lerp_amplitude = mix(max_amplitude, params.max_distance / scale, amplitude);
        max_amplitude = mix(max_amplitude, lerp_amplitude, remainder);
        float lerp_distance = mix(distance, min(distance, octave_distance / scale), amplitude);
        distance = mix(distance, min(distance, lerp_distance), remainder);
      }
    }
  }

  if (params.normalize) {
    distance /= max_amplitude;
  }

  return distance;
}

VoronoiOutput voronoi_field_octave(VoronoiParams params, float coord)
{
  if (params.feature == SHD_VORONOI_F2) {
    return voronoi_f2(params, coord);
  }
  if (params.feature == SHD_VORONOI_SMOOTH_F1 && params.smoothness != 0.0f) {
    return voronoi_smooth_f1(params, coord);
  }
  return voronoi_f1(params, coord);
}

VoronoiOutput voronoi_field_octave(VoronoiParams params, float2 coord)
{
  if (params.feature == SHD_VORONOI_F2) {
    return voronoi_field_f2(params, coord);
  }
  if (params.feature == SHD_VORONOI_SMOOTH_F1 && params.smoothness != 0.0f) {
    return voronoi_field_smooth_f1(params, coord);
  }
  return voronoi_field_f1(params, coord);
}

VoronoiOutput voronoi_field_octave(VoronoiParams params, float3 coord)
{
  if (params.feature == SHD_VORONOI_F2) {
    return voronoi_field_f2(params, coord);
  }
  if (params.feature == SHD_VORONOI_SMOOTH_F1 && params.smoothness != 0.0f) {
    return voronoi_field_smooth_f1(params, coord);
  }
  return voronoi_field_f1(params, coord);
}

VoronoiOutput voronoi_field_octave(VoronoiParams params, float4 coord)
{
  if (params.feature == SHD_VORONOI_F2) {
    return voronoi_field_f2(params, coord);
  }
  if (params.feature == SHD_VORONOI_SMOOTH_F1 && params.smoothness != 0.0f) {
    return voronoi_field_smooth_f1(params, coord);
  }
  return voronoi_field_f1(params, coord);
}

template<typename T>
VoronoiOutput voronoi_field_fractal_x_fx(VoronoiParams params, T coord, int dims)
{
  float amplitude = 1.0f;
  float max_amplitude = 0.0f;
  float scale = 1.0f;

  VoronoiOutput Output;
  Output.Distance = 0.0f;
  Output.Color = float3(0.0f, 0.0f, 0.0f);
  Output.Position = float4(0.0f, 0.0f, 0.0f, 0.0f);
  bool zero_input = params.detail == 0.0f || params.roughness == 0.0f;

  for (int i = 0; float(i) <= ceil(params.detail); ++i) {
    VoronoiOutput octave = voronoi_field_octave(params, coord * scale);

    if (zero_input) {
      max_amplitude = 1.0f;
      Output = octave;
      break;
    }
    if (float(i) <= params.detail) {
      max_amplitude += amplitude;
      Output.Distance += octave.Distance * amplitude;
      Output.Color += octave.Color * amplitude;
      Output.Position = mix(Output.Position, octave.Position / scale, amplitude);
      scale *= params.lacunarity;
      amplitude *= params.roughness;
    }
    else {
      float remainder = params.detail - floor(params.detail);
      if (remainder != 0.0f) {
        max_amplitude = mix(max_amplitude, max_amplitude + amplitude, remainder);
        Output.Distance = mix(
            Output.Distance, Output.Distance + octave.Distance * amplitude, remainder);
        Output.Color = mix(Output.Color, Output.Color + octave.Color * amplitude, remainder);
        Output.Position = mix(
            Output.Position, mix(Output.Position, octave.Position / scale, amplitude), remainder);
      }
    }
  }

  if (params.normalize) {
    /* Handle Minkowski +0 exponent explicitly before multiplying by `max_amplitude` so drivers
     * without strict IEEE Inf propagation (e.g. NVIDIA Vulkan fast-math) preserve `Inf/Inf = NaN`
     * and `finite/Inf = 0`. */
    if (dims > 1 && params.metric == SHD_VORONOI_MINKOWSKI && params.exponent == 0.0f &&
        (floatBitsToUint(params.exponent) & 0x80000000u) == 0u)
    {
      if (voronoi_field_is_nan(params.randomness) || max_amplitude == 0.0f ||
          voronoi_field_is_nan(max_amplitude) || !(abs(Output.Distance) <= FLT_MAX))
      {
        Output.Distance = uintBitsToFloat(0x7fc00000u);
      }
      else {
        Output.Distance = 0.0f;
      }
    }
    else {
      float max_dist = voronoi_field_max_distance(
                           dims, params.metric, params.randomness, params.exponent) *
                       ((params.feature == SHD_VORONOI_F2) ? 2.0f : 1.0f);
      float denom = max_amplitude * max_dist;
      if (voronoi_field_is_inf(denom)) {
        if (voronoi_field_is_inf(Output.Distance)) {
          Output.Distance = uintBitsToFloat(0x7fc00000u);
        }
        else if (!voronoi_field_is_nan(Output.Distance)) {
          Output.Distance = 0.0f;
        }
      }
      else if (Output.Distance == 0.0f && denom == 0.0f) {
        Output.Distance = uintBitsToFloat(0x7fc00000u);
      }
      else {
        Output.Distance /= denom;
      }
    }
    Output.Color /= max_amplitude;
  }

  Output.Position = safe_divide(Output.Position, params.scale);

  return Output;
}

template float voronoi_field_fractal_distance_to_edge<float>(VoronoiParams params, float coord);
template float voronoi_field_fractal_distance_to_edge<float2>(VoronoiParams params, float2 coord);
template float voronoi_field_fractal_distance_to_edge<float3>(VoronoiParams params, float3 coord);
template float voronoi_field_fractal_distance_to_edge<float4>(VoronoiParams params, float4 coord);

template VoronoiOutput voronoi_field_fractal_x_fx<float>(VoronoiParams params,
                                                         float coord,
                                                         int dims);
template VoronoiOutput voronoi_field_fractal_x_fx<float2>(VoronoiParams params,
                                                          float2 coord,
                                                          int dims);
template VoronoiOutput voronoi_field_fractal_x_fx<float3>(VoronoiParams params,
                                                          float3 coord,
                                                          int dims);
template VoronoiOutput voronoi_field_fractal_x_fx<float4>(VoronoiParams params,
                                                          float4 coord,
                                                          int dims);

/* **** 1D Voronoi Field Nodes **** */

[[node]]
void node_tex_voronoi_field_f1_1d(float3 /*coord*/,
                                  float w,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 & /*outPosition*/,
                                  float &outW,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  params.max_distance = 0.5f + 0.5f * params.randomness;
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, w, 1);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outW = Output.Position.w;
}

[[node]]
void node_tex_voronoi_field_smooth_f1_1d(float3 /*coord*/,
                                         float w,
                                         float scale,
                                         float detail,
                                         float roughness,
                                         float lacunarity,
                                         float smoothness,
                                         float exponent,
                                         float randomness,
                                         float metric,
                                         float normalize,
                                         float &outDistance,
                                         float4 &outColor,
                                         float3 & /*outPosition*/,
                                         float &outW,
                                         float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_SMOOTH_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  params.max_distance = 0.5f + 0.5f * params.randomness;
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, w, 1);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outW = Output.Position.w;
}

[[node]]
void node_tex_voronoi_field_f2_1d(float3 /*coord*/,
                                  float w,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 & /*outPosition*/,
                                  float &outW,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F2,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  params.max_distance = (0.5f + 0.5f * params.randomness) * 2.0f;
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, w, 1);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outW = Output.Position.w;
}

[[node]]
void node_tex_voronoi_field_distance_to_edge_1d(float3 /*coord*/,
                                                float w,
                                                float scale,
                                                float detail,
                                                float roughness,
                                                float lacunarity,
                                                float smoothness,
                                                float exponent,
                                                float randomness,
                                                float metric,
                                                float normalize,
                                                float &outDistance,
                                                float4 & /*outColor*/,
                                                float3 & /*outPosition*/,
                                                float & /*outW*/,
                                                float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_DISTANCE_TO_EDGE,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  params.max_distance = 0.5f + 0.5f * params.randomness;
  outDistance = voronoi_field_fractal_distance_to_edge(params, w);
}

[[node]]
void node_tex_voronoi_field_n_sphere_radius_1d(float3 /*coord*/,
                                               float w,
                                               float scale,
                                               float detail,
                                               float roughness,
                                               float lacunarity,
                                               float smoothness,
                                               float exponent,
                                               float randomness,
                                               float metric,
                                               float normalize,
                                               float & /*outDistance*/,
                                               float4 & /*outColor*/,
                                               float3 & /*outPosition*/,
                                               float & /*outW*/,
                                               float &outRadius)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_N_SPHERE_RADIUS,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  outRadius = voronoi_n_sphere_radius(params, w);
}

/* **** 2D Voronoi Field Nodes **** */

[[node]]
void node_tex_voronoi_field_f1_2d(float3 coord,
                                  float /*w*/,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 &outPosition,
                                  float & /*outW*/,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
      2, params.metric, params.randomness, params.exponent);
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, coord.xy, 2);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
}

[[node]]
void node_tex_voronoi_field_smooth_f1_2d(float3 coord,
                                         float /*w*/,
                                         float scale,
                                         float detail,
                                         float roughness,
                                         float lacunarity,
                                         float smoothness,
                                         float exponent,
                                         float randomness,
                                         float metric,
                                         float normalize,
                                         float &outDistance,
                                         float4 &outColor,
                                         float3 &outPosition,
                                         float & /*outW*/,
                                         float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_SMOOTH_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
      2, params.metric, params.randomness, params.exponent);
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, coord.xy, 2);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
}

[[node]]
void node_tex_voronoi_field_f2_2d(float3 coord,
                                  float /*w*/,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 &outPosition,
                                  float & /*outW*/,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F2,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
                            2, params.metric, params.randomness, params.exponent) *
                        2.0f;
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, coord.xy, 2);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
}

[[node]]
void node_tex_voronoi_field_distance_to_edge_2d(float3 coord,
                                                float /*w*/,
                                                float scale,
                                                float detail,
                                                float roughness,
                                                float lacunarity,
                                                float smoothness,
                                                float exponent,
                                                float randomness,
                                                float metric,
                                                float normalize,
                                                float &outDistance,
                                                float4 & /*outColor*/,
                                                float3 & /*outPosition*/,
                                                float & /*outW*/,
                                                float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_DISTANCE_TO_EDGE,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = 0.5f + 0.5f * params.randomness;
  outDistance = voronoi_field_fractal_distance_to_edge(params, coord.xy);
}

[[node]]
void node_tex_voronoi_field_n_sphere_radius_2d(float3 coord,
                                               float /*w*/,
                                               float scale,
                                               float detail,
                                               float roughness,
                                               float lacunarity,
                                               float smoothness,
                                               float exponent,
                                               float randomness,
                                               float metric,
                                               float normalize,
                                               float & /*outDistance*/,
                                               float4 & /*outColor*/,
                                               float3 & /*outPosition*/,
                                               float & /*outW*/,
                                               float &outRadius)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_N_SPHERE_RADIUS,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  outRadius = voronoi_n_sphere_radius(params, coord.xy);
}

/* **** 3D Voronoi Field Nodes **** */

[[node]]
void node_tex_voronoi_field_f1_3d(float3 coord,
                                  float /*w*/,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 &outPosition,
                                  float & /*outW*/,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
      3, params.metric, params.randomness, params.exponent);
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, coord, 3);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
}

[[node]]
void node_tex_voronoi_field_smooth_f1_3d(float3 coord,
                                         float /*w*/,
                                         float scale,
                                         float detail,
                                         float roughness,
                                         float lacunarity,
                                         float smoothness,
                                         float exponent,
                                         float randomness,
                                         float metric,
                                         float normalize,
                                         float &outDistance,
                                         float4 &outColor,
                                         float3 &outPosition,
                                         float & /*outW*/,
                                         float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_SMOOTH_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
      3, params.metric, params.randomness, params.exponent);
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, coord, 3);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
}

[[node]]
void node_tex_voronoi_field_f2_3d(float3 coord,
                                  float /*w*/,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 &outPosition,
                                  float & /*outW*/,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F2,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
                            3, params.metric, params.randomness, params.exponent) *
                        2.0f;
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, coord, 3);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
}

[[node]]
void node_tex_voronoi_field_distance_to_edge_3d(float3 coord,
                                                float /*w*/,
                                                float scale,
                                                float detail,
                                                float roughness,
                                                float lacunarity,
                                                float smoothness,
                                                float exponent,
                                                float randomness,
                                                float metric,
                                                float normalize,
                                                float &outDistance,
                                                float4 & /*outColor*/,
                                                float3 & /*outPosition*/,
                                                float & /*outW*/,
                                                float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_DISTANCE_TO_EDGE,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  params.max_distance = 0.5f + 0.5f * params.randomness;
  outDistance = voronoi_field_fractal_distance_to_edge(params, coord);
}

[[node]]
void node_tex_voronoi_field_n_sphere_radius_3d(float3 coord,
                                               float /*w*/,
                                               float scale,
                                               float detail,
                                               float roughness,
                                               float lacunarity,
                                               float smoothness,
                                               float exponent,
                                               float randomness,
                                               float metric,
                                               float normalize,
                                               float & /*outDistance*/,
                                               float4 & /*outColor*/,
                                               float3 & /*outPosition*/,
                                               float & /*outW*/,
                                               float &outRadius)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_N_SPHERE_RADIUS,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  coord *= scale;
  outRadius = voronoi_n_sphere_radius(params, coord);
}

/* **** 4D Voronoi Field Nodes **** */

[[node]]
void node_tex_voronoi_field_f1_4d(float3 coord,
                                  float w,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 &outPosition,
                                  float &outW,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
      4, params.metric, params.randomness, params.exponent);
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, float4(coord, w), 4);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
  outW = Output.Position.w;
}

[[node]]
void node_tex_voronoi_field_smooth_f1_4d(float3 coord,
                                         float w,
                                         float scale,
                                         float detail,
                                         float roughness,
                                         float lacunarity,
                                         float smoothness,
                                         float exponent,
                                         float randomness,
                                         float metric,
                                         float normalize,
                                         float &outDistance,
                                         float4 &outColor,
                                         float3 &outPosition,
                                         float &outW,
                                         float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_SMOOTH_F1,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
      4, params.metric, params.randomness, params.exponent);
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, float4(coord, w), 4);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
  outW = Output.Position.w;
}

[[node]]
void node_tex_voronoi_field_f2_4d(float3 coord,
                                  float w,
                                  float scale,
                                  float detail,
                                  float roughness,
                                  float lacunarity,
                                  float smoothness,
                                  float exponent,
                                  float randomness,
                                  float metric,
                                  float normalize,
                                  float &outDistance,
                                  float4 &outColor,
                                  float3 &outPosition,
                                  float &outW,
                                  float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_F2,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  coord *= scale;
  params.max_distance = voronoi_field_max_distance(
                            4, params.metric, params.randomness, params.exponent) *
                        2.0f;
  VoronoiOutput Output = voronoi_field_fractal_x_fx(params, float4(coord, w), 4);
  outDistance = Output.Distance;
  outColor = float4(Output.Color, 1.0f);
  outPosition = Output.Position.xyz;
  outW = Output.Position.w;
}

[[node]]
void node_tex_voronoi_field_distance_to_edge_4d(float3 coord,
                                                float w,
                                                float scale,
                                                float detail,
                                                float roughness,
                                                float lacunarity,
                                                float smoothness,
                                                float exponent,
                                                float randomness,
                                                float metric,
                                                float normalize,
                                                float &outDistance,
                                                float4 & /*outColor*/,
                                                float3 & /*outPosition*/,
                                                float & /*outW*/,
                                                float & /*outRadius*/)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_DISTANCE_TO_EDGE,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  coord *= scale;
  params.max_distance = 0.5f + 0.5f * params.randomness;
  outDistance = voronoi_field_fractal_distance_to_edge(params, float4(coord, w));
}

[[node]]
void node_tex_voronoi_field_n_sphere_radius_4d(float3 coord,
                                               float w,
                                               float scale,
                                               float detail,
                                               float roughness,
                                               float lacunarity,
                                               float smoothness,
                                               float exponent,
                                               float randomness,
                                               float metric,
                                               float normalize,
                                               float & /*outDistance*/,
                                               float4 & /*outColor*/,
                                               float3 & /*outPosition*/,
                                               float & /*outW*/,
                                               float &outRadius)
{
  VoronoiParams params = voronoi_field_init_params(SHD_VORONOI_N_SPHERE_RADIUS,
                                                   metric,
                                                   scale,
                                                   detail,
                                                   roughness,
                                                   lacunarity,
                                                   smoothness,
                                                   exponent,
                                                   randomness,
                                                   normalize);
  w *= scale;
  coord *= scale;
  outRadius = voronoi_n_sphere_radius(params, float4(coord, w));
}
