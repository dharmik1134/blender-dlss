/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include "ufbx_write.h"

namespace blender {
struct Material;
namespace io::fbx {

ufbxw_material export_material(ufbxw_scene *fscene, const Material *mat);

}  // namespace io::fbx
}  // namespace blender
