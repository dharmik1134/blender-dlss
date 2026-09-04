/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bli
 */

#include "BLI_generic_virtual_vector_array.hh"

namespace blender {

int64_t GVVectorArray_For_GGroupedSpan::get_vector_size_impl(const int64_t index) const
{
  return grouped_.group_range(index).size();
}

GSpan GVVectorArray_For_GGroupedSpan::get_vector_impl(const int64_t index) const
{
  return grouped_[index];
}

CommonVVectorArrayInfo GVVectorArray_For_GGroupedSpan::common_info_impl() const
{
  return {CommonVVectorArrayInfo::Type::GroupedSpan, true, &grouped_};
}

int64_t GVVectorArray_For_SingleGSpan::get_vector_size_impl(const int64_t /*index*/) const
{
  return values_.size();
}

GSpan GVVectorArray_For_SingleGSpan::get_vector_impl(const int64_t /*index*/) const
{
  return values_;
}

CommonVVectorArrayInfo GVVectorArray_For_SingleGSpan::common_info_impl() const
{
  return {CommonVVectorArrayInfo::Type::Single, true, &values_};
}

GVVectorArray_For_SlicedGVVectorArray::GVVectorArray_For_SlicedGVVectorArray(
    const GVVectorArray &data, const IndexRange range)
    : GVVectorArray(data.type(), range.size()), data_(data), offset_(range.start())
{
  BLI_assert(range.one_after_last() <= data.size());
  const CommonVVectorArrayInfo info = data.common_info();
  if (info.type == CommonVVectorArrayInfo::Type::GroupedSpan) {
    /* Slicing the offsets is enough, because they keep indexing into the same flat array. */
    sliced_grouped_ = info.grouped_span().slice(range);
  }
}

int64_t GVVectorArray_For_SlicedGVVectorArray::get_vector_size_impl(const int64_t index) const
{
  return data_.get_vector_size(index + offset_);
}

GSpan GVVectorArray_For_SlicedGVVectorArray::get_vector_impl(const int64_t index) const
{
  return data_[index + offset_];
}

CommonVVectorArrayInfo GVVectorArray_For_SlicedGVVectorArray::common_info_impl() const
{
  const CommonVVectorArrayInfo info = data_.common_info();
  switch (info.type) {
    case CommonVVectorArrayInfo::Type::GroupedSpan:
      return {CommonVVectorArrayInfo::Type::GroupedSpan, true, &sliced_grouped_};
    case CommonVVectorArrayInfo::Type::Single:
      /* The same vector is used for every index, so slicing does not change it. */
      return info;
    case CommonVVectorArrayInfo::Type::Any:
      return {};
  }
  return {};
}

}  // namespace blender
