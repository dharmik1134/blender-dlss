/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "testing/testing.h"

#include "BLI_generic_vector_array.hh"
#include "BLI_index_mask.hh"

namespace blender::tests {

class GenericVectorArrayTest : public testing::Test {
 public:
  static void SetUpTestSuite()
  {
    register_cpp_types();
  }
};

TEST_F(GenericVectorArrayTest, EmptySizes)
{
  GVectorArray grouped(CPPType::get<int>(), 3);
  EXPECT_FALSE(grouped.is_initialized());
  EXPECT_EQ(grouped.size(), 3);

  grouped.init_empty();
  EXPECT_TRUE(grouped.is_initialized());
  EXPECT_EQ(grouped.data().size(), 0);
  EXPECT_TRUE(grouped.as_span().has_constant_group_size());
  for (const int64_t i : grouped.index_range()) {
    EXPECT_TRUE(grouped[i].is_empty());
  }
}

TEST_F(GenericVectorArrayTest, InitializeSizes)
{
  GVectorArray grouped(CPPType::get<int>(), 4);
  const std::array<int, 4> sizes = {2, 0, 3, 1};
  MutableSpan<int> data = grouped.init_sizes(sizes).typed<int>();
  EXPECT_EQ(data.size(), 6);
  data.copy_from({10, 11, 20, 21, 22, 30});

  EXPECT_EQ(grouped.data().size(), 6);
  EXPECT_FALSE(grouped.as_span().has_constant_group_size());
  EXPECT_EQ(grouped[0].typed<int>(), Span<int>({10, 11}));
  EXPECT_TRUE(grouped[1].is_empty());
  EXPECT_EQ(grouped[2].typed<int>(), Span<int>({20, 21, 22}));
  EXPECT_EQ(grouped[3].typed<int>(), Span<int>({30}));
}

TEST_F(GenericVectorArrayTest, NonTrivialType)
{
  const CPPType &type = CPPType::get<std::string>();
  GVectorArray grouped(type, 2);
  const std::array<int, 2> sizes = {1, 2};
  const GMutableSpan buffer = grouped.init_sizes(sizes);
  type.default_construct_n(buffer.data(), buffer.size());

  MutableSpan<std::string> data = buffer.typed<std::string>();
  data[0] = "hello";
  data[1] = "world_with_a_long_string_to_avoid_small_string_optimization";
  data[2] = "!";

  EXPECT_EQ(grouped[0].typed<std::string>()[0], "hello");
  EXPECT_EQ(grouped[1].typed<std::string>().size(), 2);
  EXPECT_EQ(grouped[1].typed<std::string>()[1], "!");
}

TEST_F(GenericVectorArrayTest, Slice)
{
  GVectorArray grouped(CPPType::get<int>(), 4);
  const std::array<int, 4> sizes = {2, 0, 3, 1};
  grouped.init_sizes(sizes).typed<int>().copy_from({10, 11, 20, 21, 22, 30});

  const GGroupedSpan sliced = grouped.as_span().slice(IndexRange(1, 3));
  EXPECT_EQ(sliced.size(), 3);
  EXPECT_TRUE(sliced[0].is_empty());
  EXPECT_EQ(sliced[1].typed<int>(), Span<int>({20, 21, 22}));
  EXPECT_EQ(sliced[2].typed<int>(), Span<int>({30}));

  /* Slicing must not copy the flat data array. */
  EXPECT_EQ(sliced.data().data(), grouped.data().data());
}

TEST_F(GenericVectorArrayTest, ConstantGroupSize)
{
  GVectorArray grouped(CPPType::get<int>(), 4);
  MutableSpan<int> data = grouped.init_constant_size(2).typed<int>();
  EXPECT_EQ(data.size(), 8);
  data.copy_from({0, 1, 2, 3, 4, 5, 6, 7});

  const GGroupedSpan groups = grouped.as_span();
  EXPECT_TRUE(groups.has_constant_group_size());
  EXPECT_EQ(groups.constant_group_size(), 2);
  EXPECT_EQ(groups.size(), 4);
  EXPECT_EQ(groups.group_range(2), IndexRange(4, 2));
  EXPECT_EQ(grouped[3].typed<int>(), Span<int>({6, 7}));
}

TEST_F(GenericVectorArrayTest, ConstantGroupSizeMask)
{
  IndexMaskMemory memory;
  /* A full mask does not need offsets, ... */
  GVectorArray full(CPPType::get<int>(), 3);
  full.init_constant_size(1, IndexMask(3)).typed<int>().copy_from({4, 5, 6});
  EXPECT_TRUE(full.as_span().has_constant_group_size());
  EXPECT_EQ(full[1].typed<int>(), Span<int>({5}));

  /* ... but a partial one does, because the unselected groups are empty. */
  GVectorArray partial(CPPType::get<int>(), 3);
  const IndexMask mask = IndexMask::from_indices<int>({0, 2}, memory);
  partial.init_constant_size(1, mask).typed<int>().copy_from({4, 6});
  EXPECT_FALSE(partial.as_span().has_constant_group_size());
  EXPECT_EQ(partial[0].typed<int>(), Span<int>({4}));
  EXPECT_TRUE(partial[1].is_empty());
  EXPECT_EQ(partial[2].typed<int>(), Span<int>({6}));
}

TEST_F(GenericVectorArrayTest, ConstantGroupSizeSlice)
{
  GVectorArray grouped(CPPType::get<int>(), 4);
  grouped.init_constant_size(2).typed<int>().copy_from({0, 1, 2, 3, 4, 5, 6, 7});

  const GGroupedSpan sliced = grouped.as_span().slice(IndexRange(1, 2));
  EXPECT_TRUE(sliced.has_constant_group_size());
  EXPECT_EQ(sliced.size(), 2);
  EXPECT_EQ(sliced[0].typed<int>(), Span<int>({2, 3}));
  EXPECT_EQ(sliced[1].typed<int>(), Span<int>({4, 5}));
}

TEST_F(GenericVectorArrayTest, SameSizes)
{
  GVectorArray src(CPPType::get<int>(), 4);
  const std::array<int, 4> sizes = {2, 0, 3, 1};
  src.init_sizes(sizes).typed<int>().copy_from({10, 11, 20, 21, 22, 30});

  /* The offsets of the slice start at 2, the result's offsets have to start at zero. */
  GVectorArray dst(CPPType::get<float>(), 3);
  MutableSpan<float> data =
      dst.init_same_sizes(src.as_span().slice(IndexRange(1, 3))).typed<float>();
  EXPECT_EQ(data.size(), 4);
  data.copy_from({1.0f, 2.0f, 3.0f, 4.0f});
  EXPECT_TRUE(dst[0].is_empty());
  EXPECT_EQ(dst[1].typed<float>(), Span<float>({1.0f, 2.0f, 3.0f}));
  EXPECT_EQ(dst[2].typed<float>(), Span<float>({4.0f}));

  /* Without slicing, the offsets are shared, and outlive the array they came from. */
  GVectorArray shared(CPPType::get<int>(), 4);
  {
    GVectorArray shared_src(CPPType::get<int>(), 4);
    shared_src.init_sizes(sizes).typed<int>().fill(0);
    shared.init_same_sizes(shared_src.as_span());
    EXPECT_EQ(shared.as_span().offsets().data().data(),
              shared_src.as_span().offsets().data().data());
  }
  EXPECT_EQ(shared.as_span().offsets().data(), Span<int>({0, 2, 2, 5, 6}));

  GVectorArray constant_src(CPPType::get<int>(), 3);
  constant_src.init_constant_size(2).typed<int>().fill(0);
  GVectorArray constant_dst(CPPType::get<int>(), 3);
  constant_dst.init_same_sizes(constant_src.as_span());
  EXPECT_TRUE(constant_dst.as_span().has_constant_group_size());
  EXPECT_EQ(constant_dst.as_span().constant_group_size(), 2);
}

}  // namespace blender::tests
