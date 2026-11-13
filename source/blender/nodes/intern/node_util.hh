/* SPDX-FileCopyrightText: 2007 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#pragma once

#include "DNA_node_types.h"

#include "BLI_function_ref.hh"

#include "BKE_node.hh"

namespace blender {

struct bNode;
struct bNodeTree;
struct bContext;

/* data for initializing node execution */
struct bNodeExecContext {};

struct bNodeExecData {
  void *data; /* custom data storage */
};

/**** Storage Data ****/

void node_free_curves(bNode *node);
void node_free_standard_storage(bNode *node);

void node_copy_curves(bNodeTree *dest_ntree, bNode *dest_node, const bNode *src_node);
void node_copy_standard_storage(bNodeTree *dest_ntree, bNode *dest_node, const bNode *src_node);
void *node_initexec_curves(bNodeExecContext *context, bNode *node, bNodeInstanceKey key);

/**** Updates ****/
void node_sock_label(bNodeSocket *sock, const char *name);
void node_sock_label_clear(bNodeSocket *sock);
void node_math_update(bNodeTree *ntree, bNode *node);

/**** Labels ****/
void node_blend_label(const bNodeTree *ntree, const bNode *node, MutableCStr label);
void node_image_label(const bNodeTree *ntree, const bNode *node, MutableCStr label);
void node_math_label(const bNodeTree *ntree, const bNode *node, MutableCStr label);
void node_vector_math_label(const bNodeTree *ntree, const bNode *node, MutableCStr label);
void node_combsep_color_label(const ListBaseT<bNodeSocket> *sockets, NodeCombSepColorMode mode);

/*** Link Handling */

/**
 * By default there are no links we don't want to connect, when inserting.
 */
bool node_insert_link_default(bke::NodeInsertLinkParams &params);

namespace nodes {

/**
 * For nodes that store the type of some of their sockets in DNA, change that type to the type of
 * the socket on the other end of a newly connected link.
 *
 * \param get_data_type: Returns the DNA type of the link's socket on this node, or null if that
 * socket's type isn't stored on the node. Nothing changes in that case.
 */
void update_data_type_for_link(
    bNodeTree &ntree,
    bNode &node,
    bNodeLink &link,
    FunctionRef<eNodeSocketDatatype *(const bNodeSocket &socket)> get_data_type);

/**
 * Change the type of all sockets declared to store their inferred type. The node tree update may
 * change it again based on links.
 */
void set_stored_dynamic_type(bNodeTree &ntree, bNode &node, eNodeSocketDatatype type);

/**
 * Like #NOD_storage_enum_accessors, but in geometry node trees the type is stored on the sockets.
 * The storage is still set, for other tree types.
 */
#define NOD_stored_dynamic_type_enum_accessors(member) \
  EnumRNAAccessors( \
      [](PointerRNA *ptr, PropertyRNA * /*prop*/) -> int { \
        const bNodeTree &ntree = *id_cast<const bNodeTree *>(ptr->owner_id); \
        const bNode &node = *static_cast<const bNode *>(ptr->data); \
        if (ntree.type == NTREE_GEOMETRY) { \
          /* The switched output is first. */ \
          return node.outputs.first()->type; \
        } \
        return int(node_storage(node).member); \
      }, \
      [](PointerRNA *ptr, PropertyRNA * /*prop*/, const int value) { \
        bNodeTree &ntree = *id_cast<bNodeTree *>(ptr->owner_id); \
        bNode &node = *static_cast<bNode *>(ptr->data); \
        node_storage(node).member = eNodeSocketDatatype(value); \
        if (ntree.type == NTREE_GEOMETRY) { \
          set_stored_dynamic_type(ntree, node, eNodeSocketDatatype(value)); \
        } \
      })

}  // namespace nodes

int node_socket_get_int(bNodeTree *ntree, bNode *node, bNodeSocket *sock);
void node_socket_set_int(bNodeTree *ntree, bNode *node, bNodeSocket *sock, int value);
bool node_socket_get_bool(bNodeTree *ntree, bNode *node, bNodeSocket *sock);
void node_socket_set_bool(bNodeTree *ntree, bNode *node, bNodeSocket *sock, bool value);
float node_socket_get_float(bNodeTree *ntree, bNode *node, bNodeSocket *sock);
void node_socket_set_float(bNodeTree *ntree, bNode *node, bNodeSocket *sock, float value);
void node_socket_get_color(bNodeTree *ntree, bNode *node, bNodeSocket *sock, float *value);
void node_socket_set_color(bNodeTree *ntree, bNode *node, bNodeSocket *sock, const float *value);
void node_socket_get_vector(bNodeTree *ntree, bNode *node, bNodeSocket *sock, float *value);
void node_socket_set_vector(bNodeTree *ntree, bNode *node, bNodeSocket *sock, const float *value);
void node_socket_get_rotation(bNodeTree *ntree, bNode *node, bNodeSocket *sock, float *value);
void node_socket_set_rotation(bNodeTree *ntree,
                              bNode *node,
                              bNodeSocket *sock,
                              const float *value);

}  // namespace blender
