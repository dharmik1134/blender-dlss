/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_simd.hh"
#include "BLI_structure_of_array.hh"

namespace blender {

void soa_transpose_float3_to_3xfloat(
    const int64_t size, const float3 *src, float *r_x, float *r_y, float *r_z)
{
  int64_t i = 0;
#if BLI_HAVE_SSE2
  for (; i + 4 <= size; i += 4) {
    const float *aos = reinterpret_cast<const float *>(src + i);
    const __m128 a = _mm_loadu_ps(aos);     /* x0 y0 z0 x1 */
    const __m128 b = _mm_loadu_ps(aos + 4); /* y1 z1 x2 y2 */
    const __m128 c = _mm_loadu_ps(aos + 8); /* z2 x3 y3 z3 */
    const __m128 x2y2x3y3 = _mm_shuffle_ps(b, c, _MM_SHUFFLE(2, 1, 3, 2));
    const __m128 y0z0y1z1 = _mm_shuffle_ps(a, b, _MM_SHUFFLE(1, 0, 2, 1));
    _mm_storeu_ps(r_x + i, _mm_shuffle_ps(a, x2y2x3y3, _MM_SHUFFLE(2, 0, 3, 0)));
    _mm_storeu_ps(r_y + i, _mm_shuffle_ps(y0z0y1z1, x2y2x3y3, _MM_SHUFFLE(3, 1, 2, 0)));
    _mm_storeu_ps(r_z + i, _mm_shuffle_ps(y0z0y1z1, c, _MM_SHUFFLE(3, 0, 3, 1)));
  }
#endif
  for (; i < size; i++) {
    const float3 &v = src[i];
    r_x[i] = v.x;
    r_y[i] = v.y;
    r_z[i] = v.z;
  }
}

void soa_transpose_3xfloat_to_float3(
    const int64_t size, const float *x, const float *y, const float *z, float3 *r_dst)
{
  int64_t i = 0;
#if BLI_HAVE_SSE2
  for (; i + 4 <= size; i += 4) {
    const __m128 xs = _mm_loadu_ps(x + i);
    const __m128 ys = _mm_loadu_ps(y + i);
    const __m128 zs = _mm_loadu_ps(z + i);
    const __m128 x0y0x1y1 = _mm_unpacklo_ps(xs, ys);
    const __m128 x2y2x3y3 = _mm_unpackhi_ps(xs, ys);

    /* a = [x0, y0, z0, x1] */
    const __m128 y1 = _mm_shuffle_ps(x0y0x1y1, x0y0x1y1, _MM_SHUFFLE(3, 3, 3, 3));
    const __m128 z1 = _mm_shuffle_ps(zs, zs, _MM_SHUFFLE(1, 1, 1, 1));
    const __m128 z0_x1 = _mm_unpacklo_ps(zs, _mm_movehl_ps(x0y0x1y1, x0y0x1y1));
    const __m128 a = _mm_movelh_ps(x0y0x1y1, z0_x1);

    /* b = [y1, z1, x2, y2] */
    const __m128 b = _mm_movelh_ps(_mm_unpacklo_ps(y1, z1), x2y2x3y3);

    /* c = [z2, x3, y3, z3] */
    const __m128 z2 = _mm_shuffle_ps(zs, zs, _MM_SHUFFLE(2, 2, 2, 2));
    const __m128 z3 = _mm_shuffle_ps(zs, zs, _MM_SHUFFLE(3, 3, 3, 3));
    const __m128 x3 = _mm_shuffle_ps(x2y2x3y3, x2y2x3y3, _MM_SHUFFLE(2, 2, 2, 2));
    const __m128 y3 = _mm_shuffle_ps(x2y2x3y3, x2y2x3y3, _MM_SHUFFLE(3, 3, 3, 3));
    const __m128 c = _mm_movelh_ps(_mm_unpacklo_ps(z2, x3), _mm_unpacklo_ps(y3, z3));

    float *aos = reinterpret_cast<float *>(r_dst + i);
    _mm_storeu_ps(aos, a);
    _mm_storeu_ps(aos + 4, b);
    _mm_storeu_ps(aos + 8, c);
  }
#endif
  for (; i < size; i++) {
    r_dst[i] = float3(x[i], y[i], z[i]);
  }
}

void soa_transpose_float4_to_4xfloat(
    const int64_t size, const float4 *src, float *r_x, float *r_y, float *r_z, float *r_w)
{
  int64_t i = 0;
#if BLI_HAVE_SSE2
  for (; i + 4 <= size; i += 4) {
    __m128 a = _mm_loadu_ps(reinterpret_cast<const float *>(src + i));
    __m128 b = _mm_loadu_ps(reinterpret_cast<const float *>(src + i + 1));
    __m128 c = _mm_loadu_ps(reinterpret_cast<const float *>(src + i + 2));
    __m128 d = _mm_loadu_ps(reinterpret_cast<const float *>(src + i + 3));
    _MM_TRANSPOSE4_PS(a, b, c, d);
    _mm_storeu_ps(r_x + i, a);
    _mm_storeu_ps(r_y + i, b);
    _mm_storeu_ps(r_z + i, c);
    _mm_storeu_ps(r_w + i, d);
  }
#endif
  for (; i < size; i++) {
    const float4 &v = src[i];
    r_x[i] = v.x;
    r_y[i] = v.y;
    r_z[i] = v.z;
    r_w[i] = v.w;
  }
}

void soa_transpose_4xfloat_to_float4(const int64_t size,
                                     const float *x,
                                     const float *y,
                                     const float *z,
                                     const float *w,
                                     float4 *r_dst)
{
  int64_t i = 0;
#if BLI_HAVE_SSE2
  for (; i + 4 <= size; i += 4) {
    __m128 a = _mm_loadu_ps(x + i);
    __m128 b = _mm_loadu_ps(y + i);
    __m128 c = _mm_loadu_ps(z + i);
    __m128 d = _mm_loadu_ps(w + i);
    _MM_TRANSPOSE4_PS(a, b, c, d);
    _mm_storeu_ps(reinterpret_cast<float *>(r_dst + i), a);
    _mm_storeu_ps(reinterpret_cast<float *>(r_dst + i + 1), b);
    _mm_storeu_ps(reinterpret_cast<float *>(r_dst + i + 2), c);
    _mm_storeu_ps(reinterpret_cast<float *>(r_dst + i + 3), d);
  }
#endif
  for (; i < size; i++) {
    r_dst[i] = float4(x[i], y[i], z[i], w[i]);
  }
}

}  // namespace blender
