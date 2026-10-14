/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_color_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_parameter_pack_utils.hh"

namespace blender {

template<typename T, int Size>
inline std::array<T, Size> to_soa_components(const VecBase<T, Size> &vec)
{
  auto to_array = [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
    return std::array<T, Size>{vec[I]...};
  };
  return to_array(std::make_index_sequence<Size>());
}

template<typename ChannelStorageType, eSpace Space, eAlpha Alpha>
inline std::array<ChannelStorageType, 4> to_soa_components(
    const ColorRGBA<ChannelStorageType, Space, Alpha> &color)
{
  return {color.r, color.g, color.b, color.a};
}

template<typename T>
constexpr bool supports_soa_conversion = std::is_trivial_v<T> &&
                                         requires(const T &value) { to_soa_components(value); };

template<typename T, typename... Args> inline T struct_from_soa_components(Args &&...args)
{
  return T{args...};
}

namespace detail {
template<typename T> inline auto to_soa_type_sequence()
{
  using SoaTupleLike = decltype(to_soa_components(std::declval<T>()));
  constexpr size_t components_num = std::tuple_size<SoaTupleLike>();
  auto fn = []<size_t... I>(std::index_sequence<I...> /*indices*/) {
    return TypeSequence<std::tuple_element_t<I, SoaTupleLike>...>();
  };
  return fn(std::make_index_sequence<components_num>());
}
}  // namespace detail

template<typename T> using to_soa_type_sequence_t = decltype(detail::to_soa_type_sequence<T>());

namespace detail {
template<int64_t Size, typename... SoaTypes>
inline auto to_fixed_soa_array_tuple(TypeSequence<SoaTypes...> /*types*/)
{
  return std::tuple<std::array<SoaTypes, Size>...>();
}

}  // namespace detail

template<typename T, int64_t MaxSize>
  requires supports_soa_conversion<T>
class FixedSoaArrays {
 private:
  using SoaTypeSequence = to_soa_type_sequence_t<T>;
  using SoaArrayTuple = decltype(detail::to_fixed_soa_array_tuple<MaxSize>(SoaTypeSequence()));
  static constexpr auto soa_index_sequence = std::make_index_sequence<SoaTypeSequence::size()>();

  SoaArrayTuple arrays_;

  template<size_t... I>
  void set_impl(std::index_sequence<I...> /*indices*/, const int64_t i, const T &value)
  {
    auto soa_components = to_soa_components(value);
    ((std::get<I>(arrays_)[i] = std::get<I>(soa_components)), ...);
  }

  template<size_t... I> T get_impl(std::index_sequence<I...> /*indices*/, const int64_t i) const
  {
    return struct_from_soa_components<T>(std::get<I>(arrays_)[i]...);
  }

  template<size_t... I>
  void fill_impl(std::index_sequence<I...> /*indices*/, const T &value, const int64_t size)
  {
    auto soa_components = to_soa_components(value);
    (
        [&]() {
          const auto &component = std::get<I>(soa_components);
          auto *buffer = std::get<I>(arrays_).data();
          std::fill_n(buffer, size, component);
        }(),
        ...);
  }

 public:
  void set(const int64_t i, const T &value)
  {
    this->set_impl(soa_index_sequence, i, value);
  }

  void set_multiple(const T *values, const int64_t size)
  {
    BLI_assert(size <= MaxSize);
    for (int64_t i = 0; i < size; i++) {
      const T &value = values[i];
      this->set_impl(soa_index_sequence, i, value);
    }
  }

  void fill(const T &value, const int64_t size)
  {
    this->fill_impl(soa_index_sequence, value, size);
  }

  T get(const int64_t i) const
  {
    return this->get_impl(soa_index_sequence, i);
  }

  void get_multiple(T *r_values, const int64_t size) const
  {
    BLI_assert(size <= MaxSize);
    for (int64_t i = 0; i < size; i++) {
      r_values[i] = this->get_impl(soa_index_sequence, i);
    }
  }

  template<int64_t I> const SoaTypeSequence::template at_index<I> *buffer() const
  {
    return std::get<I>(arrays_).data();
  }

  template<int64_t I> SoaTypeSequence::template at_index<I> *buffer()
  {
    return std::get<I>(arrays_).data();
  }
};

template<typename T> constexpr bool is_FixedSoaArrays_v = false;
template<typename T, int64_t MaxSize>
constexpr bool is_FixedSoaArrays_v<FixedSoaArrays<T, MaxSize>> = true;

}  // namespace blender
