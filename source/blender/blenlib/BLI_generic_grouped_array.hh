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
 * These are the generic counterparts of #GroupedSpan and are used by the multi-function system to
 * pass a variable number of values per index between functions.
 */

#include <variant>

#include "BLI_array.hh"
#include "BLI_generic_array.hh"
#include "BLI_generic_span.hh"
#include "BLI_index_mask.hh"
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

/**
 * Read-only access to one group of values per index. Besides actual grouped data, this can also
 * store a single group that is used for every index, which is the equivalent of a single value in
 * #GVArray.
 *
 * This is a value type without virtual methods, so it can be copied and sliced cheaply. It does
 * not own the data it references.
 */
class GVGroupedArray {
 private:
  struct SingleGroup {
    GSpan values;
    int64_t size;
  };
  std::variant<GGroupedSpan, SingleGroup> data_;

 public:
  GVGroupedArray(const GGroupedSpan grouped) : data_(grouped) {}

  /** The same group of values is used for every one of the `size` indices. */
  GVGroupedArray(const GSpan values, const int64_t size) : data_(SingleGroup{values, size}) {}

  /** An empty group for every one of the `size` indices. */
  static GVGroupedArray from_empty(const CPPType &type, const int64_t size)
  {
    return GVGroupedArray(GSpan(type), size);
  }

  const CPPType &type() const
  {
    if (const auto *grouped = std::get_if<GGroupedSpan>(&data_)) {
      return grouped->type();
    }
    return std::get<SingleGroup>(data_).values.type();
  }

  int64_t size() const
  {
    if (const auto *grouped = std::get_if<GGroupedSpan>(&data_)) {
      return grouped->size();
    }
    return std::get<SingleGroup>(data_).size;
  }

  bool is_empty() const
  {
    return this->size() == 0;
  }

  IndexRange index_range() const
  {
    return IndexRange(this->size());
  }

  /** True when the same group is used at every index. */
  bool is_single_group() const
  {
    return std::holds_alternative<SingleGroup>(data_);
  }

  /** Only valid if #is_single_group returns true. */
  GSpan get_single_group() const
  {
    return std::get<SingleGroup>(data_).values;
  }

  /** Only valid if #is_single_group returns false. */
  GGroupedSpan get_grouped_span() const
  {
    return std::get<GGroupedSpan>(data_);
  }

  GSpan operator[](const int64_t index) const
  {
    BLI_assert(index >= 0);
    BLI_assert(index < this->size());
    if (const auto *grouped = std::get_if<GGroupedSpan>(&data_)) {
      return (*grouped)[index];
    }
    return std::get<SingleGroup>(data_).values;
  }

  int64_t group_size(const int64_t index) const
  {
    BLI_assert(index >= 0);
    BLI_assert(index < this->size());
    if (const auto *grouped = std::get_if<GGroupedSpan>(&data_)) {
      return grouped->offsets[index].size();
    }
    return std::get<SingleGroup>(data_).values.size();
  }

  /**
   * Write the number of values in the group at every index in the mask to \a r_sizes. Prefer this
   * over calling #group_size in a loop, because it only has to check which kind of data is stored
   * once instead of for every index.
   */
  void materialize_group_sizes(const IndexMask &mask, MutableSpan<int> r_sizes) const
  {
    if (const auto *grouped = std::get_if<GGroupedSpan>(&data_)) {
      offset_indices::copy_group_sizes(grouped->offsets, mask, r_sizes);
      return;
    }
    const int size = int(std::get<SingleGroup>(data_).values.size());
    index_mask::masked_fill(r_sizes, size, mask);
  }

  /**
   * Call \a fn with the index and the values of the group at that index, for every index in the
   * mask. Prefer this over #operator[] in a loop, because it only has to check which kind of data
   * is stored once instead of for every index.
   */
  template<typename Fn> void foreach_group(const IndexMask &mask, Fn &&fn) const
  {
    if (const auto *grouped = std::get_if<GGroupedSpan>(&data_)) {
      const OffsetIndices<int> offsets = grouped->offsets;
      const GSpan data = grouped->data;
      mask.foreach_index([&](const int64_t i) { fn(i, data.slice(offsets[i])); });
      return;
    }
    const GSpan values = std::get<SingleGroup>(data_).values;
    mask.foreach_index([&](const int64_t i) { fn(i, values); });
  }

  /**
   * Restrict this to a sub-range of the indices. This is cheap, because the flat data array does
   * not have to be sliced.
   */
  GVGroupedArray slice(const IndexRange range) const
  {
    BLI_assert(range.one_after_last() <= this->size());
    if (const auto *grouped = std::get_if<GGroupedSpan>(&data_)) {
      return GVGroupedArray(grouped->slice(range));
    }
    return GVGroupedArray(std::get<SingleGroup>(data_).values, range.size());
  }
};

/**
 * Same as #GVGroupedArray, but the type of the values is known at compile time.
 */
template<typename T> class VGroupedArray {
 private:
  GVGroupedArray data_;

 public:
  VGroupedArray(GVGroupedArray data) : data_(std::move(data))
  {
    BLI_assert(data_.type().template is<T>());
  }

  int64_t size() const
  {
    return data_.size();
  }

  IndexRange index_range() const
  {
    return data_.index_range();
  }

  bool is_single_group() const
  {
    return data_.is_single_group();
  }

  Span<T> operator[](const int64_t index) const
  {
    return data_[index].template typed<T>();
  }

  int64_t group_size(const int64_t index) const
  {
    return data_.group_size(index);
  }

  /** Same as #GVGroupedArray::materialize_group_sizes. */
  void materialize_group_sizes(const IndexMask &mask, MutableSpan<int> r_sizes) const
  {
    data_.materialize_group_sizes(mask, r_sizes);
  }

  /** Same as #GVGroupedArray::foreach_group, but with typed values. */
  template<typename Fn> void foreach_group(const IndexMask &mask, Fn &&fn) const
  {
    data_.foreach_group(
        mask, [&](const int64_t i, const GSpan values) { fn(i, values.template typed<T>()); });
  }
};

}  // namespace blender
