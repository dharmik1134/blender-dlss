/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_compat.hh"
#include "gpu_shader_2D_backdrop_common.bsl.hh"

namespace builtin::liquid_glass {

struct Resource {
  [[push_constant]] float4x4 ModelViewProjectionMatrix;
  [[push_constant]] float4 material;  /* x: saturation, y: brightness, z: noise, w: contrast */
  [[push_constant]] float4 material2; /* x: dispersion, y: shadow alpha threshold */

  [[push_constant]] float4 mask_rect;    /* Panel center in window pixels (xy), half-size (zw). */
  [[push_constant]] float4 mask_info;    /* x: corner radius px, y: use rect (0/1), zw: region size px. */
  [[push_constant]] float4 mask_corners; /* Per-corner rounding: BL, BR, TR, TL (1 = rounded). */
  [[push_constant]] float4 blur_clamp;   /* Valid UV range (min xy, max zw) for blur taps. */
  [[push_constant]] float4 rect_geom;    /* Quad rect (xmin, ymin, xmax, ymax), window px. */
  [[push_constant]] float4 rect_icon;    /* UV rect matching the quad (region texture). */
  [[push_constant]] float4 blur_rect;    /* Content origin (xy) and scale (zw) in the blur texture. */
  [[sampler(0)]]    sampler2D region_tx; /* Region color, its alpha drives the fallback mask. */
  [[sampler(1)]]    sampler2D blur_tx;   /* Blurred backdrop (Kawase level 0). */

  [[push_constant]] float4 glass_gradient0;
  [[push_constant]] float4 glass_gradient1;
  [[push_constant]] float4 glass_layer_style[3];
  [[push_constant]] float4 glass_layer_rim[3];
  [[push_constant]] float4 glass_params;
  [[push_constant]] float4 glass_light; /* xy: key light direction (view space), zw: unused. */
  // TODO(Tri): Make shadow follow light
  [[push_constant]] float4 glass_shadow;
  [[push_constant]] float4 glass_lens;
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

float liquidGlassSaturate(float x)
{
  return clamp(x, 0.0f, 1.0f);
}

float liquidGlassCoverage(float distance)
{
  // return liquidGlassSaturate(distance + 0.5f); // 1 px linear edge
  return liquidGlassSaturate(distance / 1.5 + 0.5); // softer 1.5px edge
}

// MARK: - Uniform Helpers

float3 liquidGlassTap(const Resource &srt, float2 uv)
{
  /* Sample the same Kawase chain (srt.blur_tx is cache.level[0]);
   * So, the blur algorithm (Kawase) is shared at a texture level. */
  return texture(srt.blur_tx, clamp(uv, srt.blur_clamp.xy, srt.blur_clamp.zw)).rgb;
}

/* 2D Rotation. */
float2 liquidGlassRotate(float2 v, float angle) // TODO(Tri): Use common helpers
{
  float c = cos(angle);
  float s = sin(angle);
  return float2(c * v.x - s * v.y, s * v.x + c * v.y);
}

float liquidGlassLightDir(float2 outward, float2 dir, float spreadCos)
{
  return liquidGlassSaturate((dot(outward, dir) - spreadCos) / (1.0f - spreadCos));
}

/* Directional light lobe on the normal. */
float liquidGlassLight(float2 outward, float angle, float spread)
{
  float2 dir = float2(cos(angle), sin(angle));
  float spreadCos = cos(spread);
  return liquidGlassSaturate((dot(outward, dir) - spreadCos) / (1.0f - spreadCos));
}

/* Outward SDF normal of a rounded box (iquilezles.org/articles/distgradfunctions2d). */
float2 liquidGlassBoxNormal(float2 pos, float2 halfSize, float radius)
{
  float2 w = abs(pos) - (halfSize - radius);
  float2 s = float2(pos.x < 0.0f ? -1.0f : 1.0f, pos.y < 0.0f ? -1.0f : 1.0f);
  float2 q = max(w, 0.0f);
  if (max(w.x, w.y) > 0.0f) {
    return s * q / max(length(q), 0.0001f);
  }

  return s * ((w.x > w.y) ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f));
}

// MARK: - 

struct LiquidGlassShapeSample {
  float distance; /* Positive inside. */
  float2 inwardNormal;
};

/* Compute SDF and inward normal. */
LiquidGlassShapeSample liquidGlassShape(const Resource &srt, const float4 frag_coord)
{
  float2 offsetFromCenter = frag_coord.xy - srt.mask_rect.xy;
  float2 halfSize = srt.mask_rect.zw;

  /* Per-corner enable flags: x bottom-left, y bottom-right, z top-right, w top-left. */
  bool isLeft = offsetFromCenter.x < 0.0f;
  bool isBottom = offsetFromCenter.y < 0.0f;
  float cornerEnabled;

  if (isLeft) {
    cornerEnabled = isBottom ? srt.mask_corners.x : srt.mask_corners.w;
  }
  else {
    cornerEnabled = isBottom ? srt.mask_corners.y : srt.mask_corners.z;
  }
  float radius = srt.mask_info.x * cornerEnabled;

  float2 q = abs(offsetFromCenter) - (halfSize - radius);

  // float2 outside = max(q, 0.0f);
  // float outsideLength = length(outside);
  // float signedDistance = outsideLength + min(max(q.x, q.y), 0.0f) - radius;
  /* Rounded-Rect SDF. */
  float signedDistance = length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - radius;
  
  // float2 axisSign = float2(isLeft ? -1.0f : 1.0f, isBottom ? -1.0f : 1.0f);
  // float2 gradient;
  // if (outsideLength > 0.0001f) {
  //   gradient = axisSign * outside / outsideLength;
  // }
  // else if (q.x > q.y) {
  //   gradient = float2(axisSign.x, 0.0f);
  // }
  // else {
  //   gradient = float2(0.0f, axisSign.y);
  // }

  // LiquidGlassShapeSample result;
  // result.distance = -signedDistance;
  // result.inwardNormal = -gradient;
  // return result;

// >>> Old
  // /* Lens normal uses a larger virtual radius (~1.5x), and a minimum one,
  //  * so it turns smoothly around corners instead of flipping axis at a sharp corner. */
  // float minHalf = min(halfSize.x, halfSize.y);
  // float lensRadius = min(max(mask_info.x * 1.5f, 0.35f * minHalf), minHalf); // !!!: Tweak 0.35f * minHalf
// >>> seam fix
  float minHalf = min(halfSize.x, halfSize.y);
  /* Stadium normal: its only discontinuity is the center line, where the lens band ends
   * (see main(): band <= minHalf), so there is no visible seam. */
  float lensRadius = minHalf;
// <<<

  LiquidGlassShapeSample result;
  /* Positive inside. */
  result.distance = -signedDistance;
  result.inwardNormal = -liquidGlassBoxNormal(offsetFromCenter, halfSize, lensRadius);

  return result;
}

// MARK: - Main

struct FragOut {
  [[frag_color(0)]] float4 color;
};

// void main()
// {
//   const float pixelsPerPoint = 1.0f; /* Everything is already in window pixels. */

//   float2 t = (texCoord_interp - rect_icon.xy) / (rect_icon.zw - rect_icon.xy);
//   LiquidGlassShapeSample shape = liquidGlassShape();
//   float coverage = liquidGlassCoverage(shape.distance, pixelsPerPoint);



/* Saturation */
//   float luma = dot(backdrop, float3(0.2126f, 0.7152f, 0.0722f));
//   backdrop = mix(float3(luma), backdrop, material.x);
//   backdrop *= material.y;
//   float n = fract(sin(dot(frag_coord.xy, float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f;
//   backdrop += n * material.z;

//   /* liquidGlassComposite: accumulate dst * multiplier + addend. */
//   float gradientLength = glass_shadow.w;
//   float3 gradient = mix(glass_gradient0.rgb,
//                         glass_gradient1.rgb,
//                         liquidGlassSaturate((t.x * mask_info.z) / gradientLength));
//   float3 multiplier = float3(1.0f);
//   float3 addend = float3(0.0f);




//   /* Fill and matte per layer. */
//   for (int i = 0; i < 3; i++) {
//     float4 style = glass_layer_style[i];
//     float fillAlpha = style.x * style.y;
//     float matteAlpha = style.w * style.x;
//     float3 groupColor = gradient * fillAlpha * (1.0f - matteAlpha) + matteAlpha;
//     float groupAlpha = fillAlpha + matteAlpha - fillAlpha * matteAlpha;
//     multiplier *= 1.0f - groupAlpha * coverage;
//     addend = addend * (1.0f - groupAlpha * coverage) + groupColor * coverage;
//   }
//   /* Saturation / tint per layer. */
//   for (int i = 0; i < 3; i++) {
//     float amount = glass_layer_style[i].z * coverage;
//     float3 factor = 1.0f - amount * (1.0f - gradient);
//     multiplier *= factor;
//     addend *= factor;
//   }
//   /* Rim light per layer. */
//   // for (int i = 0; i < 3; i++) {
//   //   float rim = glass_layer_rim[i].x * glass_params.w;
//   //   float line = liquidGlassSaturate((0.5f * glass_params.z - abs(shape.distance)) *
//   //                                        pixelsPerPoint + 0.5f);
//   //   float alpha = rim * line;
//   //   multiplier *= 1.0f - alpha;
//   //   addend = addend * (1.0f - alpha) + float3(alpha);
//   // }
//   for (int i = 0; i < 3; i++) {
//     float rim = glass_layer_rim[i].x * glass_params.w;
//     /* Band of rimWidth pixels measured inward from the edge; never outside the shape. */
//     float line = liquidGlassSaturate((glass_params.z - shape.distance) * pixelsPerPoint + 0.5f) *
//                  coverage;
//     float alpha = rim * line;
//     multiplier *= 1.0f - alpha;
//     addend = addend * (1.0f - alpha) + float3(alpha);
//   }

//   /* Output for premultiplied blending (out = src + dst * (1 - a)):
//    * inside the shape the glass replaces the window, outside only shadow/rim apply to it. */
//   float mask = coverage; /* liquidGlassShapesMaskFragment. */
//   float3 color = addend + mask * backdrop * multiplier;
//   float alpha = 1.0f - (1.0f - mask) * multiplier.r;

//   // fragColor = float4(color, alpha);
//   fragColor = float4(0.5f + 0.5f * shape.inwardNormal, // DEBUG ONLY
//                      liquidGlassSaturate(1.0f - shape.distance / glass_params.x), 1.0f);
// }

[[fragment]] void main_frag([[resource_table]] const Resource &srt,
                            [[in]] const backdrop::VertOut &v_out,
                            [[frag_coord]] const float4 frag_co,
                            [[out]] FragOut &frag_out)
{
  float2 t = (v_out.texCoord_interp - srt.rect_icon.xy) /
             (srt.rect_icon.zw - srt.rect_icon.xy);
  LiquidGlassShapeSample shape = liquidGlassShape(srt, frag_co);
  /* Edge AA. */
  float coverage = liquidGlassCoverage(shape.distance);

  float minHalf = min(srt.mask_rect.z, srt.mask_rect.w);
  float2 pixelToUv = srt.blur_rect.zw / srt.mask_info.zw;
  float2 uv = srt.blur_rect.xy + t * srt.blur_rect.zw;

  /* Lens: circular profile, strongest at the edge. Skipped when disabled. */
  const bool hasLens = srt.glass_lens.x > 0.0f && srt.glass_lens.y != 0.0f;
  float band = clamp(srt.glass_lens.x, 1.0f, max(minHalf, 1.0f));
  float depth = 1.0f - liquidGlassSaturate(shape.distance / band);

  if (hasLens) {
    /* Circular lens profile. */
    float distortion = 1.0f - sqrt(max(1.0f - depth * depth, 0.0f));
    float2 lensOffset = shape.inwardNormal * (srt.glass_lens.y * distortion * coverage);
    /* Lens refraction offset. */
    uv += lensOffset * pixelToUv;
  }

// TODO(Tri): Drop dispersion?
  /* Dispersion (center-weighted) + directional/chromatic aberration (edge only).
   * Both fade out with `coverage`, so R/B taps near the edge don't pull in
   * backdrop from outside the shape. */
  const bool hasSplit = srt.material2.x != 0.0f || srt.glass_lens.z != 0.0f;

  float3 backdrop;
  if (hasSplit) {
    float edgeWeight = depth * depth;
    // /* +pi/12; + to follow dispersion's direction. */
    /* negative: rotate outward so R (long wavelength) shifts toward the edge, matching dispersion. */
    float2 aberrationDir = liquidGlassRotate(shape.inwardNormal, -0.2617994f);
    /* Edge-weighted. */
    float2 aberrationOffset = aberrationDir * (srt.glass_lens.z * edgeWeight);

    float2 distFromCenter = t - 0.5f;
    // float2 dispersion = (distFromCenter * material2.x * blur_rect.zw + // Linear dispersion
    //                      aberrationOffset * pixelToUv) * coverage;
    float2 cubic = distFromCenter * distFromCenter * distFromCenter;
    /* Center-weighted dispersion & edge aberration, both faded by coverage. */
    float2 dispersion = (cubic * srt.material2.x * srt.blur_rect.zw +
                         aberrationOffset * pixelToUv) * coverage;

    /* Chromatic split. */
    backdrop.r = liquidGlassTap(srt, uv + dispersion).r;
    backdrop.g = liquidGlassTap(srt, uv).g;
    backdrop.b = liquidGlassTap(srt, uv - dispersion).b;
  }
  else {
    backdrop = liquidGlassTap(srt, uv);
  }

  /* Saturation + Contrast + Brightness + Bloom. */
  backdrop = backdrop::grade(backdrop, srt.material);

  /* Glow: a soft lift as if the glass were lit from above. Screen blend avoids clipping. */
  // float up = clamp(0.5f + 0.5f * (frag_co.y - srt.mask_rect.y) / max(srt.mask_rect.w, 1.0f), 0.0f, 1.0f);
  // float glow = srt.material.z * mix(0.5f, 1.0f, up);
  // backdrop = 1.0f - (1.0f - backdrop) * (1.0f - glow);
  /* Glow: light catching the glass near its edge, fading toward the center. Not a global
   * brightness change, so it stays distinct from the Brightness slider. */
  // float glow_band = max(srt.glass_params.z * 4.0f, 1.0f);
  // float glow_edge = 1.0f - liquidGlassSaturate(shape.distance / glow_band);
  // backdrop += srt.material.z * glow_edge * glow_edge;

//   /* Shadow (liquidGlassApplyOver with black). */
//   if (glass_shadow.x > 0.0f) { // !!!(Tri): Would cause dual shadowing
//     float shadowDistance = shape.distance - glass_shadow.z * shape.inwardNormal.y;
//     float shadow = glass_shadow.x * liquidGlassBlurredCoverage(shadowDistance, glass_shadow.y);
//     multiplier *= 1.0f - shadow;
//     addend = addend * (1.0f - shadow);
//   }

  /* Layers (fill / matte / saturation). */
  float gradientLength = srt.glass_shadow.w;
  float3 gradient = mix(srt.glass_gradient0.rgb,
                        srt.glass_gradient1.rgb,
                        liquidGlassSaturate((t.x * srt.mask_info.z) / gradientLength));
  float3 multiplier = float3(1.0f);
  float3 addend = float3(0.0f);

  for (int i = 0; i < 3; i++) {
    float4 style = srt.glass_layer_style[i];
    /* Composite fill + matte + saturation layers, each with their own alpha. */
    float fillAlpha = style.x * style.y;
    float matteAlpha = style.w * style.x;
    float3 groupColor = gradient * fillAlpha * (1.0f - matteAlpha) + matteAlpha;
    float groupAlpha = (fillAlpha + matteAlpha - fillAlpha * matteAlpha) * coverage;

    multiplier *= 1.0f - groupAlpha;
    addend = addend * (1.0f - groupAlpha) + groupColor * coverage;
  }

  /* Edge lighting (lens effect), within the shape. */
  float2 outward = -shape.inwardNormal;
  float rimBand = max(srt.glass_params.z, 1.0f);
  float edgeSmooth = 1.0f - liquidGlassSaturate(shape.distance / rimBand);
  edgeSmooth = edgeSmooth * edgeSmooth * coverage;

  /* Rim/edgeLighting (light located on the top-left). */ // TODO(Tri): Match UI shadow position
  float rimAmount = (srt.glass_layer_rim[0].x + srt.glass_layer_rim[1].x + srt.glass_layer_rim[2].x) *
                     srt.glass_params.w;
  // float rim = rimAmount * edgeSmooth * abs(dot(outward, normalize(float2(-1.0f, -1.0f))));
  float2 keyDir = srt.glass_light.xy;
  /* Rim: soft, direction-aware, using the light axis. */
  float rim = rimAmount * edgeSmooth * (0.35f + 0.65f * abs(dot(outward, keyDir)));

  
// !!!(Tri): >>> Experimental crisp rim
  // float crispLine = liquidGlassSaturate((glass_params.z - shape.distance) + 0.5f) * coverage;
  // rim += rimAmount * crispLine * 0.5f;
// <<<

// >>> None-directed highlight
  // // !!!(Tri): Key/fill highlight. key at 0, fill at pi, spread 80 degrees.
  // const float spread = 1.3962634f;
  // float highlight = srt.glass_lens.w * edgeSmooth *
  //                   (liquidGlassLight(outward, 0.0f, spread) +
  //                   liquidGlassLight(outward, 3.1415927f, spread));
// <<<
  // const float spreadCos = cos(1.3962634f);
  // float2 keyDir = srt.glass_light.xy;
  // float highlight = srt.glass_lens.w * edgeSmooth *
  //                   (liquidGlassLightDir(outward, keyDir, spreadCos) +
  //                    liquidGlassLightDir(outward, -keyDir, spreadCos));
  const float spreadCos = cos(1.1f); // !!!(Tri): Narrower lobes (was 80 deg) -> less bleed into top/bottom.
  float highlight = srt.glass_lens.w * edgeSmooth * 0.8f *
                    (liquidGlassLightDir(outward, keyDir, spreadCos) +
                     liquidGlassLightDir(outward, -keyDir, spreadCos));

  float3 color = addend + coverage * backdrop * multiplier + float3(rim + highlight) * coverage;
  float alpha = 1.0f - (1.0f - coverage) * multiplier.r;

  frag_out.color = float4(color, alpha);
}

} // namespace builtin::liquid_glass

PipelineGraphic gpu_shader_2D_backdrop_liquid_glass(builtin::liquid_glass::main_vert,
                                                    builtin::liquid_glass::main_frag);