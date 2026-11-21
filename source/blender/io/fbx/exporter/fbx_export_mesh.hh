/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include "ufbx_write.h"

namespace blender {
struct Mesh;
struct FBXExportParams;
struct Key;
struct Object;
namespace io::fbx {

struct FbxExportMesh {
  ufbxw_mesh mesh;
  bool has_shapes;
};

FbxExportMesh export_mesh(ufbxw_scene *fscene,
                          const Mesh *mesh,
                          const FBXExportParams &params,
                          const Object &object,
                          const Key *shape_keys);

}  // namespace io::fbx
}  // namespace blender
