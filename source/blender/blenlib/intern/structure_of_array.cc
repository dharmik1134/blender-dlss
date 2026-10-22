/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_simd.hh"
#include "BLI_structure_of_array_conversion.hh"

namespace blender {

#if BLI_HAVE_SSE2

/* TODO: Comment why shufps is preferred over integer shuffles on x86-64-v2. */
static void aos_to_soa_3x4byte_sse(const uint32_t *aos,
                                   uint32_t *r_x,
                                   uint32_t *r_y,
                                   uint32_t *r_z)
{
  const float *src = reinterpret_cast<const float *>(aos);
  const __m128 a = _mm_loadu_ps(src);
  const __m128 b = _mm_loadu_ps(src + 4);
  const __m128 c = _mm_loadu_ps(src + 8);
  const __m128 x2y2x3y3 = _mm_shuffle_ps(b, c, _MM_SHUFFLE(2, 1, 3, 2));
  const __m128 y0z0y1z1 = _mm_shuffle_ps(a, b, _MM_SHUFFLE(1, 0, 2, 1));
  _mm_storeu_ps(reinterpret_cast<float *>(r_x),
                _mm_shuffle_ps(a, x2y2x3y3, _MM_SHUFFLE(2, 0, 3, 0)));
  _mm_storeu_ps(reinterpret_cast<float *>(r_y),
                _mm_shuffle_ps(y0z0y1z1, x2y2x3y3, _MM_SHUFFLE(3, 1, 2, 0)));
  _mm_storeu_ps(reinterpret_cast<float *>(r_z),
                _mm_shuffle_ps(y0z0y1z1, c, _MM_SHUFFLE(3, 0, 3, 1)));
}

static void soa_to_aos_3x4byte_sse(const uint32_t *x,
                                   const uint32_t *y,
                                   const uint32_t *z,
                                   uint32_t *r_aos)
{
  const __m128 X = _mm_loadu_ps(reinterpret_cast<const float *>(x));
  const __m128 Y = _mm_loadu_ps(reinterpret_cast<const float *>(y));
  const __m128 Z = _mm_loadu_ps(reinterpret_cast<const float *>(z));
  const __m128 x0x2_y0y2 = _mm_shuffle_ps(X, Y, _MM_SHUFFLE(2, 0, 2, 0));
  const __m128 y1y3_z1z3 = _mm_shuffle_ps(Y, Z, _MM_SHUFFLE(3, 1, 3, 1));
  const __m128 z0z2_x1x3 = _mm_shuffle_ps(Z, X, _MM_SHUFFLE(3, 1, 2, 0));
  float *dst = reinterpret_cast<float *>(r_aos);
  _mm_storeu_ps(dst, _mm_shuffle_ps(x0x2_y0y2, z0z2_x1x3, _MM_SHUFFLE(2, 0, 2, 0)));
  _mm_storeu_ps(dst + 4, _mm_shuffle_ps(y1y3_z1z3, x0x2_y0y2, _MM_SHUFFLE(3, 1, 2, 0)));
  _mm_storeu_ps(dst + 8, _mm_shuffle_ps(z0z2_x1x3, y1y3_z1z3, _MM_SHUFFLE(3, 1, 3, 1)));
}

static void aos_to_soa_4x4byte_sse(
    const uint32_t *src, uint32_t *r_x, uint32_t *r_y, uint32_t *r_z, uint32_t *r_w)
{
  const float *s = reinterpret_cast<const float *>(src);
  __m128 a = _mm_loadu_ps(s);
  __m128 b = _mm_loadu_ps(s + 4);
  __m128 c = _mm_loadu_ps(s + 8);
  __m128 d = _mm_loadu_ps(s + 12);
  _MM_TRANSPOSE4_PS(a, b, c, d);
  _mm_storeu_ps(reinterpret_cast<float *>(r_x), a);
  _mm_storeu_ps(reinterpret_cast<float *>(r_y), b);
  _mm_storeu_ps(reinterpret_cast<float *>(r_z), c);
  _mm_storeu_ps(reinterpret_cast<float *>(r_w), d);
}

static void soa_to_aos_4x4byte_sse(
    const uint32_t *x, const uint32_t *y, const uint32_t *z, const uint32_t *w, uint32_t *r_dst)
{
  __m128 a = _mm_loadu_ps(reinterpret_cast<const float *>(x));
  __m128 b = _mm_loadu_ps(reinterpret_cast<const float *>(y));
  __m128 c = _mm_loadu_ps(reinterpret_cast<const float *>(z));
  __m128 d = _mm_loadu_ps(reinterpret_cast<const float *>(w));
  _MM_TRANSPOSE4_PS(a, b, c, d);
  float *dst = reinterpret_cast<float *>(r_dst);
  _mm_storeu_ps(dst, a);
  _mm_storeu_ps(dst + 4, b);
  _mm_storeu_ps(dst + 8, c);
  _mm_storeu_ps(dst + 12, d);
}

#endif /* BLI_HAVE_SSE2 */

void aos_to_soa_3x4byte(const int64_t size,
                        const void *__restrict src_,
                        void *__restrict a_,
                        void *__restrict b_,
                        void *__restrict c_)
{
  const uint32_t *src = static_cast<const uint32_t *>(src_);
  uint32_t *a = static_cast<uint32_t *>(a_);
  uint32_t *b = static_cast<uint32_t *>(b_);
  uint32_t *c = static_cast<uint32_t *>(c_);
#if BLI_HAVE_SSE2
  int64_t i = 0;
  for (; i + 8 <= size; i += 8) {
    aos_to_soa_3x4byte_sse(src + i * 3, a + i, b + i, c + i);
    aos_to_soa_3x4byte_sse(src + (i + 4) * 3, a + i + 4, b + i + 4, c + i + 4);
  }
  for (; i + 4 <= size; i += 4) {
    aos_to_soa_3x4byte_sse(src + i * 3, a + i, b + i, c + i);
  }
  for (; i < size; i++) {
    a[i] = src[i * 3];
    b[i] = src[i * 3 + 1];
    c[i] = src[i * 3 + 2];
  }
#else
  for (int64_t i = 0; i < size; i++) {
    a[i] = src[i * 3];
    b[i] = src[i * 3 + 1];
    c[i] = src[i * 3 + 2];
  }
#endif
}

void soa_to_aos_3x4byte(const int64_t size,
                        const void *__restrict a_,
                        const void *__restrict b_,
                        const void *__restrict c_,
                        void *__restrict dst_)
{
  const uint32_t *a = static_cast<const uint32_t *>(a_);
  const uint32_t *b = static_cast<const uint32_t *>(b_);
  const uint32_t *c = static_cast<const uint32_t *>(c_);
  uint32_t *dst = static_cast<uint32_t *>(dst_);
#if BLI_HAVE_SSE2
  int64_t i = 0;
  for (; i + 8 <= size; i += 8) {
    soa_to_aos_3x4byte_sse(a + i, b + i, c + i, dst + i * 3);
    soa_to_aos_3x4byte_sse(a + i + 4, b + i + 4, c + i + 4, dst + (i + 4) * 3);
  }
  for (; i + 4 <= size; i += 4) {
    soa_to_aos_3x4byte_sse(a + i, b + i, c + i, dst + i * 3);
  }
  for (; i < size; i++) {
    dst[i * 3] = a[i];
    dst[i * 3 + 1] = b[i];
    dst[i * 3 + 2] = c[i];
  }
#else
  for (int64_t i = 0; i < size; i++) {
    dst[i * 3] = a[i];
    dst[i * 3 + 1] = b[i];
    dst[i * 3 + 2] = c[i];
  }
#endif
}

void aos_to_soa_4x4byte(const int64_t size,
                        const void *__restrict src_,
                        void *__restrict a_,
                        void *__restrict b_,
                        void *__restrict c_,
                        void *__restrict d_)
{
  const uint32_t *src = static_cast<const uint32_t *>(src_);
  uint32_t *a = static_cast<uint32_t *>(a_);
  uint32_t *b = static_cast<uint32_t *>(b_);
  uint32_t *c = static_cast<uint32_t *>(c_);
  uint32_t *d = static_cast<uint32_t *>(d_);
#if BLI_HAVE_SSE2
  int64_t i = 0;
  for (; i + 8 <= size; i += 8) {
    aos_to_soa_4x4byte_sse(src + i * 4, a + i, b + i, c + i, d + i);
    aos_to_soa_4x4byte_sse(src + (i + 4) * 4, a + i + 4, b + i + 4, c + i + 4, d + i + 4);
  }
  for (; i + 4 <= size; i += 4) {
    aos_to_soa_4x4byte_sse(src + i * 4, a + i, b + i, c + i, d + i);
  }
  for (; i < size; i++) {
    a[i] = src[i * 4];
    b[i] = src[i * 4 + 1];
    c[i] = src[i * 4 + 2];
    d[i] = src[i * 4 + 3];
  }
#else
  for (int64_t i = 0; i < size; i++) {
    a[i] = src[i * 4];
    b[i] = src[i * 4 + 1];
    c[i] = src[i * 4 + 2];
    d[i] = src[i * 4 + 3];
  }
#endif
}

void soa_to_aos_4x4byte(const int64_t size,
                        const void *__restrict a_,
                        const void *__restrict b_,
                        const void *__restrict c_,
                        const void *__restrict d_,
                        void *__restrict dst_)
{
  const uint32_t *a = static_cast<const uint32_t *>(a_);
  const uint32_t *b = static_cast<const uint32_t *>(b_);
  const uint32_t *c = static_cast<const uint32_t *>(c_);
  const uint32_t *d = static_cast<const uint32_t *>(d_);
  uint32_t *dst = static_cast<uint32_t *>(dst_);
#if BLI_HAVE_SSE2
  int64_t i = 0;
  for (; i + 8 <= size; i += 8) {
    soa_to_aos_4x4byte_sse(a + i, b + i, c + i, d + i, dst + i * 4);
    soa_to_aos_4x4byte_sse(a + i + 4, b + i + 4, c + i + 4, d + i + 4, dst + (i + 4) * 4);
  }
  for (; i + 4 <= size; i += 4) {
    soa_to_aos_4x4byte_sse(a + i, b + i, c + i, d + i, dst + i * 4);
  }
  for (; i < size; i++) {
    dst[i * 4] = a[i];
    dst[i * 4 + 1] = b[i];
    dst[i * 4 + 2] = c[i];
    dst[i * 4 + 3] = d[i];
  }
#else
  for (int64_t i = 0; i < size; i++) {
    dst[i * 4] = a[i];
    dst[i * 4 + 1] = b[i];
    dst[i * 4 + 2] = c[i];
    dst[i * 4 + 3] = d[i];
  }
#endif
}

}  // namespace blender
