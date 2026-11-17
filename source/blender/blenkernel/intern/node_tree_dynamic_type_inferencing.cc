/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include <algorithm>

#include <fmt/format.h>

#include "BLI_array.hh"
#include "BLI_bit_vector.hh"
#include "BLI_stack.hh"

#include "BKE_node.hh"
#include "BKE_node_runtime.hh"

#include "BLT_translation.hh"

#include "NOD_node_declaration.hh"
#include "NOD_socket_declarations.hh"

namespace blender::bke::node_dynamic_type_inferencing {

static bool is_known_socket_type(const eNodeSocketDatatype type)
{
  return !ELEM(type, SOCK_DYNAMIC, SOCK_CUSTOM);
}

static const nodes::decl::Dynamic *get_dynamic_declaration(const bNodeSocket &socket)
{
  return dynamic_cast<const nodes::decl::Dynamic *>(socket.runtime->declaration);
}

/** See #nodes::decl::Dynamic::supported_types. */
static bool supports_type(const bNodeSocket &socket, const eNodeSocketDatatype type)
{
  const nodes::decl::Dynamic *decl = get_dynamic_declaration(socket);
  return !decl || decl->supports_type(type);
}

/** See #nodes::decl::Dynamic::store_inferred_type. */
static bool stores_type(const bNodeSocket &socket)
{
  const nodes::decl::Dynamic *decl = get_dynamic_declaration(socket);
  return decl && decl->store_inferred_type;
}

/**
 * Propagates dynamic types statically from left to right.
 *
 * Usually only #SOCK_DYNAMIC sockets get an inferred type, and sockets that store their type are
 * treated like sockets with a static type. When retyping nodes, the stored types of those nodes
 * are ignored and inferred again instead. Reroutes are inferred again as well, because their type
 * is derived from the stored types of the sockets they are connected to.
 */
class DynamicTypeInferencer {
 private:
  const bNodeTree &tree_;
  /** Indexed by #bNode::index(). */
  const BitSpan retyped_nodes_;
  /** The resulting type of every socket, indexed by #bNodeSocket::index_in_tree(). */
  Array<eNodeSocketDatatype> types_;

 public:
  DynamicTypeInferencer(const bNodeTree &tree, const BitSpan retyped_nodes)
      : tree_(tree), retyped_nodes_(retyped_nodes)
  {
    const Span<const bNodeSocket *> sockets = tree.all_sockets();
    types_.reinitialize(sockets.size());
    for (const int i : sockets.index_range()) {
      types_[i] = eNodeSocketDatatype(sockets[i]->type);
    }
  }

  Array<eNodeSocketDatatype> infer() &&
  {
    for (const bNode *node : tree_.toposort_left_to_right()) {
      if (!node->is_undefined()) {
        this->infer_node(*node);
      }
    }
    return std::move(types_);
  }

 private:
  bool is_inferred(const bNodeSocket &socket) const
  {
    if (socket.type == SOCK_DYNAMIC) {
      return true;
    }
    const bNode &node = socket.owner_node();
    if (!retyped_nodes_.is_empty() && retyped_nodes_[node.index()]) {
      return stores_type(socket) || node.is_reroute();
    }
    return false;
  }

  /** The known and supported type of the first used link connected to the input. */
  eNodeSocketDatatype get_linked_type(const bNodeSocket &input) const
  {
    for (const bNodeLink *link : input.directly_linked_links()) {
      if (!link->is_used()) {
        continue;
      }
      const eNodeSocketDatatype type = types_[link->fromsock->index_in_tree()];
      if (is_known_socket_type(type) && supports_type(input, type)) {
        return type;
      }
    }
    return SOCK_DYNAMIC;
  }

  /**
   * The type shared by the given inputs and output: the first known type linked to the inputs, or
   * otherwise the type of a socket that the output is linked to.
   *
   * \param linked_types: The known type linked to each input of the node, or #SOCK_DYNAMIC.
   */
  eNodeSocketDatatype get_shared_type(const bNode &node,
                                      const Span<eNodeSocketDatatype> linked_types,
                                      const Span<int> input_indices,
                                      const bNodeSocket &output) const
  {
    /* The type has to be supported by all sockets in the group. */
    const auto is_valid = [&](const eNodeSocketDatatype type) {
      if (!is_known_socket_type(type) || !supports_type(output, type)) {
        return false;
      }
      return std::ranges::all_of(
          input_indices, [&](const int i) { return supports_type(node.input_socket(i), type); });
    };
    for (const int input_index : input_indices) {
      if (is_valid(linked_types[input_index])) {
        return linked_types[input_index];
      }
    }
    for (const bNodeLink *link : output.directly_linked_links()) {
      /* Sockets that are inferred themselves aren't known yet. */
      if (link->is_used() && !this->is_inferred(*link->tosock) &&
          is_valid(eNodeSocketDatatype(link->tosock->type)))
      {
        return eNodeSocketDatatype(link->tosock->type);
      }
    }
    return SOCK_DYNAMIC;
  }

  /** Without a known type, the socket keeps the type it has already. */
  void set_type(const bNodeSocket &socket, const eNodeSocketDatatype type)
  {
    if (is_known_socket_type(type)) {
      types_[socket.index_in_tree()] = type;
    }
  }

  void infer_node(const bNode &node)
  {
    const Span<const bNodeSocket *> inputs = node.input_sockets();
    Array<eNodeSocketDatatype> linked_types(inputs.size(), SOCK_DYNAMIC);
    Vector<int> inferred_inputs;
    for (const int i : inputs.index_range()) {
      if (this->is_inferred(*inputs[i])) {
        inferred_inputs.append(i);
        linked_types[i] = this->get_linked_type(*inputs[i]);
      }
    }
    /* Inputs that don't share their type with an output use their own link. */
    Array<eNodeSocketDatatype> input_types = linked_types;
    const nodes::NodeDeclaration *declaration = node.declaration();
    for (const bNodeSocket *output : node.output_sockets()) {
      if (!this->is_inferred(*output)) {
        continue;
      }
      Span<int> shared_inputs = inferred_inputs;
      if (declaration && declaration->outputs.index_range().contains(output->index())) {
        if (const std::optional<Vector<int>> &explicit_inputs =
                declaration->outputs[output->index()]->dynamic_type_shared_inputs)
        {
          shared_inputs = *explicit_inputs;
        }
      }
      const eNodeSocketDatatype type = this->get_shared_type(
          node, linked_types, shared_inputs, *output);
      this->set_type(*output, type);
      input_types.as_mutable_span().fill_indices(shared_inputs, type);
    }
    for (const int i : inferred_inputs) {
      this->set_type(*inputs[i], input_types[i]);
    }
  }
};

void update_inferred_types(bNodeTree &tree)
{
  tree.ensure_topology_cache();
  const Array<eNodeSocketDatatype> types = DynamicTypeInferencer(tree, {}).infer();
  const Span<bNodeSocket *> sockets = tree.all_sockets();
  for (const int i : sockets.index_range()) {
    sockets[i]->runtime->inferred_dynamic_type = sockets[i]->type == SOCK_DYNAMIC ? types[i] :
                                                                                    SOCK_DYNAMIC;
  }
}

static BitVector<> find_downstream_nodes(const bNodeTree &tree, const bNode &start_node)
{
  BitVector<> nodes(tree.all_nodes().size(), false);
  Stack<const bNode *> stack;
  nodes[start_node.index()].set();
  stack.push(&start_node);
  while (!stack.is_empty()) {
    const bNode &node = *stack.pop();
    for (const bNodeSocket *output : node.output_sockets()) {
      for (const bNodeSocket *target : output->directly_linked_sockets()) {
        const bNode &target_node = target->owner_node();
        if (!nodes[target_node.index()]) {
          nodes[target_node.index()].set();
          stack.push(&target_node);
        }
      }
    }
  }
  return nodes;
}

Vector<StoredTypeChange> infer_stored_types_downstream(bNodeTree &tree, const bNode &node)
{
  tree.ensure_topology_cache();
  const BitVector<> retyped_nodes = find_downstream_nodes(tree, node);
  const Array<eNodeSocketDatatype> types = DynamicTypeInferencer(tree, retyped_nodes).infer();
  Vector<StoredTypeChange> changes;
  for (bNodeSocket *socket : tree.all_sockets()) {
    bNode &socket_node = socket->owner_node();
    if (!retyped_nodes[socket_node.index()] || !stores_type(*socket)) {
      continue;
    }
    const eNodeSocketDatatype type = types[socket->index_in_tree()];
    if (type == socket->type || !is_known_socket_type(type)) {
      continue;
    }
    if (!node_tree_type_supports_socket_type_static(tree.type, type)) {
      continue;
    }
    changes.append({&socket_node, socket, type});
  }
  return changes;
}

std::optional<std::string> get_link_type_error(const bNodeTree &tree, const bNodeLink &link)
{
  const auto unsupported_error = [](const eNodeSocketDatatype type) {
    const bNodeSocketType *typeinfo = node_socket_type_find_static(type);
    return fmt::format("{}: {}",
                       TIP_("Type is not supported by the socket"),
                       typeinfo ? TIP_(typeinfo->label) : "");
  };
  /* Values are passed to dynamic inputs without conversion, even if they store a type. */
  const eNodeSocketDatatype from_type = node_socket_display_type(*link.fromsock);
  if (is_known_socket_type(from_type) && !supports_type(*link.tosock, from_type)) {
    return unsupported_error(from_type);
  }
  /* Values from dynamic outputs can be converted implicitly. */
  const eNodeSocketDatatype to_type = node_socket_display_type(*link.tosock);
  const nodes::decl::Dynamic *from_decl = get_dynamic_declaration(*link.fromsock);
  if (from_decl && !from_decl->supported_types.is_empty() && is_known_socket_type(to_type)) {
    const bool is_convertible = std::ranges::any_of(
        from_decl->supported_types, [&](const eNodeSocketDatatype type) {
          return !tree.typeinfo->validate_link || tree.typeinfo->validate_link(type, to_type);
        });
    if (!is_convertible) {
      return unsupported_error(to_type);
    }
  }
  return std::nullopt;
}

}  // namespace blender::bke::node_dynamic_type_inferencing
