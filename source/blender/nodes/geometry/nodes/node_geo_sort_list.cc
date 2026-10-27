/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_array_utils.hh"
#include "BLI_index_mask.hh"

#include "BLI_resource_scope.hh"
#include "FN_field.hh"
#include "FN_field_evaluation.hh"
#include "GEO_reorder.hh"

#include "NOD_geometry_nodes_bundle.hh"
#include "NOD_geometry_nodes_closure.hh"
#include "NOD_geometry_nodes_list.hh"
#include "NOD_geometry_nodes_values.hh"
#include "NOD_rna_define.hh"
#include "NOD_socket.hh"
#include "NOD_socket_search_link.hh"

#include "RNA_enum_types.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "list_function_eval.hh"
#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_sort_list_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  const bNode *node = b.node_or_null();
  if (!node) {
    return;
  }

  b.use_custom_socket_order();
  b.allow_any_socket_order();
  b.add_default_layout();

  const auto type = eNodeSocketDatatype(node->custom1);
  b.add_input(type, "List"_ustr).structure_type(StructureType::ListField).hide_value();
  b.add_output(type, "List"_ustr)
      .propagate_all({0})
      .inferred_structure_type({0})
      .align_with_previous();

  b.add_input<decl::Bool>("Selection"_ustr)
      .default_value(true)
      .hide_value()
      .structure_type(StructureType::Dynamic)
      .description("Whether each element should participate in sorting");
  b.add_input<decl::Int>("Group ID"_ustr)
      .default_value(0)
      .hide_value()
      .structure_type(StructureType::Dynamic)
      .description("Elements with the same Group ID are sorted together");
  b.add_input<decl::Float>("Sort Weight"_ustr)
      .default_value(0.0f)
      .hide_value()
      .structure_type(StructureType::Dynamic)
      .description("A field or list of values that will determine the sorted order");
}

static void node_layout(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "socket_type", UI_ITEM_NONE, "", ICON_NONE);
}

class SocketSearchOp {
 public:
  UString socket_name;
  eNodeSocketDatatype socket_type;
  void operator()(LinkSearchOpParams &params)
  {
    bNode &node = params.add_node("GeometryNodeSortList"_ustr);
    node.custom1 = socket_type;
    params.update_and_connect_available_socket(node, socket_name);
  }
};

static void node_gather_link_searches(GatherLinkSearchOpParams &params)
{
  const eNodeSocketDatatype socket_type = eNodeSocketDatatype(params.other_socket().type);
  if (params.in_out() == SOCK_IN) {
    if (params.node_tree().typeinfo->validate_link(socket_type, SOCK_FLOAT)) {
      params.add_item(IFACE_("Sort Weight"), SocketSearchOp{"Sort Weight"_ustr, SOCK_FLOAT});
    }
    params.add_item(IFACE_("List"), SocketSearchOp{"List"_ustr, socket_type});
  }
  else {
    params.add_item(IFACE_("List"), SocketSearchOp{"List"_ustr, socket_type});
  }
}

template<typename T>
static void get_varray_or_evaluate(const int list_size,
                                   bke::SocketValueVariant &value,
                                   ResourceScope &scope,
                                   fn::FieldEvaluator &field_evaluator,
                                   const T &default_value,
                                   VArray<T> &r_varray)
{
  if (value.is_context_dependent_field()) {
    field_evaluator.add(value.extract<fn::Field<T>>(), &r_varray);
  }
  else if (value.is_list()) {
    auto list = value.extract<GListPtr>();
    if (list && list->size() == list_size) {
      r_varray = scope.add_value(std::move(list))->varray().typed<T>();
    }
    else {
      r_varray = VArray<T>::from_single(default_value, list_size);
    }
  }
  else {
    r_varray = VArray<T>::from_single(value.extract<T>(), list_size);
  }
}

class SortListFunction : public mf::MultiFunction {
 private:
  mf::Signature signature_;

 public:
  SortListFunction(const CPPType &base_type)
  {
    mf::SignatureBuilder builder{"Sort List", signature_};
    builder.vector_input("List", base_type);
    builder.vector_input<bool>("Selection");
    builder.vector_input<int>("Group ID");
    builder.vector_input<float>("Sort Weight");
    builder.vector_output("List", base_type);
    this->set_signature(&signature_);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const GVVectorArray &lists = params.readonly_vector_input(0, "List");
    const VVectorArray<bool> selections = params.readonly_vector_input<bool>(1, "Selection");
    const VVectorArray<int> group_ids = params.readonly_vector_input<int>(2, "Group ID");
    const VVectorArray<float> weights = params.readonly_vector_input<float>(3, "Sort Weight");
    GVectorArray &result = params.vector_output(4, "List");
    const CPPType &type = result.type();

    std::optional<GVectorArray> lists_storage;
    const GGroupedSpan groups = grouped_span_ensure(lists, mask, lists_storage);

    GMutableSpan dst;
    if (mask.size() == groups.size()) {
      dst = result.init_same_sizes(groups);
    }
    else {
      Array<int> sizes(result.size(), 0);
      mf::copy_vector_sizes(lists, mask, sizes);
      dst = result.init_sizes(sizes);
    }

    /* The index in the flat array of all lists of the value at each sorted position. */
    Array<int> flat_indices(dst.size());
    const GGroupedSpan dst_groups = result.as_span();
    mask.foreach_index([&](const int64_t i) {
      const IndexRange src_range = groups.group_range(i);
      MutableSpan<int> group_indices = flat_indices.as_mutable_span().slice(
          dst_groups.group_range(i));
      const int size = int(src_range.size());
      if (size <= 1) {
        array_utils::fill_index_range<int>(group_indices, int(src_range.start()));
        return;
      }
      /* Repeat shorter lists so that a single value applies to every list value. */
      auto repeated = [&]<typename T>(const Span<T> src, const T &fallback) {
        return VArray<T>::from_func(size, [src, fallback](const int64_t index) {
          return src.is_empty() ? fallback : src[index % src.size()];
        });
      };
      IndexMaskMemory memory;
      const IndexMask selection = IndexMask::from_bools(
          IndexRange(size), repeated(selections[i], true), memory);
      const std::optional<Array<int>> sorted = geometry::sort_indices_by_weights(
          size, selection, repeated(group_ids[i], 0), repeated(weights[i], 0.0f));
      if (!sorted) {
        array_utils::fill_index_range<int>(group_indices, int(src_range.start()));
        return;
      }
      for (const int dst_i : group_indices.index_range()) {
        group_indices[dst_i] = int(src_range[(*sorted)[dst_i]]);
      }
    });

    if (!type.is_trivial) {
      type.value_initialize_n(dst.data(), dst.size());
    }
    array_utils::gather(groups.data(), flat_indices, dst);
  }
};

static void exec_list_field(GeoNodeExecParams &params, fn::GListField list_field)
{
  bke::SocketValueVariant selection = params.extract_input<bke::SocketValueVariant>(
      "Selection"_ustr);
  bke::SocketValueVariant group_id = params.extract_input<bke::SocketValueVariant>(
      "Group ID"_ustr);
  bke::SocketValueVariant weight = params.extract_input<bke::SocketValueVariant>(
      "Sort Weight"_ustr);

  auto fn = std::make_shared<SortListFunction>(list_field.cpp_type());
  bke::SocketValueVariant list_variant = bke::SocketValueVariant::from(std::move(list_field));
  bke::SocketValueVariant output_value;
  std::string error_message;
  if (!execute_multi_function_on_value_variant(std::move(fn),
                                               {&list_variant, &selection, &group_id, &weight},
                                               {&output_value},
                                               params.user_data(),
                                               error_message))
  {
    params.error_message_add(NodeWarningType::Error, std::move(error_message));
    params.set_default_remaining_outputs();
    return;
  }
  params.set_output("List"_ustr, std::move(output_value));
}

static void node_geo_exec(GeoNodeExecParams params)
{
  bke::SocketValueVariant list_value = params.extract_input<bke::SocketValueVariant>("List"_ustr);
  if (list_value.is_list_field()) {
    exec_list_field(params, list_value.extract_list_field());
    return;
  }
  GListPtr list = list_value.extract<GListPtr>();
  if (!list) {
    params.set_default_remaining_outputs();
    return;
  }

  const int list_size = list->size();
  if (list_size <= 1) {
    params.set_output("List"_ustr, std::move(list));
    return;
  }

  auto selection_variant = params.extract_input<bke::SocketValueVariant>("Selection"_ustr);
  auto group_id_variant = params.extract_input<bke::SocketValueVariant>("Group ID"_ustr);
  auto weights_variant = params.extract_input<bke::SocketValueVariant>("Sort Weight"_ustr);

  ResourceScope scope;

  ListFieldContext field_context;
  fn::FieldEvaluator field_evaluator(field_context, list_size);

  if (selection_variant.is_context_dependent_field()) {
    field_evaluator.set_selection(selection_variant.extract<fn::Field<bool>>());
  }
  else if (selection_variant.is_list()) {
    auto fn = fn::FieldOperation::from(
        std::make_shared<SampleIndexFunction>(selection_variant.extract<GListPtr>()),
        {fn::IndexFieldInput::get_field()});
    field_evaluator.set_selection(fn::Field<bool>(std::move(fn)));
  }
  else {
    field_evaluator.set_selection(fn::Field<bool>(selection_variant.extract<bool>()));
  }

  VArray<int> group_id;
  get_varray_or_evaluate(list_size, group_id_variant, scope, field_evaluator, 0, group_id);

  VArray<float> weights;
  get_varray_or_evaluate(list_size, weights_variant, scope, field_evaluator, 0.0f, weights);

  field_evaluator.evaluate();
  const IndexMask selection = field_evaluator.get_evaluated_selection_as_mask();

  const std::optional<Array<int>> sorted = geometry::sort_indices_by_weights(
      list_size, selection, group_id, weights);
  if (!sorted) {
    params.set_output("List"_ustr, std::move(list));
    return;
  }

  const CPPType &type = list->cpp_type();
  const GList::DataVariant &list_data = list->data();

  if (std::get_if<GList::SingleData>(&list_data)) {
    params.set_output("List"_ustr, std::move(list));
    return;
  }

  if (const auto *array_data = std::get_if<GList::ArrayData>(&list_data)) {
    GList::ArrayData sorted_array_data = GList::ArrayData::ForConstructed(type, list_size);
    const GSpan src_span(type, array_data->data, list_size);
    GMutableSpan dst_span = sorted_array_data.span_for_write(type, list_size);
    type.to_static_type<float,
                        float2,
                        float3,
                        float4,
                        int,
                        int2,
                        bool,
                        int8_t,
                        short2,
                        ColorGeometry4f,
                        ColorGeometry4b,
                        math::Quaternion,
                        float4x4,
                        nodes::MenuValue,
                        std::string,
                        nodes::BundlePtr,
                        nodes::ClosurePtr,
                        GeometrySet,
                        Material *,
                        Object *,
                        Collection *,
                        Image *,
                        VFont *,
                        Scene *,
                        bSound *>([&]<typename T>() {
      array_utils::gather(src_span.typed<T>(), sorted->as_span(), dst_span.typed<T>());
    });

    GListPtr sorted_list = GList::create(type, std::move(sorted_array_data), list_size);
    params.set_output("List"_ustr, std::move(sorted_list));
    return;
  }

  params.set_default_remaining_outputs();
}

static void node_rna(StructRNA *srna)
{
  RNA_def_node_enum(
      srna,
      "socket_type",
      "Socket Type",
      "",
      rna_enum_node_socket_data_type_items,
      NOD_inline_enum_accessors(custom1),
      SOCK_FLOAT,
      [](bContext * /*C*/, PointerRNA *ptr, PropertyRNA * /*prop*/, bool *r_free) {
        *r_free = true;
        const bNodeTree &ntree = *reinterpret_cast<bNodeTree *>(ptr->owner_id);
        bke::bNodeTreeType *ntree_type = ntree.typeinfo;
        return enum_items_filter(
            rna_enum_node_socket_data_type_items, [&](const EnumPropertyItem &item) -> bool {
              bke::bNodeSocketType *socket_type = bke::node_socket_type_find_static(item.value);
              return ntree_type->valid_socket_type(ntree_type, socket_type);
            });
      });
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeSortList"_ustr);
  ntype.ui_name = "Sort List";
  ntype.ui_description = "Sort a list based on weights";
  ntype.nclass = NODE_CLASS_CONVERTER;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.draw_buttons = node_layout;
  ntype.declare = node_declare;
  ntype.gather_link_search_ops = node_gather_link_searches;
  bke::node_register_type(ntype);
  node_rna(ntype.rna_ext.srna);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_sort_list_cc
