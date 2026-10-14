/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_simd.hh"
#include "BLI_structure_of_array.hh"

namespace blender {

#if BLI_HAVE_SSE2

static void aos_to_soa_float3_sse4(const float *aos, float *r_x, float *r_y, float *r_z)
{
  const __m128 x0y0z0x1 = _mm_loadu_ps(aos);
  const __m128 y1z1x2y2 = _mm_loadu_ps(aos + 4);
  const __m128 z2x3y3z3 = _mm_loadu_ps(aos + 8);
  const __m128 x2y2x3y3 = _mm_shuffle_ps(y1z1x2y2, z2x3y3z3, _MM_SHUFFLE(2, 1, 3, 2));
  const __m128 y0z0y1z1 = _mm_shuffle_ps(x0y0z0x1, y1z1x2y2, _MM_SHUFFLE(1, 0, 2, 1));
  _mm_storeu_ps(r_x, _mm_shuffle_ps(x0y0z0x1, x2y2x3y3, _MM_SHUFFLE(2, 0, 3, 0)));
  _mm_storeu_ps(r_y, _mm_shuffle_ps(y0z0y1z1, x2y2x3y3, _MM_SHUFFLE(3, 1, 2, 0)));
  _mm_storeu_ps(r_z, _mm_shuffle_ps(y0z0y1z1, z2x3y3z3, _MM_SHUFFLE(3, 0, 3, 1)));
}

#  if BLI_HAVE_SSE4
static void soa_to_aos_float3_sse4(const float *x, const float *y, const float *z, float *r_aos)
{
  const __m128 X = _mm_loadu_ps(x);
  const __m128 Y = _mm_loadu_ps(y);
  const __m128 Z = _mm_loadu_ps(z);
  const __m128 xy_lo = _mm_unpacklo_ps(X, Y);
  const __m128 xy_hi = _mm_unpackhi_ps(X, Y);
  __m128 a = _mm_shuffle_ps(xy_lo, xy_lo, _MM_SHUFFLE(2, 0, 1, 0));
  a = _mm_insert_ps(a, Z, 0x20);
  const __m128 y_dup = _mm_shuffle_ps(Y, Y, _MM_SHUFFLE(2, 2, 1, 1));
  const __m128 y1_x1_x2_y2 = _mm_blend_ps(X, y_dup, 9);
  const __m128 b = _mm_blend_ps(Z, y1_x1_x2_y2, 13);
  const __m128 z_shuf = _mm_shuffle_ps(Z, Z, _MM_SHUFFLE(3, 2, 1, 2));
  __m128 c = _mm_shuffle_ps(xy_hi, xy_hi, _MM_SHUFFLE(2, 3, 2, 0));
  c = _mm_blend_ps(c, z_shuf, 9);
  _mm_storeu_ps(r_aos, a);
  _mm_storeu_ps(r_aos + 4, b);
  _mm_storeu_ps(r_aos + 8, c);
}
#  endif

static void aos_to_soa_float4_sse4(
    const float4 *src, float *r_x, float *r_y, float *r_z, float *r_w)
{
  __m128 a = _mm_loadu_ps(reinterpret_cast<const float *>(src));
  __m128 b = _mm_loadu_ps(reinterpret_cast<const float *>(src + 1));
  __m128 c = _mm_loadu_ps(reinterpret_cast<const float *>(src + 2));
  __m128 d = _mm_loadu_ps(reinterpret_cast<const float *>(src + 3));
  _MM_TRANSPOSE4_PS(a, b, c, d);
  _mm_storeu_ps(r_x, a);
  _mm_storeu_ps(r_y, b);
  _mm_storeu_ps(r_z, c);
  _mm_storeu_ps(r_w, d);
}

static void soa_to_aos_float4_sse4(
    const float *x, const float *y, const float *z, const float *w, float4 *r_dst)
{
  __m128 a = _mm_loadu_ps(x);
  __m128 b = _mm_loadu_ps(y);
  __m128 c = _mm_loadu_ps(z);
  __m128 d = _mm_loadu_ps(w);
  _MM_TRANSPOSE4_PS(a, b, c, d);
  _mm_storeu_ps(reinterpret_cast<float *>(r_dst), a);
  _mm_storeu_ps(reinterpret_cast<float *>(r_dst + 1), b);
  _mm_storeu_ps(reinterpret_cast<float *>(r_dst + 2), c);
  _mm_storeu_ps(reinterpret_cast<float *>(r_dst + 3), d);
}

#endif /* BLI_HAVE_SSE2 */

void aos_to_soa_float3(const int64_t size,
                       const float3 *__restrict src,
                       float *__restrict r_x,
                       float *__restrict r_y,
                       float *__restrict r_z)
{
#if BLI_HAVE_SSE2
  int64_t i = 0;
  for (; i + 8 <= size; i += 8) {
    aos_to_soa_float3_sse4(reinterpret_cast<const float *>(src + i), r_x + i, r_y + i, r_z + i);
    aos_to_soa_float3_sse4(
        reinterpret_cast<const float *>(src + i + 4), r_x + i + 4, r_y + i + 4, r_z + i + 4);
  }
  for (; i + 4 <= size; i += 4) {
    aos_to_soa_float3_sse4(reinterpret_cast<const float *>(src + i), r_x + i, r_y + i, r_z + i);
  }
  for (; i < size; i++) {
    const float3 &v = src[i];
    r_x[i] = v.x;
    r_y[i] = v.y;
    r_z[i] = v.z;
  }
#else
  for (int64_t i = 0; i < size; i++) {
    const float3 &v = src[i];
    r_x[i] = v.x;
    r_y[i] = v.y;
    r_z[i] = v.z;
  }
#endif
}

void soa_to_aos_float3(const int64_t size,
                       const float *__restrict x,
                       const float *__restrict y,
                       const float *__restrict z,
                       float3 *__restrict r_dst)
{
#if BLI_HAVE_SSE4
  int64_t i = 0;
  for (; i + 8 <= size; i += 8) {
    soa_to_aos_float3_sse4(x + i, y + i, z + i, reinterpret_cast<float *>(r_dst + i));
    soa_to_aos_float3_sse4(
        x + i + 4, y + i + 4, z + i + 4, reinterpret_cast<float *>(r_dst + i + 4));
  }
  for (; i + 4 <= size; i += 4) {
    soa_to_aos_float3_sse4(x + i, y + i, z + i, reinterpret_cast<float *>(r_dst + i));
  }
  for (; i < size; i++) {
    r_dst[i] = float3(x[i], y[i], z[i]);
  }
#else
  for (int64_t i = 0; i < size; i++) {
    r_dst[i] = float3(x[i], y[i], z[i]);
  }
#endif
}

void aos_to_soa_float4(const int64_t size,
                       const float4 *__restrict src,
                       float *__restrict r_x,
                       float *__restrict r_y,
                       float *__restrict r_z,
                       float *__restrict r_w)
{
#if BLI_HAVE_SSE2
  int64_t i = 0;
  for (; i + 8 <= size; i += 8) {
    aos_to_soa_float4_sse4(src + i, r_x + i, r_y + i, r_z + i, r_w + i);
    aos_to_soa_float4_sse4(src + i + 4, r_x + i + 4, r_y + i + 4, r_z + i + 4, r_w + i + 4);
  }
  for (; i + 4 <= size; i += 4) {
    aos_to_soa_float4_sse4(src + i, r_x + i, r_y + i, r_z + i, r_w + i);
  }
  for (; i < size; i++) {
    const float4 &v = src[i];
    r_x[i] = v.x;
    r_y[i] = v.y;
    r_z[i] = v.z;
    r_w[i] = v.w;
  }
#else
  for (int64_t i = 0; i < size; i++) {
    const float4 &v = src[i];
    r_x[i] = v.x;
    r_y[i] = v.y;
    r_z[i] = v.z;
    r_w[i] = v.w;
  }
#endif
}

void soa_to_aos_float4(const int64_t size,
                       const float *__restrict x,
                       const float *__restrict y,
                       const float *__restrict z,
                       const float *__restrict w,
                       float4 *__restrict r_dst)
{
#if BLI_HAVE_SSE2
  int64_t i = 0;
  if (size == 64) {
    for (; i < 64; i += 8) {
      soa_to_aos_float4_sse4(x + i, y + i, z + i, w + i, r_dst + i);
      soa_to_aos_float4_sse4(x + i + 4, y + i + 4, z + i + 4, w + i + 4, r_dst + i + 4);
    }
    return;
  }
  for (; i + 8 <= size; i += 8) {
    soa_to_aos_float4_sse4(x + i, y + i, z + i, w + i, r_dst + i);
    soa_to_aos_float4_sse4(x + i + 4, y + i + 4, z + i + 4, w + i + 4, r_dst + i + 4);
  }
  for (; i + 4 <= size; i += 4) {
    soa_to_aos_float4_sse4(x + i, y + i, z + i, w + i, r_dst + i);
  }
  for (; i < size; i++) {
    r_dst[i] = float4(x[i], y[i], z[i], w[i]);
  }
#else
  for (int64_t i = 0; i < size; i++) {
    r_dst[i] = float4(x[i], y[i], z[i], w[i]);
  }
#endif
}

}  // namespace blender
