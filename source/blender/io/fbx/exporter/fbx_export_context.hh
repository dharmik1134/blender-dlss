/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include <cstdint>
#include <string>

#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_utility_mixins.hh"
#include "BLI_vector.hh"
#include "IO_abstract_hierarchy_iterator.h"
#include "IO_fbx.hh"
#include "ufbx_write.h"

namespace blender::io::fbx {

struct FbxExportNode {
  Object *object = nullptr; /* Original object, also for instances. */
  std::string name;
  int64_t parent_index = -1; /* Index into FbxExportContext::nodes, or -1 for roots. */
  bool export_data = false;
  bool export_mesh = false;
  float4x4 matrix_world = float4x4::identity();
  ufbxw_node fnode = {};
};

struct FbxExportContext : NonCopyable, NonMovable {
  Main *bmain;
  Depsgraph *depsgraph;
  const FBXExportParams &params;
  ufbxw_scene *fbx;
  Vector<FbxExportNode> nodes;
  Map<ObjectIdentifier, int64_t> node_indices;
  bool failed = false;

  FbxExportContext(Main *bmain, Depsgraph *depsgraph, const FBXExportParams &params);
  ~FbxExportContext();
  void report_error(const std::string &message);
  Object *get_evaluated_object(int64_t node_index) const;
};

}  // namespace blender::io::fbx
