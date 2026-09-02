/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "BLI_generic_virtual_vector_array.hh"

namespace blender::tests {

TEST(generic_virtual_vector_array, GroupedSpan)
{
  GGroupedArray grouped(CPPType::get<int>(), 3);
  const std::array<int, 3> sizes = {1, 2, 0};
  grouped.initialize_sizes(sizes).typed<int>().copy_from({5, 6, 7});

  const GVVectorArray_For_GGroupedSpan vectors(grouped.as_span());
  EXPECT_EQ(vectors.size(), 3);
  EXPECT_EQ(vectors.get_vector_size(1), 2);
  EXPECT_EQ(vectors[1].typed<int>(), Span<int>({6, 7}));
  EXPECT_TRUE(vectors[2].is_empty());
  EXPECT_FALSE(vectors.is_single_vector());

  const CommonVVectorArrayInfo info = vectors.common_info();
  EXPECT_EQ(info.type, CommonVVectorArrayInfo::Type::GroupedSpan);
  EXPECT_EQ(info.grouped_span().data.data(), grouped.data().data());
}

TEST(generic_virtual_vector_array, SingleGSpan)
{
  const std::array<int, 2> values = {4, 5};
  const GVVectorArray_For_SingleGSpan vectors(GSpan(Span<int>(values)), 100);
  EXPECT_EQ(vectors.size(), 100);
  EXPECT_TRUE(vectors.is_single_vector());
  for (const int64_t i : {int64_t(0), int64_t(50), int64_t(99)}) {
    EXPECT_EQ(vectors.get_vector_size(i), 2);
    EXPECT_EQ(vectors[i].typed<int>(), Span<int>({4, 5}));
  }

  const CommonVVectorArrayInfo info = vectors.common_info();
  EXPECT_EQ(info.type, CommonVVectorArrayInfo::Type::Single);
  EXPECT_EQ(info.single_vector().size(), 2);
}

TEST(generic_virtual_vector_array, SliceGroupedSpan)
{
  GGroupedArray grouped(CPPType::get<int>(), 4);
  const std::array<int, 4> sizes = {2, 0, 3, 1};
  grouped.initialize_sizes(sizes).typed<int>().copy_from({10, 11, 20, 21, 22, 30});

  const GVVectorArray_For_GGroupedSpan vectors(grouped.as_span());
  const GVVectorArray_For_SlicedGVVectorArray sliced(vectors, IndexRange(1, 3));
  EXPECT_EQ(sliced.size(), 3);
  EXPECT_TRUE(sliced[0].is_empty());
  EXPECT_EQ(sliced[1].typed<int>(), Span<int>({20, 21, 22}));
  EXPECT_EQ(sliced[2].typed<int>(), Span<int>({30}));
  EXPECT_EQ(sliced.get_vector_size(1), 3);

  /* The fast path survives slicing, and the flat data array is not copied. */
  const CommonVVectorArrayInfo info = sliced.common_info();
  EXPECT_EQ(info.type, CommonVVectorArrayInfo::Type::GroupedSpan);
  EXPECT_EQ(info.grouped_span().data.data(), grouped.data().data());
  EXPECT_EQ(info.grouped_span().size(), 3);
}

TEST(generic_virtual_vector_array, SliceSingleGSpan)
{
  const std::array<int, 2> values = {4, 5};
  const GVVectorArray_For_SingleGSpan vectors(GSpan(Span<int>(values)), 10);
  const GVVectorArray_For_SlicedGVVectorArray sliced(vectors, IndexRange(2, 3));
  EXPECT_EQ(sliced.size(), 3);
  EXPECT_TRUE(sliced.is_single_vector());
  EXPECT_EQ(sliced[0].typed<int>(), Span<int>({4, 5}));
  EXPECT_EQ(sliced.common_info().type, CommonVVectorArrayInfo::Type::Single);
}

TEST(generic_virtual_vector_array, Typed)
{
  GGroupedArray grouped(CPPType::get<int>(), 2);
  const std::array<int, 2> sizes = {1, 2};
  grouped.initialize_sizes(sizes).typed<int>().copy_from({1, 2, 3});

  const GVVectorArray_For_GGroupedSpan generic(grouped.as_span());
  const VVectorArray<int> vectors(generic);
  EXPECT_EQ(vectors.size(), 2);
  EXPECT_EQ(vectors[0], Span<int>({1}));
  EXPECT_EQ(vectors[1], Span<int>({2, 3}));
  EXPECT_EQ(vectors.get_vector_size(1), 2);
}

}  // namespace blender::tests
