/* SPDX-FileCopyrightText: 2025 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

/* Common utilities for various geometry type intersections. */

#pragma once

#include "kernel/globals.h"
#include "kernel/sample/lcg.h"

CCL_NAMESPACE_BEGIN

/* For an intersection with the given distance isect_t from the ray origin, increase the number
 * of hits (when needed) and return an index within local_isect->hits where the intersection is to
 * be stored. If the return value -1, then the intersection is to be ignored (nothing is to be
 * written to the local_isect->hits, and the intersection test function is to return false.
 *
 * The LocalIntersections is a templated type, allowing different types that implement similar data
 * layout to be passed here. This is needed for the MetalRT, where it is not possible to access the
 * pointer to actual LocalIntersections from the git function. */
#ifdef __BVH_LOCAL__
template<class LocalIntersections>
ccl_device_forceinline int local_intersect_get_record_index(
    ccl_private LocalIntersections *local_isects,
    const float isect_t,
    ccl_private uint *lcg_state,
    const int max_hits)
{
  if (lcg_state) {
    /* Record up to max_hits intersections. */
    for (int i = min(max_hits, int(local_isects->num_hits)) - 1; i >= 0; --i) {
      if (local_isects->hits[i].t == isect_t) {
        return -1;
      }
    }

    local_isects->num_hits++;

    int hit;
    if (local_isects->num_hits <= max_hits) {
      hit = local_isects->num_hits - 1;
    }
    else {
      /* Reservoir sampling: if we are at the maximum number of hits, randomly replace element or
       * skip it. */
      hit = lcg_step_uint(lcg_state) % local_isects->num_hits;
      if (hit >= max_hits) {
        return -1;
      }
    }
    return hit;
  }

  /* Record closest intersection only. */
  if (local_isects->num_hits && isect_t > local_isects->hits[0].t) {
    return -1;
  }
  local_isects->num_hits = 1;
  return 0;
}

#  if defined(__KERNEL_METALRT__)
template<class LocalIntersections>
ccl_device_forceinline int local_intersect_get_record_index(
    ccl_private LocalIntersections *local_isects,
    const float isect_t,
    ray_data uint *lcg_state,
    const int max_hits)
{
  uint lcg_state_private = lcg_state ? *lcg_state : 0;
  const int hit_index = local_intersect_get_record_index(
      local_isects, isect_t, lcg_state ? &lcg_state_private : nullptr, max_hits);
  if (lcg_state) {
    *lcg_state = lcg_state_private;
  }
  return hit_index;
}
#  endif

#endif /* __BVH_LOCAL__ */

CCL_NAMESPACE_END
