/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/gpu_shader_2D_backdrop_blur_infos.hh"
FRAGMENT_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_liquid_glass)

float liquidGlassSaturate(float x)
{
  return clamp(x, 0.0f, 1.0f);
}

float liquidGlassCoverage(float distance)
{
  // return liquidGlassSaturate(distance + 0.5f); // 1 px linear edge
  return liquidGlassSaturate(distance / 1.5 + 0.5); // softer 1.5px edge
}

float3 liquidGlassTap(float2 uv)
{
  return texture(blur_tx, clamp(uv, blur_clamp.xy, blur_clamp.zw)).rgb;
}

float2 liquidGlassRotate(float2 v, float angle)
{
  float c = cos(angle);
  float s = sin(angle);
  return float2(c * v.x - s * v.y, s * v.x + c * v.y);
}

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

LiquidGlassShapeSample liquidGlassShape()
{
  float2 offsetFromCenter = gl_FragCoord.xy - mask_rect.xy;
  float2 halfSize = mask_rect.zw;

  /* Per-corner enable flags: x bottom-left, y bottom-right, z top-right, w top-left. */
  bool isLeft = offsetFromCenter.x < 0.0f;
  bool isBottom = offsetFromCenter.y < 0.0f;
  float cornerEnabled;

  if (isLeft) {
    cornerEnabled = isBottom ? mask_corners.x : mask_corners.w;
  }
  else {
    cornerEnabled = isBottom ? mask_corners.y : mask_corners.z;
  }
  float radius = mask_info.x * cornerEnabled;

  float2 q = abs(offsetFromCenter) - (halfSize - radius);

  // float2 outside = max(q, 0.0f);
  // float outsideLength = length(outside);
  // float signedDistance = outsideLength + min(max(q.x, q.y), 0.0f) - radius;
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
  result.distance = -signedDistance;
  result.inwardNormal = -liquidGlassBoxNormal(offsetFromCenter, halfSize, lensRadius);
  return result;
}

// MARK: - Main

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
//   float n = fract(sin(dot(gl_FragCoord.xy, float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f;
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

void main()
{
  float2 t = (texCoord_interp - rect_icon.xy) / (rect_icon.zw - rect_icon.xy);
  LiquidGlassShapeSample shape = liquidGlassShape();
  float coverage = liquidGlassCoverage(shape.distance);

// // !!!: Cheap Displacement
//   /* liquidGlassShapesDisplacementFragment: how far to shift the backdrop lookup. */
//   float glassBand = glass_params.x;
//   float glassShift = glass_params.y;
//   float2 sampleOffset = float2(0.0f);

//   for (int i = 0; i < 3; i++) {
//     if (glass_layer_rim[i].y == 0.0f) {
//       continue;
//     }
//     float falloff = 1.0f - liquidGlassSaturate(max(shape.distance, 0.0f) / glassBand);
//     // falloff² is guess-work
//     sampleOffset += shape.inwardNormal * (glassShift * falloff * falloff * coverage);
//   }


  float minHalf = min(mask_rect.z, mask_rect.w);
  float2 pixelToUv = blur_rect.zw / mask_info.zw;
  float2 uv = blur_rect.xy + t * blur_rect.zw;

  // /* Lens: circular profile, strongest at the edge. */
  // // float band = max(glass_lens.x, 1.0f);
  // float minHalf = min(mask_rect.z, mask_rect.w);
  // float band = clamp(glass_lens.x, 1.0f, max(minHalf, 1.0f));

  /* Lens: circular profile, strongest at the edge. Skipped when disabled. */
  const bool hasLens = glass_lens.x > 0.0f && glass_lens.y != 0.0f;
  float band = clamp(glass_lens.x, 1.0f, max(minHalf, 1.0f));
  float depth = 1.0f - liquidGlassSaturate(shape.distance / band);

//   float depth = 1.0f - liquidGlassSaturate(shape.distance / band);
//   float distortion = 1.0f - sqrt(max(1.0f - depth * depth, 0.0f));
//   float2 lensOffset = shape.inwardNormal * (glass_lens.y * distortion * coverage);

  if (hasLens) {
    float distortion = 1.0f - sqrt(max(1.0f - depth * depth, 0.0f));
    float2 lensOffset = shape.inwardNormal * (glass_lens.y * distortion * coverage);
    uv += lensOffset * pixelToUv;
  }

// // // !!!: Cheap Dispersion; TODO: Deploy a proper Chromatic aberration
// //   /* Backdrop, displaced (with RGB dispersion) and color-graded. */
// //   float2 uv = blur_rect.xy + (t + sampleOffset / mask_info.zw) * blur_rect.zw;
// //   float2 dispersion = (t - 0.5f) * material2.x * blur_rect.zw;
// //   float3 backdrop;
// //   backdrop.r = liquidGlassTap(uv + dispersion).r;
// //   backdrop.g = liquidGlassTap(uv).g;
// //   backdrop.b = liquidGlassTap(uv - dispersion).b;

//   /* Directional aberration: Red & Blue split along the (rotated) edge normal (edge only). */
//   float edgeWeight = depth * depth;
//   // !!!(Tri): -15 deg in a y-up frame. To mirror color fringes, flip the -0.26...
//   float2 aberrationDir = liquidGlassRotate(shape.inwardNormal, -0.2617994f); /* -pi/12. */
//   float2 aberrationOffset = aberrationDir * (glass_lens.z * edgeWeight * coverage);

//   float2 pixelToUv = blur_rect.zw / mask_info.zw;
//   float2 uv = blur_rect.xy + t * blur_rect.zw + lensOffset * pixelToUv;
//   float2 dispersion = (t - 0.5f) * material2.x * blur_rect.zw + aberrationOffset * pixelToUv;

//   float3 backdrop;
//   backdrop.r = liquidGlassTap(uv + dispersion).r;
//   backdrop.g = liquidGlassTap(uv).g;
//   backdrop.b = liquidGlassTap(uv - dispersion).b;

// TODO(Tri): Drop dispersion?
  /* Dispersion (center-weighted) + directional aberration (edge only).
   * Both fade out with `coverage`, so R/B taps near the edge don't pull in
   * backdrop from outside the shape. */ // TODO(Tri): Reject those samples instead?
  const bool hasSplit = material2.x != 0.0f || glass_lens.z != 0.0f;

  float3 backdrop;
  if (hasSplit) {
    float edgeWeight = depth * depth;
    float2 aberrationDir = liquidGlassRotate(shape.inwardNormal, 0.2617994f); /* +pi/12. */
    float2 aberrationOffset = aberrationDir * (glass_lens.z * edgeWeight);
    float2 dispersion = ((t - 0.5f) * material2.x * blur_rect.zw +
                         aberrationOffset * pixelToUv) * coverage;

    backdrop.r = liquidGlassTap(uv + dispersion).r;
    backdrop.g = liquidGlassTap(uv).g;
    backdrop.b = liquidGlassTap(uv - dispersion).b;
  }
  else {
    backdrop = liquidGlassTap(uv);
  }

  /* Saturation. */
  float luma = dot(backdrop, float3(0.2126f, 0.7152f, 0.0722f));
  backdrop = mix(float3(luma), backdrop, material.x);
  /* Contrast. */
  backdrop = clamp((backdrop - 0.5f) * material.w + 0.5f, 0.0f, 1.0f);
  backdrop *= material.y;
  float n = fract(sin(dot(gl_FragCoord.xy, float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f;
  backdrop += n * material.z;

//   /* Shadow (liquidGlassApplyOver with black). */
//   if (glass_shadow.x > 0.0f) { // !!!(Tri): Would cause dual shadowing
//     float shadowDistance = shape.distance - glass_shadow.z * shape.inwardNormal.y;
//     float shadow = glass_shadow.x * liquidGlassBlurredCoverage(shadowDistance, glass_shadow.y);
//     multiplier *= 1.0f - shadow;
//     addend = addend * (1.0f - shadow);
//   }

  /* Layers (fill / matte / saturation). */
  float gradientLength = glass_shadow.w;
  float3 gradient = mix(glass_gradient0.rgb,
                        glass_gradient1.rgb,
                        liquidGlassSaturate((t.x * mask_info.z) / gradientLength));
  float3 multiplier = float3(1.0f);
  float3 addend = float3(0.0f);

  for (int i = 0; i < 3; i++) {
    float4 style = glass_layer_style[i];
    float fillAlpha = style.x * style.y;
    float matteAlpha = style.w * style.x;
    float3 groupColor = gradient * fillAlpha * (1.0f - matteAlpha) + matteAlpha;
    float groupAlpha = (fillAlpha + matteAlpha - fillAlpha * matteAlpha) * coverage;
    multiplier *= 1.0f - groupAlpha;
    addend = addend * (1.0f - groupAlpha) + groupColor * coverage;
  }

  /* Edge lighting (lens effect), within the shape. */
  float2 outward = -shape.inwardNormal;
  float rimBand = max(glass_params.z, 1.0f);
  float edgeSmooth = 1.0f - liquidGlassSaturate(shape.distance / rimBand);
  edgeSmooth = edgeSmooth * edgeSmooth * coverage;

  /* Rim/edgeLighting (light located on the top-left). */ // TODO(Tri): Match UI shadow position
  float rimAmount = (glass_layer_rim[0].x + glass_layer_rim[1].x + glass_layer_rim[2].x) *
                    glass_params.w;
  float rim = rimAmount * edgeSmooth * abs(dot(outward, normalize(float2(-1.0f, -1.0f))));

// !!!(Tri): >>> Experimental crisp rim
  // float crispLine = liquidGlassSaturate((glass_params.z - shape.distance) + 0.5f) * coverage;
  // rim += rimAmount * crispLine * 0.5f;
// <<<

  /* Key/fill highlight, values from CASDFKeyFillHighlightEffect setup in LensSurface.swift:
   * key at 0, fill at pi, spread 80 degrees. */
  const float spread = 1.3962634f;
  float highlight = glass_lens.w * edgeSmooth *
                    (liquidGlassLight(outward, 0.0f, spread) +
                    liquidGlassLight(outward, 3.1415927f, spread));

  float3 color = addend + coverage * backdrop * multiplier + float3(rim + highlight) * coverage;
  float alpha = 1.0f - (1.0f - coverage) * multiplier.r;
  fragColor = float4(color, alpha);
}