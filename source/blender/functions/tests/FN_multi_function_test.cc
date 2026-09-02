/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "testing/testing.h"

#include "FN_multi_function.hh"
#include "FN_multi_function_builder.hh"
#include "FN_multi_function_test_common.hh"

#include "BKE_gtest_base.hh"

namespace blender::fn::multi_function::tests {

namespace {
class MultiFunctionTest : public bke::BlenderGTestBase {};

class AddFunction : public MultiFunction {
 public:
  AddFunction()
  {
    static Signature signature = []() {
      Signature signature;
      SignatureBuilder builder("Add", signature);
      builder.single_input<int>("A");
      builder.single_input<int>("B");
      builder.single_output<int>("Result");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, Params params, Context /*context*/) const override
  {
    const VArray<int> &a = params.readonly_single_input<int>(0, "A");
    const VArray<int> &b = params.readonly_single_input<int>(1, "B");
    MutableSpan<int> result = params.uninitialized_single_output<int>(2, "Result");

    mask.foreach_index([&](const int64_t i) { result[i] = a[i] + b[i]; });
  }
};

TEST_F(MultiFunctionTest, AddFunction)
{
  AddFunction fn;

  Array<int> input1 = {4, 5, 6};
  Array<int> input2 = {10, 20, 30};
  Array<int> output(3, -1);

  IndexMaskMemory memory;
  const IndexMask mask = IndexMask::from_indices<int>({0, 2}, memory);
  ParamsBuilder params(fn, &mask);
  params.add_readonly_single_input(input1.as_span());
  params.add_readonly_single_input(input2.as_span());
  params.add_uninitialized_single_output(output.as_mutable_span());

  ContextBuilder context;

  fn.call(mask, params, context);

  EXPECT_EQ(output[0], 14);
  EXPECT_EQ(output[1], -1);
  EXPECT_EQ(output[2], 36);
}

TEST_F(MultiFunctionTest, AddPrefixFunction)
{
  AddPrefixFunction fn;

  Array<std::string> strings = {
      "Hello",
      "World",
      "This is a test",
      "Another much longer string to trigger an allocation",
  };

  std::string prefix = "AB";

  IndexMaskMemory memory;
  const IndexMask mask = IndexMask::from_indices<int>({0, 2, 3}, memory);
  ParamsBuilder params(fn, &mask);
  params.add_readonly_single_input(&prefix);
  params.add_single_mutable(strings.as_mutable_span());

  ContextBuilder context;

  fn.call(mask, params, context);

  EXPECT_EQ(strings[0], "ABHello");
  EXPECT_EQ(strings[1], "World");
  EXPECT_EQ(strings[2], "ABThis is a test");
  EXPECT_EQ(strings[3], "ABAnother much longer string to trigger an allocation");
}

TEST_F(MultiFunctionTest, CreateRangeFunction)
{
  CreateRangeFunction fn;

  GGroupedArray ranges(CPPType::get<int>(), 5);
  Array<int> sizes = {3, 0, 6, 1, 4};

  IndexMaskMemory memory;
  const IndexMask mask = IndexMask::from_indices<int>({0, 1, 2, 3}, memory);
  ParamsBuilder params(fn, &mask);
  params.add_readonly_single_input(sizes.as_span());
  params.add_vector_output(ranges);

  ContextBuilder context;

  fn.call(mask, params, context);

  EXPECT_EQ(ranges[0].size(), 3);
  EXPECT_EQ(ranges[1].size(), 0);
  EXPECT_EQ(ranges[2].size(), 6);
  EXPECT_EQ(ranges[3].size(), 1);
  /* Index 4 is not in the mask, so its list stays empty. */
  EXPECT_EQ(ranges[4].size(), 0);

  EXPECT_EQ(ranges[0].typed<int>(), Span<int>({0, 1, 2}));
  EXPECT_EQ(ranges[2].typed<int>(), Span<int>({0, 1, 2, 3, 4, 5}));
}

TEST_F(MultiFunctionTest, ConcatListsFunction)
{
  ConcatListsFunction fn;

  GGroupedArray a(CPPType::get<int>(), 3);
  a.initialize_sizes(Span<int>({2, 1, 0})).typed<int>().copy_from({1, 2, 3});
  GGroupedArray b(CPPType::get<int>(), 3);
  b.initialize_sizes(Span<int>({1, 0, 2})).typed<int>().copy_from({4, 5, 6});
  GGroupedArray result(CPPType::get<int>(), 3);

  const IndexMask mask(3);
  ParamsBuilder params(fn, &mask);
  params.add_readonly_vector_input(a);
  params.add_readonly_vector_input(b);
  params.add_vector_output(result);

  ContextBuilder context;
  fn.call(mask, params, context);

  EXPECT_EQ(result[0].typed<int>(), Span<int>({1, 2, 4}));
  EXPECT_EQ(result[1].typed<int>(), Span<int>({3}));
  EXPECT_EQ(result[2].typed<int>(), Span<int>({5, 6}));
}

TEST_F(MultiFunctionTest, SumListFunctionSingleList)
{
  SumListFunction fn;

  Array<int> values = {4, 5, 6};
  Array<int> sums(3, 0);

  const IndexMask mask(3);
  ParamsBuilder params(fn, &mask);
  /* The same list is used for every index. */
  params.add_readonly_vector_input(values.as_span());
  params.add_uninitialized_single_output(sums.as_mutable_span());

  ContextBuilder context;
  fn.call(mask, params, context);

  EXPECT_EQ(sums[0], 15);
  EXPECT_EQ(sums[1], 15);
  EXPECT_EQ(sums[2], 15);
}

TEST_F(MultiFunctionTest, CustomMF_Constant)
{
  CustomMF_Constant<int> fn{42};

  Array<int> outputs(4, 0);

  IndexMaskMemory memory;
  const IndexMask mask = IndexMask::from_indices<int>({0, 2, 3}, memory);
  ParamsBuilder params(fn, &mask);
  params.add_uninitialized_single_output(outputs.as_mutable_span());

  ContextBuilder context;

  fn.call(mask, params, context);

  EXPECT_EQ(outputs[0], 42);
  EXPECT_EQ(outputs[1], 0);
  EXPECT_EQ(outputs[2], 42);
  EXPECT_EQ(outputs[3], 42);
}

TEST_F(MultiFunctionTest, CustomMF_GenericConstant)
{
  int value = 42;
  CustomMF_GenericConstant fn{CPPType::get<int32_t>(), (const void *)&value, false};

  Array<int> outputs(4, 0);

  IndexMaskMemory memory;
  const IndexMask mask = IndexMask::from_indices<int>({0, 1, 2}, memory);
  ParamsBuilder params(fn, &mask);
  params.add_uninitialized_single_output(outputs.as_mutable_span());

  ContextBuilder context;

  fn.call(mask, params, context);

  EXPECT_EQ(outputs[0], 42);
  EXPECT_EQ(outputs[1], 42);
  EXPECT_EQ(outputs[2], 42);
  EXPECT_EQ(outputs[3], 0);
}

TEST_F(MultiFunctionTest, CustomMF_GenericConstantArray)
{
  std::array<int, 4> values = {3, 4, 5, 6};
  CustomMF_GenericConstantArray fn{GSpan(Span(values))};

  GGroupedArray lists{CPPType::get<int32_t>(), 4};

  IndexMaskMemory memory;
  const IndexMask mask = IndexMask::from_indices<int>({1, 2, 3}, memory);
  ParamsBuilder params(fn, &mask);
  params.add_vector_output(lists);

  ContextBuilder context;

  fn.call(mask, params, context);

  EXPECT_EQ(lists[0].size(), 0);
  for (const int64_t i : IndexRange(1, 3)) {
    EXPECT_EQ(lists[i].typed<int>(), Span<int>({3, 4, 5, 6}));
  }
}

TEST_F(MultiFunctionTest, IgnoredOutputs)
{
  OptionalOutputsFunction fn;
  {
    const IndexMask mask(10);
    ParamsBuilder params(fn, &mask);
    params.add_ignored_single_output("Out 1");
    params.add_ignored_single_output("Out 2");
    ContextBuilder context;
    fn.call(mask, params, context);
  }
  {
    Array<int> results_1(10);
    Array<std::string> results_2(10, NoInitialization());
    const IndexMask mask(10);

    ParamsBuilder params(fn, &mask);
    params.add_uninitialized_single_output(results_1.as_mutable_span(), "Out 1");
    params.add_uninitialized_single_output(results_2.as_mutable_span(), "Out 2");
    ContextBuilder context;
    fn.call(mask, params, context);

    EXPECT_EQ(results_1[0], 5);
    EXPECT_EQ(results_1[3], 5);
    EXPECT_EQ(results_1[9], 5);
    EXPECT_EQ(results_2[0], "hello, this is a long string");
  }
}

TEST_F(MultiFunctionTest, build_move_only)
{
  auto adder = std::make_unique<int>(10);
  const auto fn = mf::build::SI1_SO<int, int>(
      "add", [adder = std::move(adder)](const int a) { return a + *adder; });

  const IndexMask mask(2);
  ParamsBuilder params(fn, &mask);

  Array<int> inputs = {3, 5};
  Array<int> outputs(2);
  params.add_readonly_single_input(inputs.as_span());
  params.add_uninitialized_single_output(outputs.as_mutable_span());

  ContextBuilder context;
  fn.call(mask, params, context);

  EXPECT_EQ(outputs[0], 13);
  EXPECT_EQ(outputs[1], 15);
}

}  // namespace
}  // namespace blender::fn::multi_function::tests
