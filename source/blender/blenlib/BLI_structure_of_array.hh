/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_color_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_parameter_pack_utils.hh"

namespace blender {

template<typename T> constexpr size_t soa_component_num = 0;

template<typename T, int Size> constexpr size_t soa_component_num<VecBase<T, Size>> = Size;
template<size_t I, typename T, int Size>
constexpr const T &fetch_soa_component(const VecBase<T, Size> &vec)
{
  return vec[I];
}

template<typename T>
  requires(requires(const T &t) {
            []<typename C, eSpace S, eAlpha A>(const ColorRGBA<C, S, A> &) {}(t);
          })
constexpr size_t soa_component_num<T> = 4;

template<size_t I, typename T, eSpace Space, eAlpha Alpha>
constexpr const T &fetch_soa_component(const ColorRGBA<T, Space, Alpha> &color)
{
  return color[I];
}

template<typename T> inline auto to_soa_components(const T &value)
{
  return [&]<size_t... I>(std::index_sequence<I...> /*indices*/) {
    return std::tuple(fetch_soa_component<I>(value)...);
  }(std::make_index_sequence<soa_component_num<T>>());
}

template<typename T>
concept SoaType = std::is_trivial_v<T> && soa_component_num<T> > 0 &&
                  requires(const T &value) { fetch_soa_component<0>(value); };

template<typename T, typename... Args> inline T struct_from_soa_components(Args &&...args)
{
  return T{args...};
}

namespace detail {
template<typename T> inline auto to_soa_type_sequence()
{
  return []<size_t... I>(std::index_sequence<I...> /*indices*/) {
    return TypeSequence<std::decay_t<decltype(fetch_soa_component<I>(std::declval<T>()))>...>();
  }(std::make_index_sequence<soa_component_num<T>>());
}

template<typename T> using to_soa_type_sequence_t = decltype(detail::to_soa_type_sequence<T>());

}  // namespace detail

template<typename T, size_t I>
using soa_component_t = detail::to_soa_type_sequence_t<T>::template at_index<I>;

void aos_to_soa_3x4byte(int64_t size, const void *src, void *a, void *b, void *c);
void soa_to_aos_3x4byte(int64_t size, const void *a, const void *b, const void *c, void *dst);

void aos_to_soa_4x4byte(int64_t size, const void *src, void *a, void *b, void *c, void *d);
void soa_to_aos_4x4byte(
    int64_t size, const void *a, const void *b, const void *c, const void *d, void *dst);

template<typename T>
concept Is3x4Bytes = soa_component_num<T> == 3 && sizeof(T) == 12 &&
                     sizeof(soa_component_t<T, 0>) == 4 && sizeof(soa_component_t<T, 1>) == 4 &&
                     sizeof(soa_component_t<T, 2>) == 4;

template<typename T>
concept Is4x4Bytes = soa_component_num<T> == 4 && sizeof(T) == 16 &&
                     sizeof(soa_component_t<T, 0>) == 4 && sizeof(soa_component_t<T, 1>) == 4 &&
                     sizeof(soa_component_t<T, 2>) == 4 && sizeof(soa_component_t<T, 3>) == 4;

template<Is3x4Bytes T>
inline void aos_to_soa(const int64_t size,
                       const T *src,
                       soa_component_t<T, 0> *a,
                       soa_component_t<T, 1> *b,
                       soa_component_t<T, 2> *c)
{
  aos_to_soa_3x4byte(size, src, a, b, c);
}

template<Is3x4Bytes T>
inline void soa_to_aos(const int64_t size,
                       const soa_component_t<T, 0> *a,
                       const soa_component_t<T, 1> *b,
                       const soa_component_t<T, 2> *c,
                       T *dst)
{
  soa_to_aos_3x4byte(size, a, b, c, dst);
}

template<Is4x4Bytes T>
inline void aos_to_soa(const int64_t size,
                       const T *src,
                       soa_component_t<T, 0> *a,
                       soa_component_t<T, 1> *b,
                       soa_component_t<T, 2> *c,
                       soa_component_t<T, 3> *d)
{
  aos_to_soa_4x4byte(size, src, a, b, c, d);
}

template<Is4x4Bytes T>
inline void soa_to_aos(const int64_t size,
                       const soa_component_t<T, 0> *a,
                       const soa_component_t<T, 1> *b,
                       const soa_component_t<T, 2> *c,
                       const soa_component_t<T, 3> *d,
                       T *dst)
{
  soa_to_aos_4x4byte(size, a, b, c, d, dst);
}

}  // namespace blender
