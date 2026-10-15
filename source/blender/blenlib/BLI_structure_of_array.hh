/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_color_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_parameter_pack_utils.hh"

namespace blender {

void aos_to_soa(const int64_t size, const float3 *src, float *r_x, float *r_y, float *r_z);
void soa_to_aos(const int64_t size, const float *x, const float *y, const float *z, float3 *r_dst);

void aos_to_soa(
    const int64_t size, const float4 *src, float *r_x, float *r_y, float *r_z, float *r_w);
void soa_to_aos(const int64_t size,
                const float *x,
                const float *y,
                const float *z,
                const float *w,
                float4 *r_dst);

inline void aos_to_soa(const int64_t size, const int3 *src, int *r_x, int *r_y, int *r_z)
{
  aos_to_soa(size,
             reinterpret_cast<const float3 *>(src),
             reinterpret_cast<float *>(r_x),
             reinterpret_cast<float *>(r_y),
             reinterpret_cast<float *>(r_z));
}

inline void soa_to_aos(const int64_t size, const int *x, const int *y, const int *z, int3 *r_dst)
{
  soa_to_aos(size,
             reinterpret_cast<const float *>(x),
             reinterpret_cast<const float *>(y),
             reinterpret_cast<const float *>(z),
             reinterpret_cast<float3 *>(r_dst));
}

template<eSpace Space, eAlpha Alpha>
inline void aos_to_soa(const int64_t size,
                       const ColorRGBA<float, Space, Alpha> *src,
                       float *r_r,
                       float *r_g,
                       float *r_b,
                       float *r_a)
{
  aos_to_soa(size, reinterpret_cast<const float4 *>(src), r_r, r_g, r_b, r_a);
}

template<eSpace Space, eAlpha Alpha>
inline void soa_to_aos(const int64_t size,
                       const float *r,
                       const float *g,
                       const float *b,
                       const float *a,
                       ColorRGBA<float, Space, Alpha> *r_dst)
{
  soa_to_aos(size, r, g, b, a, reinterpret_cast<float4 *>(r_dst));
}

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

template<typename... SoaTypes>
inline auto to_soa_const_pointer_tuple(TypeSequence<SoaTypes...> /*types*/)
{
  return std::tuple<const SoaTypes *...>();
}

template<typename... SoaTypes>
inline auto to_soa_pointer_tuple(TypeSequence<SoaTypes...> /*types*/)
{
  return std::tuple<SoaTypes *...>();
}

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

  template<size_t... I>
  void get_multiple_impl(std::index_sequence<I...> /*indices*/,
                         ValueT *r_values,
                         const int64_t size) const
  {
    const Derived &derived = static_cast<const Derived &>(*this);
    derived.assert_valid_range(IndexRange(size));
    if constexpr (requires(const int64_t size,
                           ValueT *r_dst,
                           const SoaTypeSequence::template at_index<I> *...comps) {
                    soa_to_aos(size, comps..., r_dst);
                  })
    {
      soa_to_aos(size, derived.template data<I>()..., r_values);
    }
    else {
      for (int64_t i = 0; i < size; i++) {
        r_values[i] = this->get(i);
      }
    }
  }

 public:
  ValueT get(const int64_t i) const
  {
    return this->get_impl(soa_index_sequence, i);
  }

  void get_multiple(ValueT *r_values, const int64_t size) const
  {
    this->get_multiple_impl(soa_index_sequence, r_values, size);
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

  template<size_t... I>
  void set_multiple_impl(std::index_sequence<I...> /*indices*/,
                         const ValueT *values,
                         const int64_t size)
  {
    Derived &derived = static_cast<Derived &>(*this);
    derived.assert_valid_range(IndexRange(size));
    if constexpr (requires(const int64_t size,
                           const ValueT *src,
                           SoaTypeSequence::template at_index<I> *...comps) {
                    aos_to_soa(size, src, comps...);
                  })
    {
      aos_to_soa(size, values, derived.template data<I>()...);
    }
    else {
      for (int64_t i = 0; i < size; i++) {
        this->set_impl(soa_index_sequence, i, values[i]);
      }
    }
  }

 public:
  void set(const int64_t i, const ValueT &value)
  {
    this->set_impl(soa_index_sequence, i, value);
  }

  void set_multiple(const ValueT *values, const int64_t size)
  {
    this->set_multiple_impl(soa_index_sequence, values, size);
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
  using ConstPointerTuple = decltype(detail::to_soa_const_pointer_tuple(SoaTypeSequence()));
  using MutablePointerTuple = decltype(detail::to_soa_pointer_tuple(SoaTypeSequence()));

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
};

template<typename T> constexpr bool is_FixedSoaArrays_v = false;
template<typename T, int64_t Capacity>
constexpr bool is_FixedSoaArrays_v<FixedSoaArrays<T, Capacity>> = true;

template<typename T>
  requires supports_soa_conversion<T>
class MutableSoaSpans;

template<typename T>
  requires supports_soa_conversion<T>
class SoaSpans : public detail::SoaReadMixin<SoaSpans<T>, T> {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<T>;
  using PointerTuple = decltype(detail::to_soa_const_pointer_tuple(SoaTypeSequence()));

  int64_t size_ = 0;
  PointerTuple pointers_{};

 public:
  SoaSpans() = default;

  template<typename... Pointers>
  SoaSpans(const int64_t size, const Pointers *...pointers)
    requires(sizeof...(Pointers) == SoaTypeSequence::size())
      : size_(size), pointers_(pointers...)
  {
    BLI_assert(size >= 0);
  }

  template<int64_t Capacity>
  SoaSpans(const FixedSoaArrays<T, Capacity> &arrays, const int64_t size)
  {
    BLI_assert(size >= 0);
    BLI_assert(size <= Capacity);
    [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      size_ = size;
      pointers_ = PointerTuple{arrays.template data<I>()...};
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  template<int64_t Capacity>
  SoaSpans(const FixedSoaArrays<T, Capacity> &arrays) : SoaSpans(arrays, Capacity)
  {
  }

  SoaSpans(const MutableSoaSpans<T> &spans);

  int64_t size() const
  {
    return size_;
  }

  void assert_valid_index(const int64_t i) const
  {
    UNUSED_VARS_NDEBUG(i);
    BLI_assert(i >= 0);
    BLI_assert(i < size_);
  }

  void assert_valid_range(const IndexRange range) const
  {
    UNUSED_VARS_NDEBUG(range);
    BLI_assert(range.one_after_last() <= size_);
  }

  template<int64_t I> const SoaTypeSequence::template at_index<I> *data() const
  {
    return std::get<I>(pointers_);
  }

  const PointerTuple &data() const
  {
    return pointers_;
  }
};

template<typename T>
  requires supports_soa_conversion<T>
class MutableSoaSpans : public detail::SoaReadMixin<MutableSoaSpans<T>, T>,
                        public detail::SoaWriteMixin<MutableSoaSpans<T>, T> {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<T>;
  using PointerTuple = decltype(detail::to_soa_pointer_tuple(SoaTypeSequence()));

  int64_t size_ = 0;
  PointerTuple pointers_{};

 public:
  MutableSoaSpans() = default;

  template<typename... Pointers>
  MutableSoaSpans(const int64_t size, Pointers *...pointers)
    requires(sizeof...(Pointers) == SoaTypeSequence::size())
      : size_(size), pointers_(pointers...)
  {
    BLI_assert(size >= 0);
  }

  template<int64_t Capacity>
  MutableSoaSpans(FixedSoaArrays<T, Capacity> &arrays, const int64_t size)
  {
    BLI_assert(size >= 0);
    BLI_assert(size <= Capacity);
    [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
      size_ = size;
      pointers_ = PointerTuple{arrays.template data<I>()...};
    }(std::make_index_sequence<SoaTypeSequence::size()>());
  }

  template<int64_t Capacity>
  MutableSoaSpans(FixedSoaArrays<T, Capacity> &arrays) : MutableSoaSpans(arrays, Capacity)
  {
  }

  int64_t size() const
  {
    return size_;
  }

  void assert_valid_index(const int64_t i) const
  {
    UNUSED_VARS_NDEBUG(i);
    BLI_assert(i >= 0);
    BLI_assert(i < size_);
  }

  void assert_valid_range(const IndexRange range) const
  {
    UNUSED_VARS_NDEBUG(range);
    BLI_assert(range.one_after_last() <= size_);
  }

  template<int64_t I> const SoaTypeSequence::template at_index<I> *data() const
  {
    return std::get<I>(pointers_);
  }

  template<int64_t I> SoaTypeSequence::template at_index<I> *data()
  {
    return std::get<I>(pointers_);
  }

  const PointerTuple &data() const
  {
    return pointers_;
  }
};

template<typename T>
  requires supports_soa_conversion<T>
inline SoaSpans<T>::SoaSpans(const MutableSoaSpans<T> &spans)
{
  [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
    size_ = spans.size();
    pointers_ = PointerTuple{spans.template data<I>()...};
  }(std::make_index_sequence<SoaTypeSequence::size()>());
}

template<typename T> constexpr bool is_SoaSpans_v = false;
template<typename T> constexpr bool is_SoaSpans_v<SoaSpans<T>> = true;

template<typename T> constexpr bool is_MutableSoaSpans_v = false;
template<typename T> constexpr bool is_MutableSoaSpans_v<MutableSoaSpans<T>> = true;

template<typename T, int64_t Capacity>
SoaSpans(const FixedSoaArrays<T, Capacity> &, int64_t) -> SoaSpans<T>;
template<typename T, int64_t Capacity>
SoaSpans(const FixedSoaArrays<T, Capacity> &) -> SoaSpans<T>;

template<typename T, int64_t Capacity>
MutableSoaSpans(FixedSoaArrays<T, Capacity> &, int64_t) -> MutableSoaSpans<T>;
template<typename T, int64_t Capacity>
MutableSoaSpans(FixedSoaArrays<T, Capacity> &) -> MutableSoaSpans<T>;

template<typename T>
constexpr bool is_SoaReadible_v = is_FixedSoaArrays_v<T> || is_SoaSpans_v<T> ||
                                  is_MutableSoaSpans_v<T>;
template<typename T>
constexpr bool is_SoaWritible_v = is_FixedSoaArrays_v<T> || is_MutableSoaSpans_v<T>;

}  // namespace blender
