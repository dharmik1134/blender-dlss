/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "FN_multi_function.hh"

namespace blender::fn::multi_function::tests {

class AddPrefixFunction : public MultiFunction {
 public:
  AddPrefixFunction()
  {
    static const Signature signature = []() {
      Signature signature;
      SignatureBuilder builder{"Add Prefix", signature};
      builder.single_input<std::string>("Prefix");
      builder.single_mutable<std::string>("Strings");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, Params params, Context /*context*/) const override
  {
    const VArray<std::string> &prefixes = params.readonly_single_input<std::string>(0, "Prefix");
    MutableSpan<std::string> strings = params.single_mutable<std::string>(1, "Strings");

    mask.foreach_index([&](const int64_t i) { strings[i] = prefixes[i] + strings[i]; });
  }
};

class CreateRangeFunction : public MultiFunction {
 public:
  CreateRangeFunction()
  {
    static const Signature signature = []() {
      Signature signature;
      SignatureBuilder builder{"Create Range", signature};
      builder.single_input<int>("Size");
      builder.vector_output<int>("Range");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, Params params, Context /*context*/) const override
  {
    const VArray<int> &sizes = params.readonly_single_input<int>(0, "Size");
    GGroupedArray &ranges = params.vector_output(1, "Range");

    Array<int> list_sizes(ranges.size(), 0);
    mask.foreach_index([&](const int64_t i) { list_sizes[i] = sizes[i]; });
    MutableSpan<int> dst = ranges.initialize_sizes(list_sizes).typed<int>();

    const OffsetIndices<int> offsets = ranges.offsets();
    mask.foreach_index([&](const int64_t i) {
      MutableSpan<int> range = dst.slice(offsets[i]);
      for (const int j : range.index_range()) {
        range[j] = j;
      }
    });
  }
};

class ConcatListsFunction : public MultiFunction {
 public:
  ConcatListsFunction()
  {
    static const Signature signature = []() {
      Signature signature;
      SignatureBuilder builder{"Concat Lists", signature};
      builder.vector_input<int>("A");
      builder.vector_input<int>("B");
      builder.vector_output<int>("Result");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, Params params, Context /*context*/) const override
  {
    const GVVectorArray &a = params.readonly_vector_input(0, "A");
    const GVVectorArray &b = params.readonly_vector_input(1, "B");
    GGroupedArray &result = params.vector_output(2, "Result");

    Array<int> sizes(result.size(), 0);
    Array<int> b_sizes(result.size(), 0);
    mf::copy_vector_sizes(a, mask, sizes);
    mf::copy_vector_sizes(b, mask, b_sizes);
    mask.foreach_index([&](const int64_t i) { sizes[i] += b_sizes[i]; });
    MutableSpan<int> dst = result.initialize_sizes(sizes).typed<int>();

    const OffsetIndices<int> offsets = result.offsets();
    mask.foreach_index([&](const int64_t i) {
      const Span<int> a_values = a[i].typed<int>();
      const Span<int> b_values = b[i].typed<int>();
      MutableSpan<int> dst_values = dst.slice(offsets[i]);
      dst_values.take_front(a_values.size()).copy_from(a_values);
      dst_values.drop_front(a_values.size()).copy_from(b_values);
    });
  }
};

class SumListFunction : public MultiFunction {
 public:
  SumListFunction()
  {
    static const Signature signature = []() {
      Signature signature;
      SignatureBuilder builder{"Sum Lists", signature};
      builder.vector_input<int>("List");
      builder.single_output<int>("Sum");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, Params params, Context /*context*/) const override
  {
    const VVectorArray<int> lists = params.readonly_vector_input<int>(0, "List");
    MutableSpan<int> sums = params.uninitialized_single_output<int>(1, "Sum");

    mask.foreach_index([&](const int64_t i) {
      int sum = 0;
      for (const int value : lists[i]) {
        sum += value;
      }
      sums[i] = sum;
    });
  }
};

class OptionalOutputsFunction : public MultiFunction {
 public:
  OptionalOutputsFunction()
  {
    static const Signature signature = []() {
      Signature signature;
      SignatureBuilder builder{"Optional Outputs", signature};
      builder.single_output<int>("Out 1");
      builder.single_output<std::string>("Out 2");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, Params params, Context /*context*/) const override
  {
    if (params.single_output_is_required(0, "Out 1")) {
      MutableSpan<int> values = params.uninitialized_single_output<int>(0, "Out 1");
      index_mask::masked_fill(values, 5, mask);
    }
    MutableSpan<std::string> values = params.uninitialized_single_output<std::string>(1, "Out 2");
    mask.foreach_index(
        [&](const int i) { new (&values[i]) std::string("hello, this is a long string"); });
  }
};

}  // namespace blender::fn::multi_function::tests
