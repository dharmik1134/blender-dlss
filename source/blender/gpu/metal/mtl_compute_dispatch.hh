/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <Metal/Metal.h>
#include <TargetConditionals.h>
#include <numeric>

namespace blender::gpu {

inline void mtl_dispatch_threads(id<MTLComputeCommandEncoder> encoder, MTLSize grid, MTLSize group)
{
  if (grid.width == 0 || grid.height == 0 || grid.depth == 0) {
    return;
  }
#if TARGET_OS_SIMULATOR
  /* The simulator does not support non-uniform threadgroups. Choose divisors
   * of the grid so kernels without bounds checks still execute exactly once
   * per element, with no padded threads accessing beyond their buffers. */
  group.width = std::gcd(grid.width, group.width);
  group.height = std::gcd(grid.height, group.height);
  group.depth = std::gcd(grid.depth, group.depth);
  [encoder dispatchThreadgroups:MTLSizeMake(grid.width / group.width,
                                            grid.height / group.height,
                                            grid.depth / group.depth)
          threadsPerThreadgroup:group];
#else
  [encoder dispatchThreads:grid threadsPerThreadgroup:group];
#endif
}

}  // namespace blender::gpu
