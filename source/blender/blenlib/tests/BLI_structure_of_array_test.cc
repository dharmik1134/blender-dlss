/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "testing/testing.h"

#include "BLI_structure_of_array.hh"

namespace blender::tests {

TEST(StructureOfArray, Simple)
{
  StaticSoaBuffer<float3, 5> buffer;
  float *xs = buffer.buffer<0>();
  float *ys = buffer.buffer<1>();
  float *zs = buffer.buffer<2>();

  buffer.write(0, float3(5, 3, 1));
  buffer.write(3, float3(0, 1, 2));

  EXPECT_EQ(xs[0], 5);
  EXPECT_EQ(ys[0], 3);
  EXPECT_EQ(zs[0], 1);

  EXPECT_EQ(xs[3], 0);
  EXPECT_EQ(ys[3], 1);
  EXPECT_EQ(zs[3], 2);

  zs[3] = 10;

  EXPECT_EQ(buffer.read(0), float3(5, 3, 1));
  EXPECT_EQ(buffer.read(3), float3(0, 1, 10));
}

TEST(StructureOfArray, DerivedColorType)
{
  EXPECT_TRUE(supports_soa_conversion<ColorGeometry4f>);

  StaticSoaBuffer<ColorGeometry4f, 4> buffer;
  buffer.write(1, ColorGeometry4f(0.1f, 0.2f, 0.3f, 1.0f));
  EXPECT_EQ(buffer.buffer<0>()[1], 0.1f);
  EXPECT_EQ(buffer.buffer<1>()[1], 0.2f);
  EXPECT_EQ(buffer.buffer<2>()[1], 0.3f);
  EXPECT_EQ(buffer.buffer<3>()[1], 1.0f);
  EXPECT_EQ(buffer.read(1), ColorGeometry4f(0.1f, 0.2f, 0.3f, 1.0f));
}

}  // namespace blender::tests
