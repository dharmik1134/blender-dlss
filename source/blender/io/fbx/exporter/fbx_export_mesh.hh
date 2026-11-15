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
namespace io::fbx {

ufbxw_mesh export_mesh(ufbxw_scene *fscene, const Mesh *mesh, const FBXExportParams &params);

}  // namespace io::fbx
}  // namespace blender
