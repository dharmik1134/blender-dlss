/* SPDX-FileCopyrightText: 2011-2022 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <atomic>
#include <cassert>
#include <cstddef>

CCL_NAMESPACE_BEGIN

class Stats {
 public:
  enum static_init_t { static_init = 0 };

  Stats() : mem_used(0), mem_peak(0) {}
  explicit Stats(static_init_t /*unused*/) {}

  void mem_alloc(const size_t size)
  {
    const size_t used = std::atomic_ref(mem_used).fetch_add(size) + size;

    /* Atomic max. */
    std::atomic_ref peak_ref(mem_peak);
    size_t peak = peak_ref.load();
    while (peak < used && !peak_ref.compare_exchange_weak(peak, used)) {
    }
  }

  void mem_free(const size_t size)
  {
    assert(mem_used >= size);
    std::atomic_ref(mem_used).fetch_sub(size);
  }

  size_t mem_used;
  size_t mem_peak;
};

CCL_NAMESPACE_END
