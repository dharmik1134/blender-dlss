/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <concepts>

#include "BLI_structure_of_array.hh"

namespace blender::multi_eval {

enum class ParamCategory {
  Input,
  Output,
  Mutable,
};

template<ParamCategory Category, typename T, bool UseSoa = false> struct ParamTag {
  enum class Type {
    Input,
    Output,
    Mutable,
  };

  static constexpr ParamCategory category = Category;
  static constexpr bool use_soa = UseSoa;
  using base_type = T;

  static_assert(!UseSoa || supports_soa_conversion<T>);
};

template<typename T, bool UseSoa = false>
using InputParamTag = ParamTag<ParamCategory::Input, T, UseSoa>;
template<typename T, bool UseSoa = false>
using MutableParamTag = ParamTag<ParamCategory::Mutable, T, UseSoa>;
template<typename T, bool UseSoa = false>
using OutputParamTag = ParamTag<ParamCategory::Output, T, UseSoa>;

/**
 *  Depending on the use-case, it may be benefitial to explicitly instruct the compiler to flatten
 * or unroll a loop.
 */
struct MultiEvalCompilerAttributes {
  /**
   * Indicates the compiler that a function should be flattened as much as possible. This is
   * important for the compiler to recognize that it can perform auto-vectorization.
   */
  bool flatten = false;
  /**
   * Explicit loop unrolling can be benefitial in hot loops.
   */
  bool unroll = false;
};

namespace detail {
template<bool UnrollLoop, typename ElementFn, size_t... I, typename... ParamTags, typename... Args>
BLI_INLINE void evaluate_element_wise_impl(const ElementFn &element_fn,
                                           TypeSequence<ParamTags...> /*param_tags*/,
                                           std::index_sequence<I...> /*indices*/,
                                           const int64_t size,
                                           Args *__restrict... args)
{
  static_assert(sizeof...(I) == sizeof...(ParamTags));
  static_assert(sizeof...(I) == sizeof...(Args));
  const auto process_index = [&](const int64_t i) {
    std::tuple<TypedBuffer<typename ParamTags::base_type>...> written_values;

    element_fn([&]() -> decltype(auto) {
      using ParamTag = ParamTags;
      using T = typename ParamTag::base_type;
      if constexpr (is_FixedSoaArrays_v<std::decay_t<Args>> ||
                    is_SoaSpans_v<std::decay_t<Args>> || is_MutableSoaSpans_v<std::decay_t<Args>>)
      {
        T &value = std::get<I>(written_values).ref();
        if constexpr (ELEM(ParamTag::category, ParamCategory::Input, ParamCategory::Mutable)) {
          const auto &soa_buffer = *args;
          value = soa_buffer.get(i);
        }
        return value;
      }
      else {
        Args *arg = args;
        return arg[i];
      }
    }()...);
    /* Write output to soa buffers. */
    (
        [&] {
          using ParamTag = ParamTags;
          if constexpr ((is_FixedSoaArrays_v<std::decay_t<Args>> ||
                         is_MutableSoaSpans_v<std::decay_t<Args>>) &&
                        ELEM(ParamTag::category, ParamCategory::Mutable, ParamCategory::Output))
          {
            auto &soa_buffer = *args;
            soa_buffer.set(i, std::get<I>(written_values).ref());
          }
        }(),
        ...);
  };

  if constexpr (UnrollLoop) {
#if defined(__clang__)
    _Pragma("clang loop unroll_count(4)")
#elif defined(__GNUC__)
    _Pragma("GCC unroll 4")
#endif
        for (int64_t i = 0; i < size; i++)
    {
      process_index(i);
    }
  }
  else {
    for (int64_t i = 0; i < size; i++) {
      process_index(i);
    }
  }
}

template<typename ParamTag, typename T> inline auto to_eval_pointer_arg(T &&v)
{
  using DecayT = std::decay_t<T>;
  using Base = typename ParamTag::base_type;
  if constexpr (std::is_pointer_v<DecayT> &&
                std::is_same_v<std::remove_cv_t<std::remove_pointer_t<DecayT>>, Base>)
  {
    return v;
  }
  else if constexpr (is_FixedSoaArrays_v<DecayT> || is_SoaSpans_v<DecayT> ||
                     is_MutableSoaSpans_v<DecayT>)
  {
    return &v;
  }
  else if constexpr (requires {
                       { v.size() } -> std::integral;
                       requires is_same_any_v<decltype(v.data()), Base *, const Base *>;
                     })
  {
    return v.data();
  }
  else {
    BLI_assert_unreachable_static_t(T);
    return static_cast<Base *>(nullptr);
  }
}

template<bool UnrollLoop, typename ElementFn, typename... ParamTags, typename... Args>
[[gnu::flatten, gnu::noinline]] inline void evaluate_element_wise_flattened(
    const ElementFn &element_fn,
    TypeSequence<ParamTags...> param_tags,
    const int64_t size,
    Args *__restrict... args)
{
  evaluate_element_wise_impl<UnrollLoop>(
      element_fn, param_tags, std::index_sequence_for<ParamTags...>(), size, args...);
}

}  // namespace detail

template<MultiEvalCompilerAttributes Attributes,
         typename ElementFn,
         typename... ParamTags,
         typename... Args>
inline void evaluate_element_wise(const ElementFn &element_fn,
                                  TypeSequence<ParamTags...> param_tags,
                                  const int64_t size,
                                  Args &&...args)
{
  if constexpr (Attributes.flatten) {
    detail::evaluate_element_wise_flattened<Attributes.unroll>(
        element_fn, param_tags, size, detail::to_eval_pointer_arg<ParamTags>(args)...);
  }
  else {
    detail::evaluate_element_wise_impl<Attributes.unroll>(
        element_fn,
        param_tags,
        std::index_sequence_for<ParamTags...>(),
        size,
        detail::to_eval_pointer_arg<ParamTags>(args)...);
  }
}

}  // namespace blender::multi_eval
