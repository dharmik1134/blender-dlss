/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <string>
#include <vector>

#include "DNA_node_types.h"
#include "RNA_types.hh"

struct CLG_LogRef;

#ifdef WITH_MATERIALX
#  include <MaterialXCore/Document.h>
#  include <MaterialXCore/Node.h>

namespace blender {
namespace mx = MaterialX;

void load_materialx_libraries(mx::DocumentPtr &lib, CLG_LogRef LOG);

struct MaterialXSocketMeta {
  struct RNASocketData {
    int socket_type; /* e.g. SOCK_VECTOR */
    int subtype;     /* e.g. PROP_NONE */
    std::vector<int> variant_indices;
  };

  std::string name;
  std::string ui_name;
  std::string doc_string;

  RNASocketData socket;
};

MaterialXSocketMeta materialx_socket_meta_from_port(const mx::ValueElement &port, CLG_LogRef LOG);

}  // namespace blender
#endif
