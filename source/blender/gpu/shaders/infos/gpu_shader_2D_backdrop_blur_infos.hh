/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef GPU_SHADER
#  pragma once
#  include "gpu_shader_compat.hh"
#  include "GPU_shader_shared.hh"
#endif
#include "gpu_interface_infos.hh"
#include "gpu_shader_create_info.hh"

// TODO(Tri): Change this file & similar features to CrystalBlur (As signature)

GPU_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_blur)
VERTEX_OUT(smooth_tex_coord_interp_iface)
FRAGMENT_OUT(0, float4, fragColor)
PUSH_CONSTANT(float4x4, ModelViewProjectionMatrix)
PUSH_CONSTANT(float4, rect_geom)
PUSH_CONSTANT(float4, src_rect)
PUSH_CONSTANT(float4, clamp_rect)
PUSH_CONSTANT(float2, halfpixel)
PUSH_CONSTANT(float, offset)
PUSH_CONSTANT(int, mode)
SAMPLER(0, sampler2D, image)
VERTEX_SOURCE("gpu_shader_2D_backdrop_vert.glsl")
FRAGMENT_SOURCE("gpu_shader_2D_backdrop_blur_frag.glsl")
DO_STATIC_COMPILATION()
GPU_SHADER_CREATE_END()

GPU_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_composite)
VERTEX_OUT(smooth_tex_coord_interp_iface)
FRAGMENT_OUT(0, float4, fragColor)
PUSH_CONSTANT(float4x4, ModelViewProjectionMatrix)
PUSH_CONSTANT(float4, material)  /* x: saturation, y: brightness, z: noise, w: contrast */
PUSH_CONSTANT(float4, material2) /* x: dispersion, y: shadow alpha threshold */
PUSH_CONSTANT(float4, mask_rect) /* Panel center in window pixels (xy), half-size (zw). */
PUSH_CONSTANT(float4, mask_info) /* x: corner radius px, y: use rect (0/1), zw: region size px. */
PUSH_CONSTANT(float4, mask_corners)
PUSH_CONSTANT(float4, blur_clamp)
PUSH_CONSTANT(float4, rect_geom)
PUSH_CONSTANT(float4, rect_icon)
PUSH_CONSTANT(float4, blur_rect)
SAMPLER(0, sampler2D, region_tx)
SAMPLER(1, sampler2D, blur_tx)
VERTEX_SOURCE("gpu_shader_2D_backdrop_vert.glsl")
FRAGMENT_SOURCE("gpu_shader_2D_backdrop_composite_frag.glsl")
DO_STATIC_COMPILATION()
GPU_SHADER_CREATE_END()

// !!!(Tri): ~400 bytes of push constants... Move to a UBO? Reduce/Compress inputs (Apple has merely 2 inputs)
GPU_SHADER_CREATE_INFO(gpu_shader_2D_backdrop_liquid_glass)
VERTEX_OUT(smooth_tex_coord_interp_iface)
FRAGMENT_OUT(0, float4, fragColor)
PUSH_CONSTANT(float4x4, ModelViewProjectionMatrix)
PUSH_CONSTANT(float4, material)
PUSH_CONSTANT(float4, material2)
PUSH_CONSTANT(float4, mask_rect)
PUSH_CONSTANT(float4, mask_info)
PUSH_CONSTANT(float4, mask_corners)
PUSH_CONSTANT(float4, blur_clamp)
PUSH_CONSTANT(float4, rect_geom)
PUSH_CONSTANT(float4, rect_icon)
PUSH_CONSTANT(float4, blur_rect)
/* Liquid glass appearance. */
PUSH_CONSTANT(float4, glass_gradient0)
PUSH_CONSTANT(float4, glass_gradient1)
PUSH_CONSTANT_ARRAY(float4, glass_layer_style, 3) /* alpha, fill, saturation, matte */
PUSH_CONSTANT_ARRAY(float4, glass_layer_rim, 3)   /* rim, refracts, plainAlpha, - */
PUSH_CONSTANT(float4, glass_params) /* glassBand, glassShift, rimWidth, rimScale */
PUSH_CONSTANT(float4, glass_shadow) /* shadowStrength, shadowSigma, shadowDrop, gradientLength */
PUSH_CONSTANT(float4, glass_lens) /* x: band px, y: pull px, z: aberration px, w: highlight */
SAMPLER(0, sampler2D, region_tx)
SAMPLER(1, sampler2D, blur_tx)
VERTEX_SOURCE("gpu_shader_2D_backdrop_vert.glsl")
FRAGMENT_SOURCE("gpu_shader_2D_backdrop_liquid_glass_frag.glsl")
DO_STATIC_COMPILATION()
GPU_SHADER_CREATE_END()