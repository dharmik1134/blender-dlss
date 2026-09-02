/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup bli
 *
 * A generic virtual vector array provides a vector of values for every index, without exposing how
 * those vectors are stored. This is the counterpart of #GVArray for the case where the number of
 * values per index is not fixed.
 *
 * Like #GVArray, accessing many indices through the virtual interface is slower than working on
 * the underlying storage directly. #GVVectorArray::common_info allows callers to detect the common
 * cases and take a faster path for them.
 */

#include "BLI_generic_grouped_array.hh"
#include "BLI_generic_span.hh"
#include "BLI_index_range.hh"

namespace blender {

/**
 * Describes the storage of a #GVVectorArray, so that callers can avoid the virtual method calls in
 * the most common cases. This is the counterpart of #CommonVArrayInfo.
 */
struct CommonVVectorArrayInfo {
  enum class Type : uint8_t {
    /* Is not one of the common special types below. */
    Any,
    /* All vectors are stored in one flat array, split by offsets. #data is a #GGroupedSpan. */
    GroupedSpan,
    /* The same vector is used for every index. #data is a #GSpan. */
    Single,
  };

  Type type = Type::Any;

  /** True when the #data becomes a dangling pointer when the virtual vector array is destructed.
   */
  bool may_have_ownership = true;

  /** Points either to nothing, a #GGroupedSpan or a #GSpan, depending on #type. */
  const void *data = nullptr;

  CommonVVectorArrayInfo() = default;
  CommonVVectorArrayInfo(const Type type, const bool may_have_ownership, const void *data)
      : type(type), may_have_ownership(may_have_ownership), data(data)
  {
  }

  /** Only valid when #type is #Type::GroupedSpan. */
  const GGroupedSpan &grouped_span() const
  {
    BLI_assert(type == Type::GroupedSpan);
    return *static_cast<const GGroupedSpan *>(data);
  }

  /** Only valid when #type is #Type::Single. */
  const GSpan &single_vector() const
  {
    BLI_assert(type == Type::Single);
    return *static_cast<const GSpan *>(data);
  }
};

/**
 * A virtual vector array provides the values of a vector for every index. Sub-classes implement
 * where those values come from.
 *
 * \note Unlike #GVArray, this is used as a reference to a sub-class instead of as a value type,
 * because there is no reference counted implementation yet. Sub-classes are usually constructed in
 * a #ResourceScope that outlives their use.
 */
class GVVectorArray {
 protected:
  const CPPType *type_;
  int64_t size_;

 public:
  GVVectorArray(const CPPType &type, const int64_t size) : type_(&type), size_(size) {}

  virtual ~GVVectorArray() = default;

  const CPPType &type() const
  {
    return *type_;
  }

  /** Number of vectors, not the number of values in them. */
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

  /** Number of values in the vector at the given index. */
  int64_t get_vector_size(const int64_t index) const
  {
    BLI_assert(index >= 0);
    BLI_assert(index < size_);
    return this->get_vector_size_impl(index);
  }

  /** The values of the vector at the given index. */
  GSpan operator[](const int64_t index) const
  {
    BLI_assert(index >= 0);
    BLI_assert(index < size_);
    return this->get_vector_impl(index);
  }

  /**
   * Detect how the vectors are stored, so that a faster code path can be used for the common
   * cases. Prefer this over #operator[] and #get_vector_size when accessing many indices.
   */
  CommonVVectorArrayInfo common_info() const
  {
    return this->common_info_impl();
  }

  /** True when the same vector is used for every index. */
  bool is_single_vector() const
  {
    if (size_ == 1) {
      return true;
    }
    return this->common_info().type == CommonVVectorArrayInfo::Type::Single;
  }

 protected:
  virtual int64_t get_vector_size_impl(int64_t index) const = 0;

  virtual GSpan get_vector_impl(int64_t index) const = 0;

  virtual CommonVVectorArrayInfo common_info_impl() const
  {
    return {};
  }
};

/**
 * Same as #GVVectorArray, but the type of the values is known at compile time. This is a
 * non-owning view, not a separate implementation hierarchy.
 */
template<typename T> class VVectorArray {
 private:
  const GVVectorArray *data_;

 public:
  VVectorArray(const GVVectorArray &data) : data_(&data)
  {
    BLI_assert(data.type().template is<T>());
  }

  int64_t size() const
  {
    return data_->size();
  }

  bool is_empty() const
  {
    return data_->is_empty();
  }

  IndexRange index_range() const
  {
    return data_->index_range();
  }

  int64_t get_vector_size(const int64_t index) const
  {
    return data_->get_vector_size(index);
  }

  Span<T> operator[](const int64_t index) const
  {
    return (*data_)[index].template typed<T>();
  }

  const GVVectorArray &generic() const
  {
    return *data_;
  }

  CommonVVectorArrayInfo common_info() const
  {
    return data_->common_info();
  }
};

/** All vectors are stored in a single flat array, split by offsets. */
class GVVectorArray_For_GGroupedSpan : public GVVectorArray {
 private:
  GGroupedSpan grouped_;

 public:
  GVVectorArray_For_GGroupedSpan(const GGroupedSpan grouped)
      : GVVectorArray(grouped.type(), grouped.size()), grouped_(grouped)
  {
  }

 protected:
  int64_t get_vector_size_impl(int64_t index) const override;
  GSpan get_vector_impl(int64_t index) const override;
  CommonVVectorArrayInfo common_info_impl() const override;
};

/** The same vector is used for every index. */
class GVVectorArray_For_SingleGSpan : public GVVectorArray {
 private:
  GSpan values_;

 public:
  GVVectorArray_For_SingleGSpan(const GSpan values, const int64_t size)
      : GVVectorArray(values.type(), size), values_(values)
  {
  }

 protected:
  int64_t get_vector_size_impl(int64_t index) const override;
  GSpan get_vector_impl(int64_t index) const override;
  CommonVVectorArrayInfo common_info_impl() const override;
};

/** Only a sub-range of the indices of another virtual vector array. */
class GVVectorArray_For_SlicedGVVectorArray : public GVVectorArray {
 private:
  const GVVectorArray &data_;
  int64_t offset_;
  /** Only used when #data_ stores its vectors as a #GGroupedSpan. */
  GGroupedSpan sliced_grouped_;

 public:
  GVVectorArray_For_SlicedGVVectorArray(const GVVectorArray &data, IndexRange range);

 protected:
  int64_t get_vector_size_impl(int64_t index) const override;
  GSpan get_vector_impl(int64_t index) const override;
  CommonVVectorArrayInfo common_info_impl() const override;
};

}  // namespace blender
