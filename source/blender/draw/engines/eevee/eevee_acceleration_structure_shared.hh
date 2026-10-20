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

#ifndef GPU_SHADER
}  // namespace blender::eevee
#endif
