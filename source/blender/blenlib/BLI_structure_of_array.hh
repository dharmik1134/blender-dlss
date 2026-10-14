/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_color_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_parameter_pack_utils.hh"

namespace blender {

void soa_transpose_float3_to_3xfloat(
    const int64_t size, const float3 *src, float *r_x, float *r_y, float *r_z);

void soa_transpose_3xfloat_to_float3(
    const int64_t size, const float *x, const float *y, const float *z, float3 *r_dst);

void soa_transpose_float4_to_4xfloat(
    const int64_t size, const float4 *src, float *r_x, float *r_y, float *r_z, float *r_w);

void soa_transpose_4xfloat_to_float4(const int64_t size,
                                     const float *x,
                                     const float *y,
                                     const float *z,
                                     const float *w,
                                     float4 *r_dst);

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

template<typename T> using to_soa_type_sequence_t = decltype(detail::to_soa_type_sequence<T>());

template<int64_t Size, typename... SoaTypes>
inline auto to_fixed_soa_array_tuple(TypeSequence<SoaTypes...> /*types*/)
{
  return std::tuple<std::array<SoaTypes, Size>...>();
}

template<typename T>
concept SoaFloat3Like = std::is_same_v<T, float3>;

template<typename T>
concept SoaFloat4Like =
    std::is_same_v<decltype(to_soa_components(std::declval<T>())), std::array<float, 4>>;

template<typename Derived, typename ValueT> class SoaReadMixin {
 private:
  using SoaTypeSequence = to_soa_type_sequence_t<ValueT>;
  static constexpr auto soa_index_sequence = std::make_index_sequence<SoaTypeSequence::size()>();

  template<size_t... I>
  ValueT get_impl(std::index_sequence<I...> /*indices*/, const int64_t i) const
  {
    const Derived &derived = static_cast<const Derived &>(*this);
    derived.assert_valid_index(i);
    return struct_from_soa_components<ValueT>(derived.template data<I>()[i]...);
  }

 public:
  ValueT get(const int64_t i) const
  {
    return this->get_impl(soa_index_sequence, i);
  }

  void get_multiple(ValueT *r_values, const int64_t size) const
  {
    const Derived &derived = static_cast<const Derived &>(*this);
    derived.assert_valid_range(IndexRange(size));
    /* TODO: Replace type-specialized transpose dispatch with a generic approach. */
    if constexpr (SoaFloat3Like<ValueT>) {
      soa_transpose_3xfloat_to_float3(size,
                                      derived.template data<0>(),
                                      derived.template data<1>(),
                                      derived.template data<2>(),
                                      r_values);
    }
    else if constexpr (SoaFloat4Like<ValueT>) {
      soa_transpose_4xfloat_to_float4(size,
                                      derived.template data<0>(),
                                      derived.template data<1>(),
                                      derived.template data<2>(),
                                      derived.template data<3>(),
                                      reinterpret_cast<float4 *>(r_values));
    }
    else {
      for (int64_t i = 0; i < size; i++) {
        r_values[i] = this->get(i);
      }
    }
  }
};

template<typename Derived, typename ValueT> class SoaWriteMixin {
 private:
  using SoaTypeSequence = to_soa_type_sequence_t<ValueT>;
  static constexpr auto soa_index_sequence = std::make_index_sequence<SoaTypeSequence::size()>();

  template<size_t... I>
  void set_impl(std::index_sequence<I...> /*indices*/, const int64_t i, const ValueT &value)
  {
    Derived &derived = static_cast<Derived &>(*this);
    derived.assert_valid_index(i);
    auto soa_components = to_soa_components(value);
    ((derived.template data<I>()[i] = std::get<I>(soa_components)), ...);
  }

  template<size_t... I>
  void fill_impl(std::index_sequence<I...> /*indices*/, const ValueT &value, const int64_t size)
  {
    Derived &derived = static_cast<Derived &>(*this);
    derived.assert_valid_range(IndexRange(size));
    auto soa_components = to_soa_components(value);
    (
        [&]() {
          const auto &component = std::get<I>(soa_components);
          std::fill_n(derived.template data<I>(), size, component);
        }(),
        ...);
  }

 public:
  void set(const int64_t i, const ValueT &value)
  {
    this->set_impl(soa_index_sequence, i, value);
  }

  void set_multiple(const ValueT *values, const int64_t size)
  {
    Derived &derived = static_cast<Derived &>(*this);
    derived.assert_valid_range(IndexRange(size));
    /* TODO: Replace type-specialized transpose dispatch with a generic approach. */
    if constexpr (SoaFloat3Like<ValueT>) {
      soa_transpose_float3_to_3xfloat(size,
                                      values,
                                      derived.template data<0>(),
                                      derived.template data<1>(),
                                      derived.template data<2>());
    }
    else if constexpr (SoaFloat4Like<ValueT>) {
      soa_transpose_float4_to_4xfloat(size,
                                      reinterpret_cast<const float4 *>(values),
                                      derived.template data<0>(),
                                      derived.template data<1>(),
                                      derived.template data<2>(),
                                      derived.template data<3>());
    }
    else {
      for (int64_t i = 0; i < size; i++) {
        this->set_impl(soa_index_sequence, i, values[i]);
      }
    }
  }

  void fill(const ValueT &value, const int64_t size)
  {
    this->fill_impl(soa_index_sequence, value, size);
  }
};

}  // namespace detail

template<typename T, int64_t Capacity>
  requires supports_soa_conversion<T>
class FixedSoaArrays : public detail::SoaReadMixin<FixedSoaArrays<T, Capacity>, T>,
                       public detail::SoaWriteMixin<FixedSoaArrays<T, Capacity>, T> {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<T>;
  using SoaArrayTuple = decltype(detail::to_fixed_soa_array_tuple<Capacity>(SoaTypeSequence()));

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
};

template<typename T> constexpr bool is_FixedSoaArrays_v = false;
template<typename T, int64_t Capacity>
constexpr bool is_FixedSoaArrays_v<FixedSoaArrays<T, Capacity>> = true;

}  // namespace blender
