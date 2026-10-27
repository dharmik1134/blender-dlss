/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_array.hh"
#include "BLI_array_utils.hh"
#include "BLI_kdtree_new.hh"
#include "BLI_linear_allocator.hh"
#include "BLI_offset_indices.hh"
#include "BLI_resource_scope.hh"
#include "BLI_task.hh"

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_index_of_nearest_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Vector>("Position"_ustr)
      .default_input_type(NODE_DEFAULT_INPUT_POSITION_FIELD)
      .structure_type(StructureType::Field);
  b.add_input<decl::Int>("Group ID"_ustr).structure_type(StructureType::Field).hide_value();
  b.add_input<decl::Int>("Count"_ustr)
      .default_value(1)
      .min(0)
      .structure_type(StructureType::Field)
      .description("Maximum number of nearest elements to output for each element");

  b.add_output<decl::Int>("Index"_ustr)
      .structure_type(StructureType::ListField)
      .propagate_references()
      .description(
          "Indices of the nearest elements in the same group, sorted by distance. The list is "
          "shorter than \"Count\" if the group does not have enough other elements");
}

/**
 * Find the elements closest to \a index, not including \a index itself. The results are sorted by
 * distance, closest first.
 *
 * \note One more neighbor than necessary is looked up, because the element itself is usually
 * among the closest ones and has to be skipped.
 */
static void find_nearest_non_self_n(const KDTree<float3> &tree,
                                    const float3 &position,
                                    const int index,
                                    Vector<KDTree<float3>::Nearest, 16> &buffer,
                                    MutableSpan<int> r_indices)
{
  if (r_indices.size() == 1) {
    r_indices.first() = tree.find_nearest_filtered(
        position, [index](const int other) { return other != index; });
    return;
  }
  buffer.resize(r_indices.size() + 1);
  const int found = tree.find_nearest_n(position, buffer);
  int dst_i = 0;
  for (const int i : IndexRange(found)) {
    const int other = buffer[i].index;
    if (other == index) {
      continue;
    }
    if (dst_i == r_indices.size()) {
      break;
    }
    r_indices[dst_i] = other;
    dst_i++;
  }
  /* Can only happen if the tree contains fewer elements than expected. */
  r_indices.drop_front(dst_i).fill(0);
}

static void find_neighbors(const KDTree<float3> &tree,
                           const Span<float3> positions,
                           const IndexMask &mask,
                           const OffsetIndices<int> offsets,
                           MutableSpan<int> r_indices)
{
  threading::parallel_for(mask.index_range(), 1024, [&](const IndexRange range) {
    Vector<KDTree<float3>::Nearest, 16> buffer;
    mask.slice(range).foreach_index([&](const int index) {
      const IndexRange dst_range = offsets[index];
      if (!dst_range.is_empty()) {
        find_nearest_non_self_n(tree, positions[index], index, buffer, r_indices.slice(dst_range));
      }
    });
  });
}

static void find_neighbors(const KDTree<float3> &tree,
                           const Span<float3> positions,
                           const Span<int> indices,
                           const OffsetIndices<int> offsets,
                           MutableSpan<int> r_indices)
{
  threading::parallel_for(indices.index_range(), 1024, [&](const IndexRange range) {
    Vector<KDTree<float3>::Nearest, 16> buffer;
    for (const int index : indices.slice(range)) {
      const IndexRange dst_range = offsets[index];
      if (!dst_range.is_empty()) {
        find_nearest_non_self_n(tree, positions[index], index, buffer, r_indices.slice(dst_range));
      }
    }
  });
}

class IndexOfNearestFieldInput final : public bke::GeometryFieldInput {
 private:
  const Field<float3> positions_field_;
  const Field<int> group_field_;
  const Field<int> count_field_;

 public:
  IndexOfNearestFieldInput(Field<float3> positions_field,
                           Field<int> group_field,
                           Field<int> count_field)
      : bke::GeometryFieldInput(mf::DataType::ForVector<int>(), "Index of Nearest"),
        positions_field_(std::move(positions_field)),
        group_field_(std::move(group_field)),
        count_field_(std::move(count_field))
  {
  }

  const GVVectorArray *get_vector_for_context(const bke::GeometryFieldContext &context,
                                              const IndexMask &mask,
                                              ResourceScope &scope) const final
  {
    if (!context.attributes()) {
      return nullptr;
    }
    const int domain_size = context.attributes()->domain_size(context.domain());

    fn::FieldEvaluator evaluator{context, domain_size};
    evaluator.add(positions_field_);
    evaluator.add(group_field_);
    evaluator.add(count_field_);
    evaluator.evaluate();
    const VArraySpan<float3> positions = evaluator.get_evaluated<float3>(0);
    const VArray<int> group_ids = evaluator.get_evaluated<int>(1);
    const VArray<int> counts = evaluator.get_evaluated<int>(2);

    /* The size of each output list is limited by the number of other elements in the group. The
     * offsets are implicitly shared, so that lists computed from these lists can reuse them. */
    auto *offsets_sharing_info = new ImplicitSharedValue<Array<int>>(mask.min_array_size() + 1, 0);
    scope.add_value(ImplicitSharingPtr<>(offsets_sharing_info));
    MutableSpan<int> offset_data = offsets_sharing_info->data;
    const auto build_offsets = [&](const auto &get_group_size) {
      mask.foreach_index(
          [&](const int i) { offset_data[i] = std::clamp(counts[i], 0, get_group_size(i) - 1); });
      return offset_indices::accumulate_counts_to_offsets(offset_data);
    };
    const auto build_result = [&](const OffsetIndices<int> offsets, const Span<int> indices) {
      return &scope.construct<GVVectorArray_For_GGroupedSpan>(
          GGroupedSpan(offsets, GSpan(indices), offsets_sharing_info));
    };

    /* With a full mask, we can run query's in the tree's internal index order, which can be much
     * faster because neighboring indices will be spatially contiguous and therefore make better
     * use of caches during traversal. Even with scattered writes from multiple threads, lookup
     * cost dominates and this is a significant performance improvement. */
    const bool query_all = mask.size() == domain_size;

    if (group_ids.is_single()) {
      const OffsetIndices<int> offsets = build_offsets(
          [&](const int /*i*/) { return domain_size; });
      MutableSpan<int> result = scope.construct<Array<int>>(offsets.total_size());
      if (result.is_empty()) {
        return build_result(offsets, result);
      }
      const KDTree<float3> tree(positions);
      if (query_all) {
        find_neighbors(tree, positions, tree.tree_indices(), offsets, result);
      }
      else {
        find_neighbors(tree, positions, mask, offsets, result);
      }
      return build_result(offsets, result);
    }
    const VArraySpan<int> group_ids_span(group_ids);

    Array<int> group_indices(domain_size);
    const int groups_num = array_utils::group_ids_to_indices(
        group_ids_span, IndexMask(domain_size), group_indices);

    Array<int> tree_offset_data;
    Array<int> tree_index_data;
    const GroupedSpan<int> tree_indices_by_group = offset_indices::build_groups_from_indices(
        group_indices, groups_num, tree_offset_data, tree_index_data);

    const OffsetIndices<int> offsets = build_offsets(
        [&](const int i) { return int(tree_indices_by_group[group_indices[i]].size()); });
    MutableSpan<int> result = scope.construct<Array<int>>(offsets.total_size());
    if (result.is_empty()) {
      return build_result(offsets, result);
    }

    /* When only some elements are looked up, they are grouped separately. */
    GroupedSpan<int> lookup_indices_by_group;
    Array<int> lookup_offset_data;
    Array<int> lookup_index_data;
    if (!query_all) {
      Array<int> lookup_group_indices(mask.size());
      array_utils::gather(group_indices.as_span(), mask, lookup_group_indices.as_mutable_span());
      lookup_indices_by_group = offset_indices::build_groups_from_indices(
          lookup_group_indices, groups_num, lookup_offset_data, lookup_index_data, mask);
    }

    /* The grain size should be larger as each tree gets smaller. */
    const int avg_tree_size = domain_size / groups_num;
    const int grain_size = std::max(8192 / avg_tree_size, 1);
    threading::parallel_for(IndexRange(groups_num), grain_size, [&](const IndexRange range) {
      AlignedBuffer<4096, 8> tree_buffer;
      for (const int group_index : range) {
        if (!query_all && lookup_indices_by_group[group_index].is_empty()) {
          continue;
        }
        LinearAllocator<> tree_memory;
        tree_memory.provide_buffer(tree_buffer);
        const KDTree<float3> tree(positions, tree_indices_by_group[group_index], tree_memory);
        find_neighbors(tree,
                       positions,
                       query_all ? tree.tree_indices() : lookup_indices_by_group[group_index],
                       offsets,
                       result);
      }
    });

    return build_result(offsets, result);
  }

  void foreach_recursive_field(FunctionRef<void(const GField &)> fn) const override
  {
    fn(positions_field_);
    fn(group_field_);
    fn(count_field_);
  }

  void hash_unique(UniqueHashBytes &hash, fn::FieldHashDeep &deep_hash_cache) const override
  {
    static constexpr int8_t id = 0;
    hash.add(&id);
    hash.add(deep_hash_cache.ensure(positions_field_));
    hash.add(deep_hash_cache.ensure(group_field_));
    hash.add(deep_hash_cache.ensure(count_field_));
  }

  std::optional<AttrDomain> preferred_domain(const GeometryComponent &component) const final
  {
    return bke::try_detect_field_domain(component, positions_field_);
  }
};

static void node_geo_exec(GeoNodeExecParams params)
{
  Field<float3> position_field = params.extract_input<Field<float3>>("Position"_ustr);
  Field<int> group_field = params.extract_input<Field<int>>("Group ID"_ustr);
  Field<int> count_field = params.extract_input<Field<int>>("Count"_ustr);

  params.set_output("Index"_ustr,
                    GListField::from_input<IndexOfNearestFieldInput>(std::move(position_field),
                                                                     std::move(group_field),
                                                                     std::move(count_field)));
}

static void node_register()
{
  static bke::bNodeType ntype;

  geo_node_type_base(&ntype, "GeometryNodeIndexOfNearest"_ustr, GEO_NODE_INDEX_OF_NEAREST);
  ntype.ui_name = "Index of Nearest";
  ntype.ui_description =
      "Find the nearest element in a group. Similar to the \"Sample Nearest\" node";
  ntype.enum_name_legacy = "INDEX_OF_NEAREST";
  ntype.nclass = NODE_CLASS_CONVERTER;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.declare = node_declare;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_index_of_nearest_cc
