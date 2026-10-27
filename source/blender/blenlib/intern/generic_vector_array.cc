/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bli
 */

#include "BLI_generic_vector_array.hh"
#include "BLI_index_mask.hh"

namespace blender {

GMutableSpan GVectorArray::init_sizes(const Span<int> sizes)
{
  BLI_assert(!this->is_initialized());
  BLI_assert(sizes.size() == size_);
  Array<int> offsets_data(size_ + 1);
  offsets_data.as_mutable_span().drop_back(1).copy_from(sizes);
  const OffsetIndices<int> offsets = offset_indices::accumulate_counts_to_offsets(offsets_data);
  data_ = GArray<>(type_, offsets.total_size(), NoInitialization{});
  groups_ = std::move(offsets_data);
  return data_.as_mutable_span();
}

GMutableSpan GVectorArray::init_constant_size(const int group_size)
{
  BLI_assert(!this->is_initialized());
  BLI_assert(group_size >= 0);
  data_ = GArray<>(type_, size_ * group_size, NoInitialization{});
  groups_ = group_size;
  return data_.as_mutable_span();
}

GMutableSpan GVectorArray::init_same_sizes(const GGroupedSpan &groups)
{
  BLI_assert(groups.size() == size_);
  if (groups.has_constant_group_size()) {
    return this->init_constant_size(groups.constant_group_size());
  }
  BLI_assert(!this->is_initialized());
  const Span<int> src_offsets = groups.offsets().data();
  if (src_offsets.is_empty()) {
    return this->init_empty();
  }
  /* The offsets of a sliced #GGroupedSpan don't have to start at zero. */
  const int start = src_offsets.first();
  Array<int> offsets_data(src_offsets.size());
  for (const int i : src_offsets.index_range()) {
    offsets_data[i] = src_offsets[i] - start;
  }
  data_ = GArray<>(type_, offsets_data.last(), NoInitialization{});
  groups_ = std::move(offsets_data);
  return data_.as_mutable_span();
}

GMutableSpan GVectorArray::init_constant_size(const int group_size, const IndexMask &mask)
{
  BLI_assert(mask.min_array_size() <= size_);
  if (mask.size() == size_) {
    /* Every group is written, so no group has a size of zero and the offsets are redundant. */
    return this->init_constant_size(group_size);
  }
  Array<int> sizes(size_, 0);
  index_mask::masked_fill(sizes.as_mutable_span(), group_size, mask);
  return this->init_sizes(sizes);
}

GArray<> GVectorArray::extract_data()
{
  BLI_assert(this->is_initialized());
  groups_ = std::monostate{};
  return std::move(data_);
}

}  // namespace blender
