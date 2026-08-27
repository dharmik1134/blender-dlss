/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_array.hh"
#include "BLI_array_utils.hh"
#include "BLI_kdtree.hh"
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

static KDTree<float3> *build_kdtree(const Span<float3> positions, const Span<int> indices)
{
  KDTree<float3> *tree = kdtree_new<float3>(indices.size());
  for (const int index : indices) {
    kdtree_insert<float3>(tree, index, positions[index]);
  }
  kdtree_balance<float3>(tree);
  return tree;
}

/**
 * Find the elements closest to \a index, not including \a index itself. The results are sorted by
 * distance, closest first.
 *
 * \note One more neighbor than necessary is looked up, because the element itself is always among
 * the closest ones and has to be skipped.
 */
static void find_nearest_neighbors(const KDTree<float3> &tree,
                                   const float3 &position,
                                   const int index,
                                   MutableSpan<KDTreeNearest<float3>> buffer,
                                   MutableSpan<int> r_indices)
{
  const int found = kdtree_find_nearest_n<float3>(
      &tree, position, buffer.data(), uint(buffer.size()));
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

/**
 * Map every element to the index of the group it is in, and group all elements by that index.
 */
static GroupedSpan<int> group_elements(const Span<int> group_ids,
                                       const VectorSet<int> &group_indexing,
                                       MutableSpan<int> r_group_index_by_element,
                                       Array<int> &r_offset_data,
                                       Array<int> &r_index_data)
{
  threading::parallel_for(group_ids.index_range(), 2048, [&](const IndexRange range) {
    for (const int i : range) {
      r_group_index_by_element[i] = group_indexing.index_of(group_ids[i]);
    }
  });
  return offset_indices::build_groups_from_indices(
      r_group_index_by_element, group_indexing.size(), r_offset_data, r_index_data);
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
      : bke::GeometryFieldInput(mf::DataType::ForList<int>(), "Index of Nearest"),
        positions_field_(std::move(positions_field)),
        group_field_(std::move(group_field)),
        count_field_(std::move(count_field))
  {
  }

  GVGroupedArray get_grouped_for_context(const bke::GeometryFieldContext &context,
                                         const IndexMask &mask,
                                         ResourceScope &scope) const final
  {
    const int array_size = mask.min_array_size();
    const CPPType &type = CPPType::get<int>();
    if (!context.attributes()) {
      return GVGroupedArray::from_empty(type, array_size);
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

    /* Group all elements by their group ID, and find the elements to look up in every group. */
    Array<int> group_index_by_element(domain_size, 0);
    Array<int> offset_data;
    Array<int> index_data;
    Array<int> lookup_offset_data;
    Array<int> lookup_index_data;
    GroupedSpan<int> elements_by_group;
    GroupedSpan<int> lookups_by_group;
    if (group_ids.is_single()) {
      offset_data = {0, domain_size};
      index_data.reinitialize(domain_size);
      array_utils::fill_index_range(index_data.as_mutable_span());
      elements_by_group = GroupedSpan<int>(OffsetIndices<int>(offset_data.as_span()), index_data);

      lookup_offset_data = {0, int(mask.size())};
      lookup_index_data.reinitialize(mask.size());
      mask.to_indices<int>(lookup_index_data);
      lookups_by_group = GroupedSpan<int>(OffsetIndices<int>(lookup_offset_data.as_span()),
                                          lookup_index_data);
    }
    else {
      const VArraySpan<int> group_ids_span(group_ids);
      const VectorSet<int> group_indexing(group_ids_span);
      elements_by_group = group_elements(
          group_ids_span, group_indexing, group_index_by_element, offset_data, index_data);

      Array<int> lookup_group_indices(mask.size());
      mask.foreach_index_optimized<int>([&](const int i, const int pos) {
        lookup_group_indices[pos] = group_index_by_element[i];
      });
      lookups_by_group = offset_indices::build_groups_from_indices(lookup_group_indices,
                                                                   group_indexing.size(),
                                                                   lookup_offset_data,
                                                                   lookup_index_data,
                                                                   mask);
    }

    /* The size of each output list is limited by the number of other elements in the group. */
    Array<int> &offsets_data = scope.construct<Array<int>>(array_size + 1, 0);
    mask.foreach_index([&](const int64_t i) {
      const int group = group_index_by_element[i];
      const int others_num = int(elements_by_group[group].size()) - 1;
      offsets_data[i] = std::clamp(counts[i], 0, others_num);
    });
    const OffsetIndices<int> offsets = offset_indices::accumulate_counts_to_offsets(offsets_data);

    Array<int> &result = scope.construct<Array<int>>(offsets.total_size());

    const int groups_num = elements_by_group.size();
    threading::parallel_for(
        IndexRange(groups_num),
        512,
        [&](const IndexRange range) {
          for (const int group : range) {
            const Span<int> lookups = lookups_by_group[group];
            if (lookups.is_empty()) {
              continue;
            }
            const Span<int> elements = elements_by_group[group];
            KDTree<float3> *tree = build_kdtree(positions, elements);
            /* The lookups within a group are processed in parallel as well, because there is
             * often just a single large group. */
            threading::parallel_for(
                lookups.index_range(), 1024, [&](const IndexRange lookups_range) {
                  Vector<KDTreeNearest<float3>> nearest_buffer;
                  for (const int i : lookups.slice(lookups_range)) {
                    const IndexRange dst_range = offsets[i];
                    if (dst_range.is_empty()) {
                      continue;
                    }
                    nearest_buffer.reinitialize(dst_range.size() + 1);
                    find_nearest_neighbors(*tree,
                                           positions[i],
                                           i,
                                           nearest_buffer,
                                           result.as_mutable_span().slice(dst_range));
                  }
                });
            kdtree_free<float3>(tree);
          }
        },
        threading::individual_task_sizes(
            [&](const int group) { return elements_by_group[group].size(); }, domain_size));

    return GVGroupedArray(GGroupedSpan(offsets, GSpan(result.as_span())));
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
                    GField::from_input<IndexOfNearestFieldInput>(std::move(position_field),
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
