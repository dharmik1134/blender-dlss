/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_simd.hh"
#include "BLI_structure_of_array_conversion.hh"

namespace blender {

#if BLI_HAVE_SSE2

template<int Mask> static __m128i shuffle2_epi32(const __m128i a, const __m128i b)
{
  constexpr int i0 = Mask & 3;
  constexpr int i1 = (Mask >> 2) & 3;
  constexpr int j0 = (Mask >> 4) & 3;
  constexpr int j1 = (Mask >> 6) & 3;
  return _mm_unpacklo_epi64(_mm_shuffle_epi32(a, _MM_SHUFFLE(0, 0, i1, i0)),
                            _mm_shuffle_epi32(b, _MM_SHUFFLE(0, 0, j1, j0)));
}

static void transpose4_epi32(__m128i &row0, __m128i &row1, __m128i &row2, __m128i &row3)
{
  const __m128i tmp0 = _mm_unpacklo_epi32(row0, row1);
  const __m128i tmp2 = _mm_unpacklo_epi32(row2, row3);
  const __m128i tmp1 = _mm_unpackhi_epi32(row0, row1);
  const __m128i tmp3 = _mm_unpackhi_epi32(row2, row3);
  row0 = _mm_unpacklo_epi64(tmp0, tmp2);
  row1 = _mm_unpackhi_epi64(tmp0, tmp2);
  row2 = _mm_unpacklo_epi64(tmp1, tmp3);
  row3 = _mm_unpackhi_epi64(tmp1, tmp3);
}

static void aos_to_soa_3x4byte_sse(const uint32_t *aos,
                                   uint32_t *r_x,
                                   uint32_t *r_y,
                                   uint32_t *r_z)
{
  const __m128i x0y0z0x1 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(aos));
  const __m128i y1z1x2y2 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(aos + 4));
  const __m128i z2x3y3z3 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(aos + 8));
  const __m128i x2y2x3y3 = shuffle2_epi32<_MM_SHUFFLE(2, 1, 3, 2)>(y1z1x2y2, z2x3y3z3);
  const __m128i y0z0y1z1 = shuffle2_epi32<_MM_SHUFFLE(1, 0, 2, 1)>(x0y0z0x1, y1z1x2y2);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_x),
                   shuffle2_epi32<_MM_SHUFFLE(2, 0, 3, 0)>(x0y0z0x1, x2y2x3y3));
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_y),
                   shuffle2_epi32<_MM_SHUFFLE(3, 1, 2, 0)>(y0z0y1z1, x2y2x3y3));
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_z),
                   shuffle2_epi32<_MM_SHUFFLE(3, 0, 3, 1)>(y0z0y1z1, z2x3y3z3));
}

#  if BLI_HAVE_SSE4
static void soa_to_aos_3x4byte_sse(const uint32_t *x,
                                   const uint32_t *y,
                                   const uint32_t *z,
                                   uint32_t *r_aos)
{
  const __m128i X = _mm_loadu_si128(reinterpret_cast<const __m128i *>(x));
  const __m128i Y = _mm_loadu_si128(reinterpret_cast<const __m128i *>(y));
  const __m128i Z = _mm_loadu_si128(reinterpret_cast<const __m128i *>(z));
  const __m128i xy_lo = _mm_unpacklo_epi32(X, Y);
  const __m128i xy_hi = _mm_unpackhi_epi32(X, Y);
  __m128i a = _mm_shuffle_epi32(xy_lo, _MM_SHUFFLE(2, 0, 1, 0));
  a = _mm_insert_epi32(a, _mm_cvtsi128_si32(Z), 2);
  const __m128i y_dup = _mm_shuffle_epi32(Y, _MM_SHUFFLE(2, 2, 1, 1));
  const __m128i y1_x1_x2_y2 = _mm_blend_epi16(X, y_dup, 0xC3);
  const __m128i b = _mm_blend_epi16(Z, y1_x1_x2_y2, 0xF3);
  const __m128i z_shuf = _mm_shuffle_epi32(Z, _MM_SHUFFLE(3, 2, 1, 2));
  __m128i c = _mm_shuffle_epi32(xy_hi, _MM_SHUFFLE(2, 3, 2, 0));
  c = _mm_blend_epi16(c, z_shuf, 0xC3);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_aos), a);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_aos + 4), b);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_aos + 8), c);
}
#  endif

static void aos_to_soa_4x4byte_sse(
    const uint32_t *src, uint32_t *r_x, uint32_t *r_y, uint32_t *r_z, uint32_t *r_w)
{
  __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i *>(src));
  __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(src + 4));
  __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i *>(src + 8));
  __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i *>(src + 12));
  transpose4_epi32(a, b, c, d);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_x), a);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_y), b);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_z), c);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_w), d);
}

static void soa_to_aos_4x4byte_sse(
    const uint32_t *x, const uint32_t *y, const uint32_t *z, const uint32_t *w, uint32_t *r_dst)
{
  __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i *>(x));
  __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(y));
  __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i *>(z));
  __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i *>(w));
  transpose4_epi32(a, b, c, d);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_dst), a);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_dst + 4), b);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_dst + 8), c);
  _mm_storeu_si128(reinterpret_cast<__m128i *>(r_dst + 12), d);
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
#if BLI_HAVE_SSE4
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
  if (size == 64) {
    for (; i < 64; i += 8) {
      soa_to_aos_4x4byte_sse(a + i, b + i, c + i, d + i, dst + i * 4);
      soa_to_aos_4x4byte_sse(a + i + 4, b + i + 4, c + i + 4, d + i + 4, dst + (i + 4) * 4);
    }
    return;
  }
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
