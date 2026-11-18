/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include <algorithm>
#include <tuple>

#include <fmt/format.h>

#include "BLI_array.hh"
#include "BLI_disjoint_set.hh"
#include "BLI_map.hh"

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

static bool supports_type(const bNodeSocket &socket, const eNodeSocketDatatype type)
{
  const nodes::decl::Dynamic *decl = get_dynamic_declaration(socket);
  return !decl || decl->supports_type(type);
}

static bool stores_type(const bNodeSocket &socket)
{
  const nodes::decl::Dynamic *decl = get_dynamic_declaration(socket);
  return decl && decl->store_inferred_type;
}

/**
 * Indices of the inputs that share their type with the output, if they are given explicitly by
 * #nodes::SocketDeclaration::dynamic_type_shared_inputs.
 */
static std::optional<Span<int>> get_explicit_shared_inputs(const bNodeSocket &output)
{
  const nodes::NodeDeclaration *declaration = output.owner_node().declaration();
  if (!declaration || !declaration->outputs.index_range().contains(output.index())) {
    return std::nullopt;
  }
  if (const std::optional<Vector<int>> &inputs =
          declaration->outputs[output.index()]->dynamic_type_shared_inputs)
  {
    return inputs->as_span();
  }
  return std::nullopt;
}

/**
 * Propagates dynamic types statically from left to right.
 */
class DynamicTypeInferencer {
 private:
  const bNodeTree &tree_;
  /**
   * To support updating types when the user requests, the inferencing runs again, this time not
   * skipping reroutes and nodes with stored types.
   */
  const bool reinfer_stored_types_;
  /** The resulting type of every socket, indexed by #bNodeSocket::index_in_tree(). */
  Array<eNodeSocketDatatype> types_;

 public:
  DynamicTypeInferencer(const bNodeTree &tree, const bool reinfer_stored_types)
      : tree_(tree), reinfer_stored_types_(reinfer_stored_types)
  {
    const Span<const bNodeSocket *> sockets = tree.all_sockets();
    types_.reinitialize(sockets.size());
    for (const int i : sockets.index_range()) {
      types_[i] = sockets[i]->type;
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
    if (reinfer_stored_types_) {
      const bNode &node = socket.owner_node();
      if (node.is_reroute()) {
        return true;
      }
      return stores_type(socket) && !(node.flag & NODE_KEEP_STORED_DYNAMIC_TYPES);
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
   * The type shared by the given inputs and output: the first known type linked to the inputs that
   * is supported by all of them.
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
    Array<eNodeSocketDatatype, 16> linked_types(inputs.size(), SOCK_DYNAMIC);
    Vector<int, 16> inferred_inputs;
    for (const int i : inputs.index_range()) {
      if (this->is_inferred(*inputs[i])) {
        inferred_inputs.append(i);
        linked_types[i] = this->get_linked_type(*inputs[i]);
      }
    }
    /* Inputs that don't share their type with an output use their own link. */
    Array<eNodeSocketDatatype, 16> input_types = linked_types;
    for (const bNodeSocket *output : node.output_sockets()) {
      if (!this->is_inferred(*output)) {
        continue;
      }
      const Span<int> shared_inputs = get_explicit_shared_inputs(*output).value_or(
          inferred_inputs);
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

static StoredTypeUpdateGroups find_update_groups(const bNodeTree &tree,
                                                 const Span<eNodeSocketDatatype> current_types)
{
  const Span<const bNodeSocket *> sockets = tree.all_sockets();
  const Array<eNodeSocketDatatype> new_types = DynamicTypeInferencer(tree, true).infer();

  const auto is_changed = [&](const bNodeSocket &socket) {
    const int i = socket.index_in_tree();
    return is_known_socket_type(new_types[i]) && new_types[i] != current_types[i];
  };

  DisjointSet<int> sets(sockets.size());
  for (const bNodeLink *link : tree.all_links()) {
    if (link->is_used() && is_changed(*link->fromsock) && is_changed(*link->tosock)) {
      sets.join(link->fromsock->index_in_tree(), link->tosock->index_in_tree());
    }
  }
  for (const bNode *node : tree.all_nodes()) {
    if (node->is_undefined()) {
      continue;
    }
    for (const bNodeSocket *output : node->output_sockets()) {
      if (!is_changed(*output)) {
        continue;
      }
      const auto join_input = [&](const bNodeSocket &input) {
        if (is_changed(input)) {
          sets.join(output->index_in_tree(), input.index_in_tree());
        }
      };
      if (const std::optional<Span<int>> shared_inputs = get_explicit_shared_inputs(*output)) {
        for (const int i : *shared_inputs) {
          join_input(node->input_socket(i));
        }
      }
      else {
        for (const bNodeSocket *input : node->input_sockets()) {
          join_input(*input);
        }
      }
    }
  }

  /* Only groups that change stored types are relevant. */
  Map<int, int> group_by_set;
  for (const bNodeSocket *socket : sockets) {
    if (stores_type(*socket) && is_changed(*socket) &&
        node_tree_type_supports_socket_type_static(tree.type, new_types[socket->index_in_tree()]))
    {
      group_by_set.add(sets.find_root(socket->index_in_tree()), group_by_set.size());
    }
  }
  StoredTypeUpdateGroups groups;
  groups.roots.resize(group_by_set.size(), nullptr);

  /* The left-most socket is the one that would start the change, preferring the linked input
   * that the type is inferred from. */
  const auto root_order_key = [](const bNodeSocket &socket) {
    return std::make_tuple(socket.owner_node().runtime->toposort_left_to_right_index,
                           socket.is_output(),
                           socket.directly_linked_links().is_empty(),
                           socket.index());
  };
  for (const bNodeSocket *socket : sockets) {
    if (!is_changed(*socket)) {
      continue;
    }
    const int group = group_by_set.lookup_default(sets.find_root(socket->index_in_tree()), -1);
    if (group == -1) {
      continue;
    }
    groups.updates.add_new(socket, {group, new_types[socket->index_in_tree()]});
    const bNodeSocket *&root = groups.roots[group];
    if (!root || root_order_key(*socket) < root_order_key(*root)) {
      root = socket;
    }
  }
  return groups;
}

void update_inferred_types(bNodeTree &tree)
{
  tree.ensure_topology_cache();
  const Array<eNodeSocketDatatype> types = DynamicTypeInferencer(tree, false).infer();
  bool has_stored_types = false;
  for (bNodeSocket *socket : tree.all_sockets()) {
    socket->runtime->inferred_dynamic_type = socket->type == SOCK_DYNAMIC ?
                                                 types[socket->index_in_tree()] :
                                                 SOCK_DYNAMIC;
    has_stored_types |= stores_type(*socket);
  }
  tree.runtime->stored_type_update_groups = has_stored_types ? find_update_groups(tree, types) :
                                                               StoredTypeUpdateGroups{};
}

Vector<StoredTypeChange> get_stored_type_update_group(bNodeTree &tree, const bNodeSocket &socket)
{
  const StoredTypeUpdateGroups &groups = tree.runtime->stored_type_update_groups;
  const StoredTypeUpdateGroups::SocketUpdate *update = groups.updates.lookup_ptr(&socket);
  if (!update) {
    return {};
  }
  Vector<StoredTypeChange> changes;
  for (const auto item : groups.updates.items()) {
    if (item.value.group == update->group && stores_type(*item.key)) {
      bNodeSocket &other_socket = const_cast<bNodeSocket &>(*item.key);
      changes.append({&other_socket.owner_node(), &other_socket, item.value.new_type});
    }
  }
  return changes;
}

std::optional<std::string> get_link_type_error(const bNodeTree &tree, const bNodeLink &link)
{
  const auto unsupported_error = [](const eNodeSocketDatatype type) {
    const bNodeSocketType *typeinfo = node_socket_type_find_static(type);
    return fmt::format(fmt::runtime(TIP_("Type is not supported by the socket: {}")),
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
