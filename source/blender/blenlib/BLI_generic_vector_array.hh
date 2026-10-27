/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup bli
 *
 * A #GVectorArray is a container for a fixed number of vectors with a generic data type. Its main
 * use case is to store many small vectors with few separate allocations.
 *
 * The values of all vectors are stored in a single flat data array split into groups by an
 * #OffsetIndices array, the same layout used elsewhere for grouped data. The values of all
 * vectors can be processed with a single loop, and a vector can be passed around as a plain
 * #GSpan. The downside is that the vectors can't grow after the data array has been allocated, so
 * all sizes have to be known up front.
 *
 * Storing the offsets is optional. When all vectors have the same size, the offsets are implied by
 * that size.
 */

#include <variant>

#include "BLI_array.hh"
#include "BLI_generic_array.hh"
#include "BLI_generic_span.hh"
#include "BLI_implicit_sharing_ptr.hh"
#include "BLI_index_mask_fwd.hh"
#include "BLI_offset_indices.hh"

namespace blender {

/**
 * A non-owning reference to grouped data. Generic version of #GroupedSpan.
 *
 * The group sizes are either stored as offsets, or implied by a group size that is the same for
 * all groups. Use #group_range to access a group without having to care which of the two it is.
 *
 * \note Unlike #GroupedSpan, the offsets are only required to be valid indices into #data, not to
 * cover all of it. That makes #slice free: it only slices the offsets, while the data span keeps
 * referencing the full array.
 */
class GGroupedSpan {
 private:
  /** Either the size shared by all groups, or the offsets of the individual groups. */
  std::variant<int, OffsetIndices<int>> groups_;
  /** The number of groups. Same as `offsets().size()` when the offsets are stored. */
  int64_t size_ = 0;
  GSpan data_;
  /** Optional, non-owning. Allows other arrays to share the offsets instead of copying them. */
  const ImplicitSharingInfo *offsets_sharing_info_ = nullptr;

 public:
  GGroupedSpan() = default;

  GGroupedSpan(const OffsetIndices<int> offsets,
               const GSpan data,
               const ImplicitSharingInfo *offsets_sharing_info = nullptr)
      : groups_(offsets),
        size_(offsets.size()),
        data_(data),
        offsets_sharing_info_(offsets_sharing_info)
  {
    BLI_assert(offsets.data().is_empty() || offsets.data().last() <= data.size());
  }

  /** All groups have the same size, so the offsets don't have to be stored. */
  GGroupedSpan(const int group_size, const int64_t size, const GSpan data)
      : groups_(group_size), size_(size), data_(data)
  {
    BLI_assert(group_size >= 0);
    BLI_assert(size >= 0);
    BLI_assert(size * group_size <= data.size());
  }

  const CPPType &type() const
  {
    return data_.type();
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

  /** True when all groups have the same size and the offsets are not stored. */
  bool has_constant_group_size() const
  {
    return std::holds_alternative<int>(groups_);
  }

  /** The size shared by all groups. Only valid when #has_constant_group_size is true. */
  int constant_group_size() const
  {
    return std::get<int>(groups_);
  }

  /** Only valid when #has_constant_group_size is false. */
  OffsetIndices<int> offsets() const
  {
    return std::get<OffsetIndices<int>>(groups_);
  }

  /** Owns the memory of #offsets, if it is implicitly shared. May be null. */
  const ImplicitSharingInfo *offsets_sharing_info() const
  {
    return offsets_sharing_info_;
  }

  /** The range that the group occupies in #data. */
  IndexRange group_range(const int64_t index) const
  {
    BLI_assert(index >= 0);
    BLI_assert(index < size_);
    if (const int *group_size = std::get_if<int>(&groups_)) {
      return IndexRange(index * *group_size, *group_size);
    }
    return std::get<OffsetIndices<int>>(groups_)[index];
  }

  const GSpan &data() const
  {
    return data_;
  }

  GSpan operator[](const int64_t index) const
  {
    return data_.slice(this->group_range(index));
  }

  /**
   * Slice the groups. When the offsets are stored, the data span is not sliced, because the
   * offsets keep indexing into the original data. This makes slicing free.
   */
  GGroupedSpan slice(const IndexRange range) const
  {
    BLI_assert(range.is_empty() || range.last() < size_);
    if (const int *group_size = std::get_if<int>(&groups_)) {
      /* The group ranges are derived from the index, so the data has to be sliced instead. */
      return GGroupedSpan(*group_size,
                          range.size(),
                          data_.slice(range.start() * *group_size, range.size() * *group_size));
    }
    return GGroupedSpan(
        std::get<OffsetIndices<int>>(groups_).slice(range), data_, offsets_sharing_info_);
  }
};

/**
 * An array of vectors containing elements of a generic type. Because the flat data array can only
 * be allocated once all vector sizes are known, this is filled in two steps:
 * 1. #init_sizes or #init_constant_size. This allocates the data array.
 * 2. Construct the values in the returned buffer, in any order.
 */
class GVectorArray : NonCopyable, NonMovable {
 private:
  const CPPType &type_;
  int64_t size_;
  /**
   * Offsets of the individual groups (`size_ + 1` elements). They are implicitly shared, so that
   * arrays with the same group sizes don't need separate copies, see #init_same_sizes.
   */
  struct SharedOffsets {
    ImplicitSharingPtr<> sharing_info;
    Span<int> offsets;
  };
  /**
   * Either the size shared by all groups, or the offsets of the individual groups. Stays
   * #std::monostate until one of the `init_` methods is called.
   */
  std::variant<std::monostate, int, SharedOffsets> groups_;
  GArray<> data_;

 public:
  GVectorArray(const CPPType &type, const int64_t size) : type_(type), size_(size), data_(type)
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
    return !std::holds_alternative<std::monostate>(groups_);
  }

  /**
   * Set the size of every group and allocate the data array. Groups that are not written by the
   * caller are expected to have a size of zero.
   *
   * \return The uninitialized flat data buffer that the values have to be constructed in. Use
   * #as_span to find the range that belongs to each group.
   */
  GMutableSpan init_sizes(Span<int> sizes);

  /**
   * Same as #init_sizes, but every group gets the same size. The offsets are implied by that
   * size and are not stored, which is significantly cheaper than building them, especially for
   * small groups.
   *
   * \note All groups have to be constructed by the caller, not just some of them.
   */
  GMutableSpan init_constant_size(int group_size);

  /**
   * Set the size of the groups selected by \a mask to \a group_size, and the size of all others to
   * zero. When the mask selects every group, the offsets don't have to be stored at all.
   */
  GMutableSpan init_constant_size(int group_size, const IndexMask &mask);

  /**
   * Give every group the same size as the corresponding group in \a groups. This is cheaper than
   * #init_sizes, because existing offsets are reused. When they are implicitly shared, they are
   * not even copied.
   */
  GMutableSpan init_same_sizes(const GGroupedSpan &groups);

  /**
   * Set the size of every group to zero. Convenience for functions that don't output anything.
   */
  GMutableSpan init_empty()
  {
    return this->init_constant_size(0);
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
   * Take ownership of the flat data array, leaving this uninitialized again. The group sizes are
   * lost, so this is mainly useful when there is only a single group.
   */
  GArray<> extract_data();

  GGroupedSpan as_span() const
  {
    BLI_assert(this->is_initialized());
    if (const int *group_size = std::get_if<int>(&groups_)) {
      return GGroupedSpan(*group_size, size_, data_.as_span());
    }
    const SharedOffsets &shared = std::get<SharedOffsets>(groups_);
    return GGroupedSpan(
        OffsetIndices<int>(shared.offsets), data_.as_span(), shared.sharing_info.get());
  }

  GSpan operator[](const int64_t index) const
  {
    return this->as_span()[index];
  }

  GMutableSpan operator[](const int64_t index)
  {
    return data_.as_mutable_span().slice(this->as_span().group_range(index));
  }
};

}  // namespace blender
