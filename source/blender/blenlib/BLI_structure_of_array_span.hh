/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_structure_of_array.hh"

namespace blender {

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

struct SoaReadMixinBase {};
struct SoaWriteMixinBase {};

template<typename Derived, typename ValueT> class SoaReadMixin : public SoaReadMixinBase {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<ValueT>;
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

template<typename Derived, typename ValueT> class SoaWriteMixin : public SoaWriteMixinBase {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<ValueT>;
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

template<typename T>
  requires supports_soa_conversion<T>
class MutableSoaSpans;

template<typename T>
  requires supports_soa_conversion<T>
class SoaSpans : public SoaReadMixin<SoaSpans<T>, T> {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<T>;
  using PointerTuple = decltype(to_soa_const_pointer_tuple(SoaTypeSequence()));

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
class MutableSoaSpans : public SoaReadMixin<MutableSoaSpans<T>, T>,
                        public SoaWriteMixin<MutableSoaSpans<T>, T> {
 private:
  using SoaTypeSequence = detail::to_soa_type_sequence_t<T>;
  using PointerTuple = decltype(to_soa_pointer_tuple(SoaTypeSequence()));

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

template<typename T> constexpr bool is_SoaReadible_v = std::derived_from<T, SoaReadMixinBase>;
template<typename T> constexpr bool is_SoaWritible_v = std::derived_from<T, SoaWriteMixinBase>;

}  // namespace blender
