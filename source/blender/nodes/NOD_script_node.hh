/* SPDX-FileCopyrightText: 2005 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <string>

#include "DNA_node_types.h"

/* Only for the `Main` declaration; avoids pulling in the full BKE/OSL headers. */
#include "BKE_main_invariants.hh"

namespace blender::nodes {

/**
 * Re-read the script bytecode and tag the node so its declaration, and with it the sockets, are
 * rebuilt. For external scripts the bytecode is read from \a external_oso_path and only stored on
 * the node once it has been validated.
 *
 * On failure returns false with a message in \a r_error.
 */
bool node_shader_script_rebuild_sockets(Main &bmain,
                                        bNodeTree &ntree,
                                        bNode &node,
                                        const char *external_oso_path,
                                        std::string &r_error);

}  // namespace blender::nodes
