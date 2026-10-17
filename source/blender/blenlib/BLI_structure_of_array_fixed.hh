/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_structure_of_array_pointer.hh"
#include "BLI_utildefines.hh"

namespace blender {

template<int64_t Size, typename... SoaTypes>
inline auto to_fixed_soa_array_tuple(TypeSequence<SoaTypes...> /*types*/)
{
  return std::tuple<std::array<SoaTypes, Size>...>();
}

template<SoaType T, int64_t Capacity>
class FixedSoaArray : public SoaReadMixin<FixedSoaArray<T, Capacity>, T>,
                      public SoaWriteMixin<FixedSoaArray<T, Capacity>, T> {
 private:
  using SoaTypeSequence = soa_type_sequence_t<T>;
  using SoaArrayTuple = decltype(to_fixed_soa_array_tuple<Capacity>(SoaTypeSequence()));
  using ConstPointerTuple = decltype(to_soa_const_pointer_tuple(SoaTypeSequence()));
  using MutablePointerTuple = decltype(to_soa_pointer_tuple(SoaTypeSequence()));

  SoaArrayTuple arrays_;

 public:
  template<int64_t I> const SoaTypeSequence::template at_index<I> *data() const
  {
    return std::get<I>(arrays_).data();
  }

  template<int64_t I> SoaTypeSequence::template at_index<I> *data()
  {
    return std::get<I>(arrays_).data();
  }

  SoaPtr<T> data() const
  {
    return [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      return SoaPtr<T>(std::get<I>(arrays_).data()...);
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  MutableSoaPtr<T> data()
  {
    return [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      return MutableSoaPtr<T>(std::get<I>(arrays_).data()...);
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  operator SoaPtr<T>() const
  {
    return this->data();
  }

  operator MutableSoaPtr<T>()
  {
    return this->data();
  }

  void assert_valid_index(const int64_t i) const
  {
    UNUSED_VARS_NDEBUG(i);
    BLI_assert(i >= 0);
    BLI_assert(i < Capacity);
  }

  void assert_valid_range(const IndexRange range) const
  {
    UNUSED_VARS_NDEBUG(range);
    BLI_assert(range.one_after_last() <= Capacity);
  }
};

template<typename T, int64_t Capacity> SoaPtr(const FixedSoaArray<T, Capacity> &) -> SoaPtr<T>;
template<typename T, int64_t Capacity>
MutableSoaPtr(FixedSoaArray<T, Capacity> &) -> MutableSoaPtr<T>;

}  // namespace blender
