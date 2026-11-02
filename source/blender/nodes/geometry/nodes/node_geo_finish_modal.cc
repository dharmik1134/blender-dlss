/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "node_geometry_util.hh"

#include "NOD_geometry_nodes_lazy_function.hh"

namespace blender {

namespace nodes::node_geo_finish_modal_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Bool>("Finish"_ustr)
      .default_value(true)
      .structure_type(StructureType::Single)
      .description("Stop running the tool after this execution and keep its result");
}

class LazyFunctionForFinishModalNode : public LazyFunction {
  const bNode &node_;

 public:
  LazyFunctionForFinishModalNode(const bNode &node, MutableSpan<int> r_lf_index_by_bsocket)
      : node_(node)
  {
    debug_name_ = node.name;
    r_lf_index_by_bsocket[node.input_socket(0).index_in_tree()] = inputs_.append_and_get_index_as(
        "Finish", CPPType::get<SocketValueVariant>());
  }

  void execute_impl(lf::Params &params, const lf::Context &context) const override
  {
    const GeoNodesUserData &user_data = *static_cast<GeoNodesUserData *>(context.user_data);
    const GeoNodesOperatorData *operator_data = user_data.call_data->operator_data;
    if (!operator_data) {
      GeoNodesLocalUserData &local_user_data = *static_cast<GeoNodesLocalUserData *>(
          context.local_user_data);
      if (eval_log::NodeTreeLogger *tree_logger = local_user_data.try_get_tree_logger(user_data)) {
        tree_logger->node_warnings.append(
            *tree_logger->allocator,
            {node_.identifier, {NodeWarningType::Error, TIP_("Node must be run as tool")}});
      }
      return;
    }
    if (!operator_data->modal) {
      /* The tool finishes after the first execution anyway. */
      return;
    }
    const SocketValueVariant &finish_variant = params.get_input<SocketValueVariant>(0);
    if (finish_variant.is_single() && finish_variant.copy_as<bool>()) {
      /* Other nodes may set this at the same time, so it must never be reset here. */
      operator_data->modal->finish_requested->store(true, std::memory_order_relaxed);
    }
  }
};

static void node_register()
{
  static bke::bNodeType ntype;

  geo_node_type_base(&ntype, "GeometryNodeFinishModal"_ustr);
  ntype.ui_name = "Finish Modal";
  ntype.ui_description = "Stop running a modal tool and confirm its result";
  ntype.nclass = NODE_CLASS_OUTPUT;
  ntype.declare = node_declare;
  ntype.gather_link_search_ops = search_link_ops_for_modal_tool_node;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace nodes::node_geo_finish_modal_cc

namespace nodes {

std::unique_ptr<LazyFunction> get_finish_modal_node_lazy_function(
    const bNode &node, GeometryNodesLazyFunctionGraphInfo &own_lf_graph_info)
{
  using namespace node_geo_finish_modal_cc;
  return std::make_unique<LazyFunctionForFinishModalNode>(
      node, own_lf_graph_info.mapping.lf_index_by_bsocket);
}

}  // namespace nodes
}  // namespace blender
