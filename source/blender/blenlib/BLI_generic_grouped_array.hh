/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup bli
 *
 * Containers for "many small arrays with a generic type", i.e. one group of values for every
 * index. The storage is a single flat data array split into groups by an #OffsetIndices array.
 * That's the same layout the rest of Blender uses for grouped data (mesh face corners, curve
 * points, ...), so the values of all groups can be processed with a single loop, and a group can
 * be passed around as a plain #GSpan.
 *
 * These are the generic counterparts of #GroupedSpan. #GVVectorArray provides virtual access to
 * this and other storage layouts.
 */

#include "BLI_array.hh"
#include "BLI_generic_array.hh"
#include "BLI_generic_span.hh"
#include "BLI_offset_indices.hh"

namespace blender {

/**
 * A non-owning reference to grouped data. Generic version of #GroupedSpan.
 *
 * \note Unlike #GroupedSpan, the offsets are only required to be valid indices into #data, not to
 * cover all of it. That makes #slice free: it only slices the offsets, while the data span keeps
 * referencing the full array.
 */
struct GGroupedSpan {
  OffsetIndices<int> offsets;
  GSpan data;

  GGroupedSpan() = default;
  GGroupedSpan(const OffsetIndices<int> offsets, const GSpan data) : offsets(offsets), data(data)
  {
    BLI_assert(offsets.data().is_empty() || offsets.data().last() <= data.size());
  }

  const CPPType &type() const
  {
    return data.type();
  }

  int64_t size() const
  {
    return offsets.size();
  }

  bool is_empty() const
  {
    return offsets.is_empty();
  }

  IndexRange index_range() const
  {
    return offsets.index_range();
  }

  GSpan operator[](const int64_t index) const
  {
    return data.slice(offsets[index]);
  }

  /**
   * Slice the groups. The data span is not sliced, because the offsets keep indexing into the
   * original data. This makes slicing free.
   */
  GGroupedSpan slice(const IndexRange range) const
  {
    return GGroupedSpan(offsets.slice(range), data);
  }
};

/**
 * Owning storage for one group of values per index. Because the flat data array can only be
 * allocated once all group sizes are known, this is filled in two steps:
 * 1. #initialize_sizes with the size of every group. This allocates the data array.
 * 2. Construct the values in the returned buffer, in any order.
 */
class GGroupedArray : NonCopyable, NonMovable {
 private:
  const CPPType &type_;
  /** Has `size_ + 1` elements once #initialize_sizes has been called, otherwise empty. */
  Array<int> offsets_;
  GArray<> data_;
  int64_t size_;

 public:
  GGroupedArray(const CPPType &type, const int64_t size) : type_(type), data_(type), size_(size)
  {
    BLI_assert(size >= 0);
  }

  const CPPType &type() const
  {
    return type_;
  }

  int64_t size() const
  {
    return size_;
  }

  bool is_empty() const
  {
    return size_ == 0;
  }

  IndexRange index_range() const
  {
    return IndexRange(size_);
  }

  bool is_initialized() const
  {
    return !offsets_.is_empty();
  }

  /**
   * Set the size of every group and allocate the data array. Groups that are not written by the
   * caller are expected to have a size of zero.
   *
   * \return The uninitialized flat data buffer that the values have to be constructed in. Use
   * #offsets to find the range that belongs to each group.
   */
  GMutableSpan initialize_sizes(Span<int> sizes);

  /**
   * Set the size of every group to zero. Convenience for functions that don't output anything.
   */
  GMutableSpan initialize_empty();

  OffsetIndices<int> offsets() const
  {
    BLI_assert(this->is_initialized());
    return OffsetIndices<int>(offsets_.as_span());
  }

  GSpan data() const
  {
    BLI_assert(this->is_initialized());
    return data_.as_span();
  }

  GMutableSpan data_for_write()
  {
    BLI_assert(this->is_initialized());
    return data_.as_mutable_span();
  }

  /**
   * Take ownership of the flat data array, leaving this uninitialized again. The offsets are lost,
   * so this is mainly useful when there is only a single group.
   */
  GArray<> extract_data();

  GGroupedSpan as_span() const
  {
    return GGroupedSpan(this->offsets(), this->data());
  }

  GSpan operator[](const int64_t index) const
  {
    return this->as_span()[index];
  }

  GMutableSpan operator[](const int64_t index)
  {
    BLI_assert(this->is_initialized());
    return data_.as_mutable_span().slice(this->offsets()[index]);
  }
};

}  // namespace blender
