/* SPDX-FileCopyrightText: 2022-2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "eevee_geom_types_lib.bsl.hh"

/* -------------------------------------------------------------------- */
/** \name Light
 *
 * Light has no attributes other than UV.
 * \{ */

float3 attr_load_orco(LightPoint /*point*/, float4 /*orco*/, int /*index*/)
{
  return float3(0.5f, 0.5f, 0.0f);
}
float4 attr_load_tangent(LightPoint /*point*/, float4 /*tangent*/, int /*index*/)
{
  return float4(0);
}
float4 attr_load_float4(LightPoint /*point*/, float4 /*attr*/, int /*index*/)
{
  return float4(0);
}
float3 attr_load_float3(LightPoint /*point*/, float3 /*attr*/, int /*index*/)
{
  return float3(0);
}
float2 attr_load_float2(LightPoint /*point*/, float2 /*attr*/, int /*index*/)
{
  return float2(0);
}
float attr_load_float(LightPoint /*point*/, float /*attr*/, int /*index*/)
{
  return 0.0f;
}
float4 attr_load_color(LightPoint /*point*/, float4 /*attr*/, int /*index*/)
{
  return float4(0);
}
float3 attr_load_uv(LightPoint /*point*/, float3 /*attr*/, int /*index*/)
{
  return float3(0);
}

/** \} */
