/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "BLI_array.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_multi_eval.hh"
#include "BLI_span.hh"

#include "testing/testing.h"

#include "BLI_strict_flags.hh" /* IWYU pragma: keep. Keep last. */

namespace blender::multi_eval::tests {

TEST(MultiEval, InputOutputSpans)
{
  const Array<int> in{1, 2, 3, 4};
  Array<int> out(4);

  evaluate_element_wise<MultiEvalCompilerAttributes{}>(
      [](const int a, int &r_out) { r_out = a * 10; },
      TypeSequence<ParamTag<ParamCategory::Input, int>, ParamTag<ParamCategory::Output, int>>(),
      in.size(),
      in,
      out);

  EXPECT_EQ(out[0], 10);
  EXPECT_EQ(out[1], 20);
  EXPECT_EQ(out[2], 30);
  EXPECT_EQ(out[3], 40);
}

TEST(MultiEval, InputOutputPointers)
{
  const int in[] = {3, 6, 9};
  int out[3] = {};

  evaluate_element_wise<MultiEvalCompilerAttributes{}>(
      [](const int a, int &r_out) { r_out = a + 1; },
      TypeSequence<ParamTag<ParamCategory::Input, int>, ParamTag<ParamCategory::Output, int>>(),
      3,
      static_cast<const int *>(in),
      static_cast<int *>(out));

  EXPECT_EQ(out[0], 4);
  EXPECT_EQ(out[1], 7);
  EXPECT_EQ(out[2], 10);
}

TEST(MultiEval, Mutable)
{
  const Array<int> add{5, 5, 5, 5};
  Array<int> values{1, 2, 3, 4};

  evaluate_element_wise<MultiEvalCompilerAttributes{}>(
      [](const int a, int &value) { value += a; },
      TypeSequence<ParamTag<ParamCategory::Input, int>, ParamTag<ParamCategory::Mutable, int>>(),
      values.size(),
      add,
      values);

  EXPECT_EQ(values[0], 6);
  EXPECT_EQ(values[1], 7);
  EXPECT_EQ(values[2], 8);
  EXPECT_EQ(values[3], 9);
}

TEST(MultiEval, TwoInputsOneOutput)
{
  const Array<int> in1{1, 2, 3};
  const Array<int> in2{10, 20, 30};
  Array<int> out(3);

  evaluate_element_wise<MultiEvalCompilerAttributes{}>(
      [](const int a, const int b, int &r_out) { r_out = a + b; },
      TypeSequence<ParamTag<ParamCategory::Input, int>,
                   ParamTag<ParamCategory::Input, int>,
                   ParamTag<ParamCategory::Output, int>>(),
      out.size(),
      in1,
      in2,
      out);

  EXPECT_EQ(out[0], 11);
  EXPECT_EQ(out[1], 22);
  EXPECT_EQ(out[2], 33);
}

TEST(MultiEval, SoaBuffers)
{
  FixedSoaArrays<float3, 4> in;
  FixedSoaArrays<float3, 4> out;
  in.set(0, float3(1.0f, 0.0f, 0.0f));
  in.set(1, float3(0.0f, 2.0f, 0.0f));
  in.set(2, float3(0.0f, 0.0f, 3.0f));
  in.set(3, float3(1.0f, 1.0f, 1.0f));

  evaluate_element_wise<MultiEvalCompilerAttributes{}>(
      [](const float3 &a, float3 &r_out) { r_out = a * 2.0f; },
      TypeSequence<ParamTag<ParamCategory::Input, float3>,
                   ParamTag<ParamCategory::Output, float3>>(),
      4,
      in,
      out);

  EXPECT_EQ(out.get(0), float3(2.0f, 0.0f, 0.0f));
  EXPECT_EQ(out.get(1), float3(0.0f, 4.0f, 0.0f));
  EXPECT_EQ(out.get(2), float3(0.0f, 0.0f, 6.0f));
  EXPECT_EQ(out.get(3), float3(2.0f, 2.0f, 2.0f));
}

TEST(MultiEval, Empty)
{
  Array<int> out(0);
  evaluate_element_wise<MultiEvalCompilerAttributes{}>(
      [](const int a, int &r_out) { r_out = a; },
      TypeSequence<ParamTag<ParamCategory::Input, int>, ParamTag<ParamCategory::Output, int>>(),
      0,
      Span<int>(),
      out);
}

TEST(MultiEval, UnrollAttribute)
{
  const Array<int> in{1, 2, 3, 4, 5, 6, 7, 8};
  Array<int> out(8);

  evaluate_element_wise<MultiEvalCompilerAttributes{.unroll = true}>(
      [](const int a, int &r_out) { r_out = a * a; },
      TypeSequence<ParamTag<ParamCategory::Input, int>, ParamTag<ParamCategory::Output, int>>(),
      in.size(),
      in,
      out);

  EXPECT_EQ(out[0], 1);
  EXPECT_EQ(out[1], 4);
  EXPECT_EQ(out[2], 9);
  EXPECT_EQ(out[3], 16);
  EXPECT_EQ(out[4], 25);
  EXPECT_EQ(out[5], 36);
  EXPECT_EQ(out[6], 49);
  EXPECT_EQ(out[7], 64);
}

}  // namespace blender::multi_eval::tests
