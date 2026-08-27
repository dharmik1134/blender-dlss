/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "NOD_geometry_nodes_list.hh"
#include "NOD_rna_define.hh"
#include "NOD_socket.hh"
#include "NOD_socket_search_link.hh"

#include "RNA_enum_types.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_list_length_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  const bNode *node = b.node_or_null();

  if (node != nullptr) {
    const eNodeSocketDatatype type = eNodeSocketDatatype(node->custom1);
    b.add_input(type, "List"_ustr).structure_type(StructureType::ListField).hide_value();
  }

  b.add_output<decl::Int>("Length"_ustr).inferred_structure_type({0}).list_reduced_inputs({0});
}

static void node_layout(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "data_type", UI_ITEM_NONE, "", ICON_NONE);
}

class SocketSearchOp {
 public:
  UString socket_name;
  eNodeSocketDatatype socket_type;
  void operator()(LinkSearchOpParams &params)
  {
    bNode &node = params.add_node("GeometryNodeListLength"_ustr);
    node.custom1 = socket_type;
    params.update_and_connect_available_socket(node, socket_name);
  }
};

static void node_gather_link_searches(GatherLinkSearchOpParams &params)
{
  const eNodeSocketDatatype socket_type = params.other_socket().type;
  if (params.in_out() == SOCK_IN) {
    params.add_item(IFACE_("List"), SocketSearchOp{"List"_ustr, socket_type});
  }
  else {
    if (params.node_tree().typeinfo->validate_link(socket_type, SOCK_INT)) {
      params.add_item(IFACE_("Length"), SocketSearchOp{"Length"_ustr, SOCK_INT});
    }
  }
}

/** Outputs the number of values in the list of every element. */
class ListLengthFunction : public mf::MultiFunction {
 private:
  mf::Signature signature_;

 public:
  ListLengthFunction(const CPPType &base_type)
  {
    mf::SignatureBuilder builder{"List Length", signature_};
    builder.list_input("List", base_type);
    builder.single_output<int>("Length");
    this->set_signature(&signature_);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const GVGroupedArray &lists = params.readonly_list_input(0, "List");
    MutableSpan<int> lengths = params.uninitialized_single_output<int>(1, "Length");
    mask.foreach_index([&](const int64_t i) { lengths[i] = int(lists.group_size(i)); });
  }
};

static void node_geo_exec(GeoNodeExecParams params)
{
  bke::SocketValueVariant value = params.extract_input<bke::SocketValueVariant>("List"_ustr);
  if (value.is_list_field()) {
    fn::GField list_field = value.extract_list_field();
    const CPPType &base_type = list_field.cpp_type();
    auto fn = std::make_shared<ListLengthFunction>(base_type);
    params.set_output(
        "Length"_ustr,
        fn::Field<int>(fn::FieldOperation::from(std::move(fn), {std::move(list_field)}), 0));
    return;
  }
  const GListPtr list = value.extract<GListPtr>();
  if (!list) {
    params.set_default_remaining_outputs();
    return;
  }
  params.set_output("Length"_ustr, int(list->size()));
}

static void node_rna(StructRNA *srna)
{
  RNA_def_node_enum(
      srna,
      "data_type",
      "Data Type",
      "",
      rna_enum_node_socket_data_type_items,
      NOD_inline_enum_accessors(custom1),
      SOCK_GEOMETRY,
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
  geo_node_type_base(&ntype, "GeometryNodeListLength"_ustr);
  ntype.ui_name = "List Length";
  ntype.ui_description = "Count how many items are in a given list";
  ntype.nclass = NODE_CLASS_CONVERTER;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.declare = node_declare;
  ntype.draw_buttons = node_layout;
  ntype.gather_link_search_ops = node_gather_link_searches;
  bke::node_register_type(ntype);
  node_rna(ntype.rna_ext.srna);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_list_length_cc
