/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "BLI_generic_grouped_array.hh"

namespace blender::tests {

TEST(generic_grouped_array, EmptySizes)
{
  GGroupedArray grouped(CPPType::get<int>(), 3);
  EXPECT_FALSE(grouped.is_initialized());
  EXPECT_EQ(grouped.size(), 3);

  grouped.initialize_empty();
  EXPECT_TRUE(grouped.is_initialized());
  EXPECT_EQ(grouped.offsets().total_size(), 0);
  for (const int64_t i : grouped.index_range()) {
    EXPECT_TRUE(grouped[i].is_empty());
  }
}

TEST(generic_grouped_array, InitializeSizes)
{
  GGroupedArray grouped(CPPType::get<int>(), 4);
  const std::array<int, 4> sizes = {2, 0, 3, 1};
  MutableSpan<int> data = grouped.initialize_sizes(sizes).typed<int>();
  EXPECT_EQ(data.size(), 6);
  data.copy_from({10, 11, 20, 21, 22, 30});

  EXPECT_EQ(grouped.offsets().total_size(), 6);
  EXPECT_EQ(grouped[0].typed<int>(), Span<int>({10, 11}));
  EXPECT_TRUE(grouped[1].is_empty());
  EXPECT_EQ(grouped[2].typed<int>(), Span<int>({20, 21, 22}));
  EXPECT_EQ(grouped[3].typed<int>(), Span<int>({30}));
}

TEST(generic_grouped_array, NonTrivialType)
{
  const CPPType &type = CPPType::get<std::string>();
  GGroupedArray grouped(type, 2);
  const std::array<int, 2> sizes = {1, 2};
  const GMutableSpan buffer = grouped.initialize_sizes(sizes);
  type.default_construct_n(buffer.data(), buffer.size());

  MutableSpan<std::string> data = buffer.typed<std::string>();
  data[0] = "hello";
  data[1] = "world_with_a_long_string_to_avoid_small_string_optimization";
  data[2] = "!";

  EXPECT_EQ(grouped[0].typed<std::string>()[0], "hello");
  EXPECT_EQ(grouped[1].typed<std::string>().size(), 2);
  EXPECT_EQ(grouped[1].typed<std::string>()[1], "!");
}

TEST(generic_grouped_array, VirtualGrouped)
{
  GGroupedArray grouped(CPPType::get<int>(), 3);
  const std::array<int, 3> sizes = {1, 2, 0};
  grouped.initialize_sizes(sizes).typed<int>().copy_from({5, 6, 7});

  const GVGroupedArray virtual_grouped(grouped.as_span());
  EXPECT_FALSE(virtual_grouped.is_single_group());
  EXPECT_EQ(virtual_grouped.size(), 3);
  EXPECT_EQ(virtual_grouped.group_size(1), 2);
  EXPECT_EQ(virtual_grouped[1].typed<int>(), Span<int>({6, 7}));
}

TEST(generic_grouped_array, VirtualSingleGroup)
{
  const std::array<int, 2> values = {4, 5};
  const GVGroupedArray virtual_grouped(GSpan(Span<int>(values)), 100);
  EXPECT_TRUE(virtual_grouped.is_single_group());
  EXPECT_EQ(virtual_grouped.size(), 100);
  for (const int64_t i : {int64_t(0), int64_t(50), int64_t(99)}) {
    EXPECT_EQ(virtual_grouped.group_size(i), 2);
    EXPECT_EQ(virtual_grouped[i].typed<int>(), Span<int>({4, 5}));
  }
}

TEST(generic_grouped_array, VirtualEmpty)
{
  const GVGroupedArray virtual_grouped = GVGroupedArray::from_empty(CPPType::get<float>(), 5);
  EXPECT_TRUE(virtual_grouped.is_single_group());
  EXPECT_EQ(virtual_grouped.size(), 5);
  EXPECT_EQ(virtual_grouped.group_size(3), 0);
}

TEST(generic_grouped_array, Slice)
{
  GGroupedArray grouped(CPPType::get<int>(), 4);
  const std::array<int, 4> sizes = {2, 0, 3, 1};
  grouped.initialize_sizes(sizes).typed<int>().copy_from({10, 11, 20, 21, 22, 30});

  const GVGroupedArray virtual_grouped(grouped.as_span());
  const GVGroupedArray sliced = virtual_grouped.slice(IndexRange(1, 3));
  EXPECT_EQ(sliced.size(), 3);
  EXPECT_TRUE(sliced[0].is_empty());
  EXPECT_EQ(sliced[1].typed<int>(), Span<int>({20, 21, 22}));
  EXPECT_EQ(sliced[2].typed<int>(), Span<int>({30}));

  /* Slicing must not copy the flat data array. */
  EXPECT_EQ(sliced.get_grouped_span().data.data(), grouped.data().data());
}

TEST(generic_grouped_array, SliceSingleGroup)
{
  const std::array<int, 2> values = {4, 5};
  const GVGroupedArray virtual_grouped(GSpan(Span<int>(values)), 10);
  const GVGroupedArray sliced = virtual_grouped.slice(IndexRange(2, 3));
  EXPECT_TRUE(sliced.is_single_group());
  EXPECT_EQ(sliced.size(), 3);
  EXPECT_EQ(sliced[0].typed<int>(), Span<int>({4, 5}));
}

}  // namespace blender::tests
