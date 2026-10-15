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
}  // namespace blender
