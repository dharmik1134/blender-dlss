/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bli
 */

#include "BLI_generic_grouped_array.hh"

namespace blender {

GMutableSpan GGroupedArray::initialize_sizes(const Span<int> sizes)
{
  BLI_assert(!this->is_initialized());
  BLI_assert(sizes.size() == size_);
  /* Always allocate the offsets, even when there are no groups, so that #is_initialized can use
   * the offsets being empty to mean "not initialized yet". */
  offsets_.reinitialize(size_ + 1);
  offsets_.as_mutable_span().drop_back(1).copy_from(sizes);
  const OffsetIndices<int> offsets = offset_indices::accumulate_counts_to_offsets(offsets_);
  data_ = GArray<>(type_, offsets.total_size(), NoInitialization{});
  return data_.as_mutable_span();
}

GMutableSpan GGroupedArray::initialize_empty()
{
  BLI_assert(!this->is_initialized());
  offsets_.reinitialize(size_ + 1);
  offsets_.fill(0);
  data_ = GArray<>(type_, 0, NoInitialization{});
  return data_.as_mutable_span();
}

GArray<> GGroupedArray::extract_data()
{
  BLI_assert(this->is_initialized());
  offsets_ = {};
  return std::move(data_);
}

}  // namespace blender
