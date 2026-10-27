/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include "BLI_array_utils.hh"
#include "BLI_offset_indices.hh"
#include "NOD_geometry_exec.hh"
#include "NOD_geometry_nodes_lazy_function.hh"
#include "NOD_geometry_nodes_list.hh"
#include "NOD_geometry_nodes_values.hh"

#include "list_function_eval.hh"

namespace blender::nodes {

GVArray ListFieldContext::get_varray_for_input(const FieldInput &field_input,
                                               const IndexMask &mask,
                                               ResourceScope & /*scope*/) const
{
  const auto *id_field_input = dynamic_cast<const bke::IDAttributeFieldInput *>(&field_input);

  const auto *index_field_input = dynamic_cast<const fn::IndexFieldInput *>(&field_input);

  if (id_field_input == nullptr && index_field_input == nullptr) {
    return {};
  }

  return fn::IndexFieldInput::get_index_varray(mask);
}

GListPtr evaluate_field_to_list(GField field, const int64_t count)
{
  const CPPType &cpp_type = field.cpp_type();
  GArray array(cpp_type, count);

  ListFieldContext context{};
  fn::FieldEvaluator evaluator{context, count};
  evaluator.add_with_destination(std::move(field), array);
  evaluator.evaluate();

  return GList::from_garray(std::move(array));
}

SingleToListWrapFunction::SingleToListWrapFunction(const MultiFunction &fn,
                                                   std::shared_ptr<MultiFunction> owned_fn,
                                                   const Span<bool> input_is_list)
    : fn_(fn), owned_fn_(std::move(owned_fn)), param_is_list_(fn.param_amount(), true)
{
  /* Note that the name of the wrapped function can't be used here, because #Signature only
   * stores a pointer to the name. */
  mf::SignatureBuilder builder{"Single to List", signature_};
  int input_i = 0;
  for (const int param_index : fn.param_indices()) {
    const mf::ParamType param_type = fn.param_type(param_index);
    const CPPType &base_type = param_type.data_type().base_type();
    BLI_assert(param_type.data_type().is_single());
    switch (param_type.interface_type()) {
      case mf::ParamType::Input:
        param_is_list_[param_index] = input_is_list[input_i++];
        if (param_is_list_[param_index]) {
          builder.vector_input("Input", base_type);
        }
        else {
          builder.single_input("Input", base_type);
        }
        break;
      case mf::ParamType::Output:
        builder.vector_output("Output", base_type);
        break;
      case mf::ParamType::Mutable:
        /* Fields never use mutable parameters. */
        BLI_assert_unreachable();
        break;
    }
  }
  this->set_signature(&signature_);
}

bool have_same_group_sizes(const GGroupedSpan &a, const GGroupedSpan &b)
{
  if (a.has_constant_group_size() || b.has_constant_group_size()) {
    return a.has_constant_group_size() && b.has_constant_group_size() &&
           a.constant_group_size() == b.constant_group_size();
  }
  const Span<int> a_offsets = a.offsets().data();
  const Span<int> b_offsets = b.offsets().data();
  if (a_offsets.data() == b_offsets.data()) {
    /* Common when one list is computed from the other, because the offsets are shared. */
    return true;
  }
  /* Comparing the offsets is much cheaper than flattening the lists. Offsets of the same sizes
   * that start at a different position are considered different, which should be rare. */
  return a_offsets == b_offsets;
}

/**
 * If all list inputs store their values in a flat array with the same group sizes, return those
 * group sizes. Then the output lists have the same sizes, and the values don't have to be
 * flattened first.
 */
static std::optional<GGroupedSpan> find_shared_list_sizes(const mf::MultiFunction &fn,
                                                          const Span<bool> param_is_list,
                                                          const IndexMask &mask,
                                                          const int64_t array_size,
                                                          mf::Params params)
{
  if (mask.size() != array_size) {
    /* The output lists of unselected elements have to be empty. */
    return std::nullopt;
  }
  std::optional<GGroupedSpan> shared_groups;
  for (const int param_index : fn.param_indices()) {
    if (!param_is_list[param_index] || fn.param_type(param_index).is_output()) {
      continue;
    }
    const CommonVVectorArrayInfo info = params.readonly_vector_input(param_index).common_info();
    if (info.type != CommonVVectorArrayInfo::Type::GroupedSpan) {
      return std::nullopt;
    }
    if (!shared_groups) {
      shared_groups = info.grouped_span();
    }
    else if (!have_same_group_sizes(*shared_groups, info.grouped_span())) {
      return std::nullopt;
    }
  }
  return shared_groups;
}

IndexRange get_values_range(const GGroupedSpan &groups)
{
  if (groups.is_empty()) {
    return {};
  }
  if (groups.has_constant_group_size()) {
    return IndexRange(groups.size() * groups.constant_group_size());
  }
  const Span<int> offsets = groups.offsets().data();
  return IndexRange::from_begin_end(offsets.first(), offsets.last());
}

GGroupedSpan grouped_span_ensure(const GVVectorArray &vectors,
                                 const IndexMask &mask,
                                 std::optional<GVectorArray> &r_storage)
{
  const CommonVVectorArrayInfo info = vectors.common_info();
  if (info.type == CommonVVectorArrayInfo::Type::GroupedSpan) {
    return info.grouped_span();
  }
  const CPPType &type = vectors.type();
  Array<int> sizes(vectors.size(), 0);
  mf::copy_vector_sizes(vectors, mask, sizes);
  GVectorArray &storage = r_storage.emplace(type, vectors.size());
  const GMutableSpan dst = storage.init_sizes(sizes);
  const GGroupedSpan groups = storage.as_span();
  mask.foreach_index([&](const int64_t i) {
    type.copy_construct_n(vectors[i].data(), dst.slice(groups.group_range(i)).data(), sizes[i]);
  });
  return groups;
}

/** Use the value of a single value input for every value in the lists of its element. */
template<typename GroupRangeFn>
static GVArray broadcast_to_lists(const GVArray &values,
                                  const IndexMask &mask,
                                  const int64_t total_size,
                                  const GroupRangeFn &group_range)
{
  const CPPType &type = values.type();
  if (values.is_single()) {
    BUFFER_FOR_CPP_TYPE_VALUE(type, value);
    values.get_internal_single_to_uninitialized(value);
    GVArray result = GVArray::from_single(type, total_size, value);
    type.destruct(value);
    return result;
  }
  GArray<> flat(type, total_size, NoInitialization{});
  mask.foreach_index([&](const int64_t i) {
    const IndexRange range = group_range(i);
    BUFFER_FOR_CPP_TYPE_VALUE(type, value);
    values.get_to_uninitialized(i, value);
    type.fill_construct_n(value, flat.as_mutable_span().slice(range).data(), range.size());
    type.destruct(value);
  });
  return GVArray::from_garray(std::move(flat));
}

/** Call the wrapped function on the values of all lists at once. */
static void call_on_flat_values(const mf::MultiFunction &fn,
                                const int64_t total_size,
                                const Span<GVArray> flat_inputs,
                                const Span<GMutableSpan> flat_outputs,
                                mf::Context context)
{
  if (total_size == 0) {
    return;
  }
  const IndexMask inner_mask(total_size);
  mf::ParamsBuilder inner_params{fn, &inner_mask};
  for (const int param_index : fn.param_indices()) {
    if (fn.param_type(param_index).is_output()) {
      inner_params.add_uninitialized_single_output(flat_outputs[param_index]);
    }
    else {
      inner_params.add_readonly_single_input(flat_inputs[param_index]);
    }
  }
  fn.call_auto(inner_mask, inner_params, context);
}

void SingleToListWrapFunction::call(const IndexMask &mask,
                                    mf::Params params,
                                    mf::Context context) const
{
  /* All output lists are allocated by the caller with the same number of lists. */
  int64_t array_size = -1;
  for (const int param_index : fn_.param_indices()) {
    if (fn_.param_type(param_index).is_output()) {
      BLI_assert(ELEM(array_size, -1, params.vector_output(param_index).size()));
      array_size = params.vector_output(param_index).size();
    }
  }
  if (array_size == -1) {
    /* The function has no outputs, so there is nothing to do. */
    return;
  }
  BLI_assert(array_size >= mask.min_array_size());

  Array<GVArray, 8> flat_inputs(fn_.param_amount());
  Array<GMutableSpan, 8> flat_outputs(fn_.param_amount());

  if (const std::optional<GGroupedSpan> groups = find_shared_list_sizes(
          fn_, param_is_list_, mask, array_size, params))
  {
    /* All lists have the same sizes, so the output lists get those sizes too, and the values of
     * the input lists can be passed to the wrapped function as they are. */
    const IndexRange values_range = get_values_range(*groups);
    for (const int param_index : fn_.param_indices()) {
      if (fn_.param_type(param_index).is_output()) {
        flat_outputs[param_index] = params.vector_output(param_index).init_same_sizes(*groups);
      }
      else if (param_is_list_[param_index]) {
        const CommonVVectorArrayInfo info =
            params.readonly_vector_input(param_index).common_info();
        flat_inputs[param_index] = GVArray::from_span(
            info.grouped_span().data().slice(values_range));
      }
      else {
        flat_inputs[param_index] = broadcast_to_lists(
            params.readonly_single_input(param_index),
            mask,
            values_range.size(),
            [&](const int64_t i) { return groups->group_range(i).shift(-values_range.start()); });
      }
    }
    call_on_flat_values(fn_, values_range.size(), flat_inputs, flat_outputs, context);
    return;
  }

  /* Every output list is as long as the longest input list. Single value inputs don't affect the
   * size, they are used for every value in the lists of their element. */
  Array<int> sizes(array_size, 0);
  bool is_first_input = true;
  for (const int param_index : fn_.param_indices()) {
    if (!param_is_list_[param_index] || fn_.param_type(param_index).is_output()) {
      continue;
    }
    const GVVectorArray &lists = params.readonly_vector_input(param_index);
    if (is_first_input) {
      mf::copy_vector_sizes(lists, mask, sizes);
      is_first_input = false;
    }
    else {
      Array<int> input_sizes(sizes.size(), 0);
      mf::copy_vector_sizes(lists, mask, input_sizes);
      mask.foreach_index_optimized<int64_t>(
          [&](const int64_t i) { sizes[i] = std::max(sizes[i], input_sizes[i]); });
    }
  }

  Array<int> offsets_data(array_size + 1);
  offsets_data.as_mutable_span().drop_back(1).copy_from(sizes);
  const OffsetIndices<int> offsets = offset_indices::accumulate_counts_to_offsets(offsets_data);
  const int64_t total_size = offsets.total_size();

  /* Flatten the inputs into a single array each, repeating shorter lists cyclically and single
   * values for every value in the lists of their element. */
  for (const int param_index : fn_.param_indices()) {
    if (fn_.param_type(param_index).is_output()) {
      flat_outputs[param_index] = params.vector_output(param_index).init_sizes(sizes);
      continue;
    }
    if (!param_is_list_[param_index]) {
      flat_inputs[param_index] = broadcast_to_lists(params.readonly_single_input(param_index),
                                                    mask,
                                                    total_size,
                                                    [&](const int64_t i) { return offsets[i]; });
      continue;
    }
    const CPPType &type = fn_.param_type(param_index).data_type().base_type();
    const GVVectorArray &lists = params.readonly_vector_input(param_index);
    GArray<> flat(type, total_size, NoInitialization{});
    mask.foreach_index([&](const int64_t i) {
      const GSpan src = lists[i];
      const IndexRange dst_range = offsets[i];
      for (const int64_t j : dst_range.index_range()) {
        const void *value = src.is_empty() ? type.default_value() : src[j % src.size()];
        type.copy_construct(value, flat[dst_range[j]]);
      }
    });
    flat_inputs[param_index] = GVArray::from_garray(std::move(flat));
  }

  call_on_flat_values(fn_, total_size, flat_inputs, flat_outputs, context);
}

void SingleToListWrapFunction::hash_unique(UniqueHashBytes &hash) const
{
  static constexpr int8_t id = 0;
  hash.add(&id);
  fn_.hash_unique(hash);
  hash.data.extend(param_is_list_.as_span().cast<std::byte>());
}

SampleIndexFunction::SampleIndexFunction(GListPtr list) : list_(std::move(list))
{
  mf::SignatureBuilder builder{"Sample Index", signature_};
  builder.single_input<int>("Index");
  builder.single_output("Value", list_->cpp_type());
  this->set_signature(&signature_);
}

void SampleIndexFunction::call(const IndexMask &mask,
                               mf::Params params,
                               mf::Context /*context*/) const
{
  const VArraySpan<int> indices = params.readonly_single_input<int>(0, "Index");
  GMutableSpan dst = params.uninitialized_single_output(1, "Value");

  IndexMaskMemory memory;
  const IndexMask valid_indices = array_utils::indices_in_range(
      mask, indices, IndexRange(list_->size()), memory);

  if (valid_indices.size() != mask.size()) {
    const IndexMask invalid_indices = valid_indices.complement(mask, memory);
    list_->cpp_type().fill_construct_indices(
        list_->cpp_type().default_value(), dst.data(), invalid_indices);
  }

  const GList::DataVariant &data = list_->data();
  if (const auto *array_data = std::get_if<nodes::GList::ArrayData>(&data)) {
    const GSpan src(list_->cpp_type(), array_data->data, list_->size());
    valid_indices.foreach_index(
        [&](const int i) { list_->cpp_type().copy_construct(src[indices[i]], dst[i]); });
  }
  else if (const auto *single_data = std::get_if<nodes::GList::SingleData>(&data)) {
    list_->cpp_type().fill_construct_indices(single_data->value, dst.data(), valid_indices);
  }
}

void SampleIndexFunction::hash_unique(UniqueHashBytes &hash) const
{
  static constexpr int8_t id = 0;
  hash.add(&id);
  hash.add(list_.get());
}

static GListPtr create_repeated_list(GListPtr list, const int64_t dst_size)
{
  if (list->size() >= dst_size) {
    return list;
  }
  if (const auto *data = std::get_if<nodes::GList::ArrayData>(&list->data())) {
    const int64_t size = list->size();
    BLI_assert(size > 0);
    const CPPType &cpp_type = list->cpp_type();
    GArray new_data(cpp_type, dst_size, NoInitialization{});
    const int64_t chunks = dst_size / size;
    for (const int64_t i : IndexRange(chunks)) {
      cpp_type.copy_construct_n(data->data, new_data[i * size], size);
    }
    const int64_t last_chunk_size = dst_size % size;
    if (last_chunk_size > 0) {
      cpp_type.copy_construct_n(data->data, new_data[chunks * size], last_chunk_size);
    }

    return GList::from_garray(std::move(new_data));
  }
  if (const auto *data = std::get_if<nodes::GList::SingleData>(&list->data())) {
    const CPPType &cpp_type = list->cpp_type();
    return GList::create(cpp_type, *data, dst_size);
  }
  BLI_assert_unreachable();
  return {};
}

static void add_list_to_params(mf::ParamsBuilder &params,
                               const mf::ParamType &param_type,
                               const GList &list)
{
  const CPPType &cpp_type = param_type.data_type().single_type();
  BLI_assert(cpp_type == list.cpp_type());
  if (const auto *array_data = std::get_if<nodes::GList::ArrayData>(&list.data())) {
    params.add_readonly_single_input(GSpan(cpp_type, array_data->data, list.size()));
  }
  else if (const auto *single_data = std::get_if<nodes::GList::SingleData>(&list.data())) {
    params.add_readonly_single_input(GPointer(cpp_type, single_data->value));
  }
}

[[nodiscard]] static bool execute_multi_function_on_value_variant__list_individual(
    const int64_t output_size,
    const MultiFunction &fn,
    const std::shared_ptr<MultiFunction> &owned_fn,
    const Span<SocketValueVariant *> input_values,
    const Span<SocketValueVariant *> output_values,
    GeoNodesUserData *user_data,
    std::string &r_error_message)
{
  /* Prepare output arrays. */
  Array<Array<SocketValueVariant>, 8> output_lists(output_values.size());
  for (const int output_i : output_values.index_range()) {
    output_lists[output_i].reinitialize(output_size);
  }
  /* Evaluate field inputs. */
  Array<GListPtr, 8> fields_as_lists(input_values.size());
  for (const int input_i : input_values.index_range()) {
    const SocketValueVariant &input_variant = *input_values[input_i];
    if (input_variant.is_context_dependent_field()) {
      fields_as_lists[input_i] = evaluate_field_to_list(input_variant.copy_as<fn::GField>(),
                                                        output_size);
    }
  }

  std::atomic<bool> error_occurred = false;
  Mutex error_mutex;

  /* Evaluate each list index individually, potentially in parallel. */
  threading::parallel_for(IndexRange(output_size), 64, [&](const IndexRange range) {
    Array<SocketValueVariant, 8> inputs(input_values.size());
    Array<SocketValueVariant *, 8> input_ptrs(input_values.size());
    for (const int input_i : input_values.index_range()) {
      input_ptrs[input_i] = &inputs[input_i];
    }
    for (const int iter_i : range) {
      if (error_occurred.load()) {
        return;
      }
      /* Prepare inputs. */
      for (const int input_i : input_values.index_range()) {
        const mf::ParamType param_type = fn.param_type(input_i);
        const CPPType &cpp_type = param_type.data_type().single_type();
        const SocketValueVariant &input_variant = *input_values[input_i];
        SocketValueVariant &elem_input = inputs[input_i];

        auto store_default_single = [&]() {
          void *ptr = elem_input.allocate_single(cpp_type);
          cpp_type.copy_construct(cpp_type.default_value(), ptr);
        };

        auto handle_input_list = [&](const GListPtr &list) {
          if (list) {
            if (list->size() == 0) {
              store_default_single();
            }
            else if (list->cpp_type().is<SocketValueVariant>()) {
              elem_input = list->typed<SocketValueVariant>().varray()[iter_i % list->size()];
            }
            else if (list->cpp_type() == cpp_type) {
              void *ptr = elem_input.allocate_single(cpp_type);
              list->varray().get_to_uninitialized(iter_i % list->size(), ptr);
            }
            else {
              store_default_single();
              BLI_assert_unreachable();
            }
          }
          else {
            store_default_single();
          }
        };

        if (input_variant.is_list()) {
          handle_input_list(*input_variant.get_if<GListPtr>());
        }
        else if (input_variant.is_context_dependent_field()) {
          handle_input_list(fields_as_lists[input_i]);
        }
        else if (input_variant.is_single()) {
          elem_input = input_variant;
        }
        else {
          BLI_assert_unreachable();
        }
      }
      Array<SocketValueVariant *, 8> output_ptrs(output_values.size());
      for (const int output_i : output_values.index_range()) {
        if (output_values[output_i]) {
          output_ptrs[output_i] = &output_lists[output_i][iter_i];
        }
        else {
          /* This output is ignored. */
          output_ptrs[output_i] = nullptr;
        }
      }
      std::string sub_error_message;
      if (!execute_multi_function_on_value_variant(
              fn, owned_fn, input_ptrs, output_ptrs, user_data, sub_error_message))
      {
        std::lock_guard lock{error_mutex};
        error_occurred.store(true);
        r_error_message = sub_error_message;
        return;
      }
    }
  });
  if (error_occurred.load()) {
    return false;
  }
  for (const int output_i : output_values.index_range()) {
    if (output_values[output_i]) {
      output_values[output_i]->emplace<GListPtr>(
          GList::from_container(std::move(output_lists[output_i])));
    }
  }
  return true;
}

[[nodiscard]] bool execute_multi_function_on_value_variant__list(
    const MultiFunction &fn,
    const std::shared_ptr<MultiFunction> &owned_fn,
    const Span<SocketValueVariant *> input_values,
    const Span<SocketValueVariant *> output_values,
    GeoNodesUserData *user_data,
    std::string &r_error_message)
{
  int64_t max_size = 0;
  bool evaluate_individual = false;
  for (const int i : input_values.index_range()) {
    SocketValueVariant &input_variant = *input_values[i];
    const mf::ParamType param_type = fn.param_type(i);
    const CPPType &cpp_type = param_type.data_type().single_type();
    if (input_variant.is_list()) {
      if (GListPtr list = *input_variant.get_if<nodes::GListPtr>()) {
        max_size = std::max(max_size, list->size());
        if (list->cpp_type() != cpp_type) {
          evaluate_individual = true;
        }
      }
    }
  }

  if (evaluate_individual) {
    /* Can't use a single MultiFunction evaluation, because a list contains more complex types. */
    return execute_multi_function_on_value_variant__list_individual(
        max_size, fn, owned_fn, input_values, output_values, user_data, r_error_message);
  }

  const IndexMask mask(max_size);
  mf::ParamsBuilder params{fn, &mask};
  mf::ContextBuilder context;
  context.user_data(user_data);

  Array<GListPtr, 8> input_lists(input_values.size());
  for (const int i : input_values.index_range()) {
    const mf::ParamType param_type = fn.param_type(params.next_param_index());
    const CPPType &cpp_type = param_type.data_type().single_type();
    SocketValueVariant &input_variant = *input_values[i];
    if (input_variant.is_single()) {
      const void *value = input_variant.get().get();
      params.add_readonly_single_input(GPointer(cpp_type, value));
    }
    else if (input_variant.is_list()) {
      GListPtr list_ptr = std::move(*input_variant.get_if<GListPtr>());
      if (!list_ptr || list_ptr->size() == 0) {
        params.add_readonly_single_input(GPointer(cpp_type, cpp_type.default_value()));
        continue;
      }
      input_lists[i] = create_repeated_list(std::move(list_ptr), max_size);
      add_list_to_params(params, param_type, *input_lists[i]);
    }
    else if (input_variant.is_context_dependent_field()) {
      fn::GField field = std::move(*input_variant.get_if<fn::GField>());
      input_lists[i] = evaluate_field_to_list(std::move(field), max_size);
      add_list_to_params(params, param_type, *input_lists[i]);
    }
    else {
      /* This function should not be called when there are other types like grids in the inputs. */
      BLI_assert_unreachable();
      params.add_readonly_single_input(GPointer(cpp_type, cpp_type.default_value()));
    }
  }
  for (const int i : output_values.index_range()) {
    if (output_values[i] == nullptr) {
      params.add_ignored_single_output("");
      continue;
    }
    SocketValueVariant &output_variant = *output_values[i];
    const mf::ParamType param_type = fn.param_type(params.next_param_index());
    const CPPType &cpp_type = param_type.data_type().single_type();
    GArray array(cpp_type, max_size, NoInitialization{});

    params.add_uninitialized_single_output(GMutableSpan(cpp_type, array.data(), max_size));
    output_variant.emplace<GListPtr>(GList::from_garray(std::move(array)));
  }
  fn.call(mask, params, context);
  return true;
}

}  // namespace blender::nodes
