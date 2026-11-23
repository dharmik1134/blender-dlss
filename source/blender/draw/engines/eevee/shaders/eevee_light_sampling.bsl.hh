/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * Stochastic light sampling (see #133449).
 *
 * Picks up to LIGHT_SAMPLE_COUNT lights per pixel, each with a chance proportional to an
 * estimate of its contribution. First, the estimates are scaled into chances summing to
 * LIGHT_SAMPLE_COUNT, capped to 1. Then, we walk the running sum of chances with evenly spaced
 * marks, i.e. systematic PPS. As a result, a light is never picked twice,
 * lights with a chance of 1 are always picked, and all lights are picked if
 * there are no more than LIGHT_SAMPLE_COUNT of them.
 *
 * The estimate is light irradiance times a lobe per closure(see `SampleLobe` below). This way, far
 * lights causing highlight still get picked.
 */

#pragma once

#include "eevee_closure.bsl.hh"
#include "eevee_light_eval.bsl.hh"
#include "eevee_light_iter.bsl.hh"
#include "eevee_light_lib.bsl.hh"

namespace eevee::light {

/**
 * Stores a closure as one lobe around its dominant direction.
 * Glossy closures use GGX, the others a cosine lobe.
 */
struct SampleLobe {
  /* Normal defining the horizon in the LTC evaluation of this closure. */
  float3 N;
  /* Dominant BxDF direction. */
  float3 axis;
  /* GGX alpha, 1 for cosine lobes. */
  float alpha;
  /* Lobe amplitude, 0.25 for GGX (1/4 of the microfacet BRDF), 1 for cosine and 0 if the closure
   * lighting is unused. */
  float amp;
  /* Lower bound of horizon term as LTC evaluation leaks slightly under the horizon. */
  float horizon_floor;
  LightingType type;
};

/**
 * \a cl_light is the evaluation context of \a cl (reflection or transmission side).
 * \a is_used is false if the lighting of this closure is discarded.
 */
SampleLobe sample_lobe_create(const UtilityTexture &util_tx,
                              BsdfClosure cl,
                              LightEvalContext cl_light,
                              float3 P,
                              float3 V,
                              Thickness thickness,
                              bool is_used)
{
  const bool is_glossy = cl.type == CLOSURE_BSDF_MICROFACET_GGX_REFLECTION_ID ||
                         cl.type == CLOSURE_BSDF_MICROFACET_GGX_REFRACTION_ID ||
                         cl.type == CLOSURE_BSDF_THIN_GLASS_TRANSMISSION_ID;
  float3 N = float3(cl_light.N);
  float3 axis = N;
  float alpha = 1.0f;
  if (is_glossy) {
    LightProbeRay ray = bxdf_lightprobe_ray(util_tx, cl, P, V, thickness);
    axis = normalize(ray.dominant_direction);
    alpha = clamp(square(ray.perceptual_roughness), 1e-3f, 1.0f);
  }
  /* Refraction past total internal reflection gives a null direction which should fail the
   * test. */
  if (!(dot(N, N) > 0.25f)) {
    N = float3(0.0f, 0.0f, 1.0f);
  }
  if (!(dot(axis, axis) > 0.25f)) {
    axis = N;
  }
  const bool has_lighting = is_used && cl.type != CLOSURE_NONE_ID;
  SampleLobe lobe = {
      .N = N,
      .axis = axis,
      .alpha = alpha,
      .amp = has_lighting ? (is_glossy ? 0.25f : 1.0f) : 0.0f,
      .horizon_floor = (cl_light.type == LIGHT_TRANSLUCENT_WITH_THICKNESS) ? 1.0f : 0.1f,
      .type = cl_light.type,
  };
  return lobe;
}

/**
 * Given a light of angular radius `asin(sin_u)` in direction \a L, return the share reflected by
 * \a lobe (1/pi for a cosine lobe facing the light).
 */
float sample_lobe_eval(SampleLobe lobe, LightData light, float3 L, float sin_u)
{
  /* Soft horizon for cosine lobes, sharp for glossy ones. */
  float horizon = saturate((dot(lobe.N, L) + sin_u) / max(lobe.alpha, 0.125f));
  horizon = max(horizon, lobe.horizon_floor);
  /* Roughen the lobe since the light size blurs the highlight. Adding to alpha is only an
   * approximation. */
  float a2 = square(min(1.0f, lobe.alpha + 0.5f * sin_u));
  /* Squared cosine of half angle between lobe axis and L. */
  float x = 0.5f + 0.5f * dot(lobe.axis, L);
  /* Equals the Lambertian BRDF (1/pi) when alpha is 1. */
  float D = a2 / (M_PI * square(1.0f + (a2 - 1.0f) * x));
  /* Mask anything above 3. See LIGHT_TRANSLUCENT_WITH_THICKNESS. */
  return lobe.amp * light.power_factor[lobe.type & 3u] * horizon * D;
}

/* Shading point the lights are picked for. */
struct SampleSurface {
  float3 P;
  uchar receiver_light_set;
  bool use_transmission;
  SampleLobe lobe0;
  SampleLobe lobe1;
  SampleLobe lobe2;
  /* Transmission side of the first closure. */
  SampleLobe lobe_tr;
};

/**
 * Cheap estimate of the light reaching the closures of \a surf.
 * Has to be non-zero wherever the light contributes otherwise the result is biased.
 */
float sample_weight(LightEvalData &srt,
                    LightData light,
                    const bool is_directional,
                    SampleSurface surf)
{
  if (!light_linking_affects_receiver(light.light_set_membership, surf.receiver_light_set)) {
    return 0.0f;
  }
  LightVector lv = LightVector::get(light, is_directional, surf.P);
  float attenuation = light_attenuation_surface(light, is_directional, lv);
  if (attenuation < LIGHT_ATTENUATION_THRESHOLD) {
    return 0.0f;
  }
  /* Sine of the light angular radius. */
  float sin_u;
  if (is_directional) {
    float r = light.sun.shape_radius;
    sin_u = r * inversesqrt(1.0f + r * r);
  }
  else {
    sin_u = min(1.0f, light_shape_radius(light) / lv.dist);
  }
  /* Small floor so that the weight is never zero where the light reaches. */
  float lobes = 1e-3f + sample_lobe_eval(surf.lobe0, light, lv.L, sin_u);
  if (srt.constants.light_closure_eval_count_reflect > 1) [[static_branch]] {
    lobes += sample_lobe_eval(surf.lobe1, light, lv.L, sin_u);
  }
  if (srt.constants.light_closure_eval_count_reflect > 2) [[static_branch]] {
    lobes += sample_lobe_eval(surf.lobe2, light, lv.L, sin_u);
  }
  if (surf.use_transmission) {
    lobes += sample_lobe_eval(surf.lobe_tr, light, lv.L, sin_u);
  }
  /* Irradiance from the light facing the surface. Distance based only
   * (see "Stochastic Tile-Based Lighting in HypeHype", SIGGRAPH 2025). */
  float irradiance = reduce_add(abs(light.color)) * light.point_power * attenuation *
                     light_point_light(light, is_directional, lv);
  return irradiance * lobes;
}

/* Light picked by light sampling. */
struct LightSample {
  uint light_id;
  /* Inverse of the chance this light had to be picked. Zero if nothing was picked. */
  float weight;
};

struct LightSampleList {
  LightSample samples[LIGHT_SAMPLE_COUNT];
};

/* Lights with the largest weights, sorted from largest to smallest. */
struct SampleTopList {
  float weight[LIGHT_SAMPLE_COUNT];
  uint id[LIGHT_SAMPLE_COUNT];
};

/* First loop: count the lights and find the largest weights. */
struct SampleTotalCtx {
  SampleSurface surf;
  uint count;
  /* Sum of the weights that are not in the list below. */
  float tail_weight;
  SampleTopList top;

  void add(uint l_idx, float weight)
  {
    /* Skips NaN. */
    if (!(weight > 0.0f)) {
      return;
    }
    count++;
    if (weight <= top.weight[LIGHT_SAMPLE_COUNT - 1]) {
      tail_weight += weight;
      return;
    }
    /* Swap through all entries to avoid non-constant indexing. */
    uint id = l_idx;
    for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
      bool is_larger = weight > top.weight[i];
      float swap_weight = top.weight[i];
      uint swap_id = top.id[i];
      top.weight[i] = is_larger ? weight : swap_weight;
      top.id[i] = is_larger ? id : swap_id;
      weight = is_larger ? swap_weight : weight;
      id = is_larger ? swap_id : id;
    }
    /* The smallest one got pushed out of the list. */
    tail_weight += weight;
  }

  /**
   * Scale turning weights into chances, so that `sum(min(1, scale * weight))` is
   * LIGHT_SAMPLE_COUNT. Only valid if there is more than LIGHT_SAMPLE_COUNT lights.
   */
  float chance_scale() const
  {
    /* Sum of the weights from the i-th largest. Summed from the smallest for precision. */
    float remaining_weight[LIGHT_SAMPLE_COUNT];
    float sum = tail_weight;
    for (int i = LIGHT_SAMPLE_COUNT - 1; i >= 0; i--) {
      sum += top.weight[i];
      remaining_weight[i] = sum;
    }
    for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
      float scale = float(LIGHT_SAMPLE_COUNT - i) / remaining_weight[i];
      if (scale * top.weight[i] < 1.0f) {
        return scale;
      }
      /* Otherwise this light is always picked. */
    }
    /* Other lights are lost in the float sums. Always pick the largest ones. */
    return 1.0f / remaining_weight[LIGHT_SAMPLE_COUNT - 1];
  }

  void eval_directional(LightEvalData &srt, uint l_idx, LightData light)
  {
    add(l_idx, sample_weight(srt, light, true, surf));
  }

  void eval_local(LightEvalData &srt, uint l_idx, LightData light)
  {
    add(l_idx, sample_weight(srt, light, false, surf));
  }
};

/* Second loop: pick a light each time the running sum of chances passes a mark. */
struct SampleWalkCtx {
  SampleSurface surf;
  float chance_scale;
  float chance_sum;
  /* Marks are spaced by 1, starting at a random position in [0..1). */
  float next_mark;
  uint picked_count;
  LightSampleList list;

  void add(uint l_idx, float weight)
  {
    /* Skips NaN.*/
    if (!(weight > 0.0f)) {
      return;
    }
    float chance = min(1.0f, chance_scale * weight);
    chance_sum += chance;
    if (chance_sum <= next_mark) {
      return;
    }
    /* Chances are at most 1 so a light can only contain one mark. */
    for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
      if (i == int(picked_count)) {
        LightSample picked = {.light_id = l_idx, .weight = 1.0f / chance};
        list.samples[i] = picked;
      }
    }
    picked_count++;
    next_mark += 1.0f;
  }

  void eval_directional(LightEvalData &srt, uint l_idx, LightData light)
  {
    if (picked_count < LIGHT_SAMPLE_COUNT) {
      add(l_idx, sample_weight(srt, light, true, surf));
    }
  }

  void eval_local(LightEvalData &srt, uint l_idx, LightData light)
  {
    if (picked_count < LIGHT_SAMPLE_COUNT) {
      add(l_idx, sample_weight(srt, light, false, surf));
    }
  }
};

template void foreach_visible<SampleTotalCtx, LightEvalData>(
    const LightRenderData &, float2, float, SampleTotalCtx &, LightEvalData &);
template void foreach_visible<SampleWalkCtx, LightEvalData>(
    const LightRenderData &, float2, float, SampleWalkCtx &, LightEvalData &);

/* Pick the lights for \a surf. \a rand is a random number in [0..1). */
LightSampleList sample(LightRenderData &lrd,
                       LightEvalData &lrt,
                       float2 pixel,
                       float linear_view_z,
                       SampleSurface surf,
                       float rand)
{
  SampleTotalCtx total = {.surf = surf, .count = 0u, .tail_weight = 0.0f};
  foreach_visible(lrd, pixel, linear_view_z, total, lrt);

  if (total.count <= LIGHT_SAMPLE_COUNT) {
    /* Few enough lights to pick all. */
    LightSampleList list = {};
    for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
      LightSample picked = {.light_id = total.top.id[i],
                            .weight = (uint(i) < total.count) ? 1.0f : 0.0f};
      list.samples[i] = picked;
    }
    return list;
  }

  /* The list starts empty. */
  SampleWalkCtx walk = {
      .surf = surf,
      .chance_scale = total.chance_scale(),
      .chance_sum = 0.0f,
      .next_mark = rand,
      .picked_count = 0u,
  };
  foreach_visible(lrd, pixel, linear_view_z, walk, lrt);
  return walk.list;
}

/* Same as eval_reflection() and eval_transmission() but only for the picked lights. */
template<bool is_transmission>
void eval_samples(EvalCtx<is_transmission> &ctx,
                  LightEvalData &lrt,
                  LightRenderData &lrd,
                  LightSampleList list)
{
  for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
    LightSample light_sample = list.samples[i];
    if (!(light_sample.weight > 0.0f)) {
      continue;
    }
    LightData light = lrd.light_buf[light_sample.light_id];
    /* Directional lights are stored after the local ones. */
    const bool is_directional = light_sample.light_id >= lrd.light_cull_buf.local_lights_len;
    light.color *= light_sample.weight;
    ctx.light_eval_single(lrt, light, is_directional);
  }
}

template void eval_samples<true>(EvalCtx<true> &,
                                 LightEvalData &,
                                 LightRenderData &,
                                 LightSampleList);
template void eval_samples<false>(EvalCtx<false> &,
                                  LightEvalData &,
                                  LightRenderData &,
                                  LightSampleList);

}  // namespace eevee::light
