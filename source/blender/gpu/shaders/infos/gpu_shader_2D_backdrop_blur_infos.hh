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
PUSH_CONSTANT(float4, material) /* x: saturation, y: brightness, z: noise */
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