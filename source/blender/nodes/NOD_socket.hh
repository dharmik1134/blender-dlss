/* SPDX-FileCopyrightText: 2007 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#pragma once

#include "BKE_node.hh"

namespace blender {

struct bNode;
struct bNodeTree;

bNodeSocket *node_add_socket_from_template(bNodeTree *ntree,
                                           bNode *node,
                                           bke::bNodeSocketTemplate *stemp,
                                           eNodeSocketInOut in_out);

void node_verify_sockets(Main *bmain, bNodeTree *ntree, bNode *node, bool do_id_user);

void register_standard_node_socket_types();

namespace nodes {

/**
 * Change the sockets of the node so that it matches the declaration.
 *
 * \param bmain: Optional, necessary for updating animation data.
 */
void update_node_declaration_and_sockets(bNodeTree &ntree, bNode &node, Main *bmain = nullptr);

/**
 * Change the type of a socket that stores its dynamic type (see
 * #decl::Dynamic::store_inferred_type), and of all other sockets in the node that share their
 * type with it.
 */
void set_stored_dynamic_type(bNodeTree &ntree,
                             bNode &node,
                             bNodeSocket &socket,
                             eNodeSocketDatatype type);

/**
 * Sockets that store their dynamic type start out with the dynamic type. When they are linked to a
 * socket with a known type for the first time, they get that type. Afterwards, their type only
 * changes when it's set explicitly.
 *
 * \param node: The node on either side of the link whose socket may change its type.
 */
void update_stored_dynamic_type_for_link(bNodeTree &ntree, bNode &node, const bNodeLink &link);

constexpr std::array FIELD_SOCKET_TYPES{SOCK_FLOAT,
                                        SOCK_VECTOR,
                                        SOCK_RGBA,
                                        SOCK_BOOLEAN,
                                        SOCK_INT,
                                        SOCK_ROTATION,
                                        SOCK_MENU,
                                        SOCK_MATRIX,
                                        SOCK_STRING};

constexpr std::array ATTRIBUTE_SOCKET_TYPES{
    SOCK_FLOAT, SOCK_VECTOR, SOCK_RGBA, SOCK_BOOLEAN, SOCK_INT, SOCK_ROTATION, SOCK_MATRIX};

constexpr std::array GRID_SOCKET_TYPES{SOCK_FLOAT, SOCK_VECTOR, SOCK_INT, SOCK_BOOLEAN};

constexpr std::array DATA_BLOCK_TYPES{SOCK_OBJECT,
                                      SOCK_IMAGE,
                                      SOCK_COLLECTION,
                                      SOCK_MATERIAL,
                                      SOCK_FONT,
                                      SOCK_SCENE,
                                      SOCK_TEXT_ID,
                                      SOCK_MASK,
                                      SOCK_SOUND};

bool socket_type_supports_fields(eNodeSocketDatatype socket_type);
bool socket_type_supports_attributes(eNodeSocketDatatype socket_type);
bool socket_type_supports_grids(eNodeSocketDatatype socket_type);
/** Whether the socket draws a data-block picker. */
bool socket_type_is_data_block(eNodeSocketDatatype socket_type);

}  // namespace nodes
}  // namespace blender
