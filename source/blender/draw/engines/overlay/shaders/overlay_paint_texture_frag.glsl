/* SPDX-FileCopyrightText: 2019-2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/overlay_paint_infos.hh"

FRAGMENT_SHADER_CREATE_INFO(overlay_paint_texture)

#include "draw_colormanagement.bsl.hh"

/* TODO: deduplicate code */
bool tile_lookup(float3 &co, sampler1DArray map)
{
  float2 tile_pos = floor(co.xy);

  if (tile_pos.x < 0 || tile_pos.y < 0 || tile_pos.x >= 10) {
    return false;
  }

  float tile = 10.0f * tile_pos.y + tile_pos.x;
  if (tile >= textureSize(map, 0).x) {
    return false;
  }

  /* Fetch tile information. */
  float tile_layer = texelFetch(map, int2(int(tile), 0), 0).x;
  if (tile_layer < 0.0f) {
    return false;
  }

  float4 tile_info = texelFetch(map, int2(int(tile), 1), 0);

  co = float3(((co.xy - tile_pos) * tile_info.zw) + tile_info.xy, tile_layer);
  return true;
}

void main()
{
  float4 mask;
  bool tile_missing = false;

  if (is_image_tile) {
    float3 uv_coords = float3(uv_interp, 0.0f);
    if (tile_lookup(uv_coords, mask_mapping)) {
      mask = float4(texture_read_as_srgb(mask_tiles, mask_premultiplied, uv_coords).rgb, 1.0f);
    }
    else {
      mask = float4(0.0f);
      tile_missing = true;
    }
  }
  else {
    mask = float4(texture_read_as_srgb(mask_image, mask_premultiplied, uv_interp).rgb, 1.0f);
  }

  if (!tile_missing) {
    if (mask_invert_stencil) {
      mask.rgb = 1.0f - mask.rgb;
    }
    float mask_step = smoothstep(0.0f, 3.0f, mask.r + mask.g + mask.b);
    mask.rgb *= mask_color;
    mask.a = mask_step * opacity;
  }

  frag_color = mask;
}
