/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_structure_of_array_span.hh"

namespace blender {

template<int64_t Size, typename... SoaTypes>
inline auto to_fixed_soa_array_tuple(TypeSequence<SoaTypes...> /*types*/)
{
  return std::tuple<std::array<SoaTypes, Size>...>();
}

template<typename T, int64_t Capacity>
  requires supports_soa_conversion<T>
class FixedSoaArrays : public SoaReadMixin<FixedSoaArrays<T, Capacity>, T>,
                       public SoaWriteMixin<FixedSoaArrays<T, Capacity>, T> {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<T>;
  using SoaArrayTuple = decltype(to_fixed_soa_array_tuple<Capacity>(SoaTypeSequence()));
  using ConstPointerTuple = decltype(to_soa_const_pointer_tuple(SoaTypeSequence()));
  using MutablePointerTuple = decltype(to_soa_pointer_tuple(SoaTypeSequence()));

  SoaArrayTuple arrays_;

 public:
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

  template<int64_t I> const SoaTypeSequence::template at_index<I> *data() const
  {
    return std::get<I>(arrays_).data();
  }

  template<int64_t I> SoaTypeSequence::template at_index<I> *data()
  {
    return std::get<I>(arrays_).data();
  }

  ConstPointerTuple data() const
  {
    return [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      return ConstPointerTuple(std::get<I>(arrays_).data()...);
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  MutablePointerTuple data()
  {
    return [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      return MutablePointerTuple(std::get<I>(arrays_).data()...);
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  SoaSpans<T> as_span(const int64_t size) const
  {
    BLI_assert(size >= 0);
    BLI_assert(size <= Capacity);
    return [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      return SoaSpans<T>(size, this->template data<I>()...);
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  MutableSoaSpans<T> as_mutable_span(const int64_t size)
  {
    BLI_assert(size >= 0);
    BLI_assert(size <= Capacity);
    return [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      return MutableSoaSpans<T>(size, this->template data<I>()...);
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  operator SoaSpans<T>() const
  {
    return this->as_span(Capacity);
  }

  operator MutableSoaSpans<T>()
  {
    return this->as_mutable_span(Capacity);
  }
};

template<typename T> constexpr bool is_FixedSoaArrays_v = false;
template<typename T, int64_t Capacity>
constexpr bool is_FixedSoaArrays_v<FixedSoaArrays<T, Capacity>> = true;

template<typename T, int64_t Capacity>
SoaSpans(const FixedSoaArrays<T, Capacity> &) -> SoaSpans<T>;
template<typename T, int64_t Capacity>
MutableSoaSpans(FixedSoaArrays<T, Capacity> &) -> MutableSoaSpans<T>;

}  // namespace blender
