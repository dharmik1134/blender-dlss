/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "BLI_color_types.hh"
#include "testing/testing.h"

#include "BLI_math_vector_types.hh"
#include "BLI_structure_of_array_fixed.hh"

namespace blender::tests {

TEST(StructureOfArray, Simple)
{
  FixedSoaArrays<float3, 5> buffer;
  float *xs = buffer.data<0>();
  float *ys = buffer.data<1>();
  float *zs = buffer.data<2>();

  buffer.set(0, float3(5, 3, 1));
  buffer.set(3, float3(0, 1, 2));

  EXPECT_EQ(xs[0], 5);
  EXPECT_EQ(ys[0], 3);
  EXPECT_EQ(zs[0], 1);

  EXPECT_EQ(xs[3], 0);
  EXPECT_EQ(ys[3], 1);
  EXPECT_EQ(zs[3], 2);

  zs[3] = 10;

  EXPECT_EQ(buffer.get(0), float3(5, 3, 1));
  EXPECT_EQ(buffer.get(3), float3(0, 1, 10));
}

TEST(StructureOfArray, DerivedColorType)
{
  EXPECT_TRUE(SoaType<ColorGeometry4f>);

  FixedSoaArrays<ColorGeometry4f, 4> buffer;
  buffer.set(1, ColorGeometry4f(0.1f, 0.2f, 0.3f, 1.0f));
  EXPECT_EQ(buffer.data<0>()[1], 0.1f);
  EXPECT_EQ(buffer.data<1>()[1], 0.2f);
  EXPECT_EQ(buffer.data<2>()[1], 0.3f);
  EXPECT_EQ(buffer.data<3>()[1], 1.0f);
  EXPECT_EQ(buffer.get(1), ColorGeometry4f(0.1f, 0.2f, 0.3f, 1.0f));
}

TEST(StructureOfArray, Float3TransposeRoundtrip)
{
  FixedSoaArrays<float3, 7> buffer;
  float3 src[7];
  for (const int64_t i : IndexRange(7)) {
    src[i] = float3(float(i), float(i) + 0.25f, float(i) + 0.5f);
  }
  buffer.set_multiple(src, 7);

  for (const int64_t i : IndexRange(7)) {
    EXPECT_EQ(buffer.data<0>()[i], src[i].x);
    EXPECT_EQ(buffer.data<1>()[i], src[i].y);
    EXPECT_EQ(buffer.data<2>()[i], src[i].z);
  }

  float3 dst[7];
  buffer.get_multiple(dst, 7);
  for (const int64_t i : IndexRange(7)) {
    EXPECT_EQ(dst[i], src[i]);
  }
}

TEST(StructureOfArray, Float4AndColorTransposeRoundtrip)
{
  FixedSoaArrays<float4, 5> fbuffer;
  float4 fsrc[5];
  for (const int64_t i : IndexRange(5)) {
    fsrc[i] = float4(float(i), float(i) + 0.1f, float(i) + 0.2f, float(i) + 0.3f);
  }
  fbuffer.set_multiple(fsrc, 5);
  float4 fdst[5];
  fbuffer.get_multiple(fdst, 5);
  for (const int64_t i : IndexRange(5)) {
    EXPECT_EQ(fdst[i], fsrc[i]);
  }

  FixedSoaArrays<ColorGeometry4f, 6> cbuffer;
  ColorGeometry4f csrc[6];
  for (const int64_t i : IndexRange(6)) {
    csrc[i] = ColorGeometry4f(float(i), float(i) + 0.1f, float(i) + 0.2f, 1.0f);
  }
  cbuffer.set_multiple(csrc, 6);
  ColorGeometry4f cdst[6];
  cbuffer.get_multiple(cdst, 6);
  for (const int64_t i : IndexRange(6)) {
    EXPECT_EQ(cdst[i], csrc[i]);
  }
}

TEST(StructureOfArray, SoaSpans)
{
  float xs[4] = {1, 2, 3, 4};
  float ys[4] = {5, 6, 7, 8};
  float zs[4] = {9, 10, 11, 12};

  MutableSoaSpans<float3> mutable_spans(4, xs, ys, zs);
  EXPECT_EQ(mutable_spans.size(), 4);
  mutable_spans.set(1, float3(20, 30, 40));
  EXPECT_EQ(xs[1], 20);
  EXPECT_EQ(ys[1], 30);
  EXPECT_EQ(zs[1], 40);
  EXPECT_EQ(mutable_spans.get(1), float3(20, 30, 40));

  const SoaSpans<float3> spans = mutable_spans;
  EXPECT_EQ(spans.size(), 4);
  EXPECT_EQ(spans.get(0), float3(1, 5, 9));
  EXPECT_EQ(spans.get(1), float3(20, 30, 40));

  float3 values[4];
  spans.get_multiple(values, 4);
  EXPECT_EQ(values[2], float3(3, 7, 11));

  float3 src[4] = {float3(1), float3(2), float3(3), float3(4)};
  mutable_spans.set_multiple(src, 4);
  EXPECT_EQ(xs[3], 4);
  EXPECT_EQ(ys[3], 4);
  EXPECT_EQ(zs[3], 4);
}

TEST(StructureOfArray, SpansFromFixedSoaArrays)
{
  FixedSoaArrays<float3, 8> arrays;
  arrays.set(0, float3(1, 2, 3));
  arrays.set(2, float3(4, 5, 6));

  MutableSoaSpans mutable_spans = arrays.as_mutable_span(3);
  EXPECT_EQ(mutable_spans.size(), 3);
  EXPECT_EQ(mutable_spans.get(0), float3(1, 2, 3));
  mutable_spans.set(1, float3(7, 8, 9));
  EXPECT_EQ(arrays.get(1), float3(7, 8, 9));

  SoaSpans spans = arrays.as_span(3);
  EXPECT_EQ(spans.size(), 3);
  EXPECT_EQ(spans.get(2), float3(4, 5, 6));

  MutableSoaSpans full_mutable_spans = arrays;
  EXPECT_EQ(full_mutable_spans.size(), 8);
  SoaSpans full_spans = arrays;
  EXPECT_EQ(full_spans.size(), 8);
}

}  // namespace blender::tests
