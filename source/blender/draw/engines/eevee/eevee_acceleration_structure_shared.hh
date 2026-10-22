/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 *
 * Shared code between host and client code-bases.
 */

#pragma once

#include "GPU_shader_shared_utils.hh"

#ifndef GPU_SHADER
namespace blender::eevee {
#endif

enum [[host_shared]] RayQueryVisibilityMask : uint32_t {
  RAY_QUERY_VISIBILITY_NONE = 0u,
  RAY_QUERY_VISIBILITY_RAYCAST = 1u << 0u,
};
#ifndef GPU_SHADER
ENUM_OPERATORS(RayQueryVisibilityMask)
#endif

enum [[host_shared]] NormalFormat : uint32_t {
  NORMAL_FORMAT_NONE = 0u,
  NORMAL_FORMAT_SNORM_10_10_10_2 = 1u,
  NORMAL_FORMAT_SNORM_16_16_16_16 = 2u,
  NORMAL_FORMAT_SFLOAT_32_32_32 = 3u,
};

/** Per mesh info, indexed by the instance custom index. */
struct [[host_shared]] RayQueryMeshInfo {
  enum NormalFormat normal_format;
  bool32_t index_is_32bit;
  uint index_base;
  uint _pad0;
};

#ifndef GPU_SHADER
}  // namespace blender::eevee
#endif
