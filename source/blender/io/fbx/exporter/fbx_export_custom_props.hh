/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include "ufbx_write.h"

namespace blender {
struct ID;
struct Object;
struct bPoseChannel;
}  // namespace blender

namespace blender::io::fbx {

struct FbxExportContext;

void export_custom_properties(const FbxExportContext &ctx, ufbxw_id element, const ID &id);
/* Custom properties of a pose bone, like the Python exporter writes for bones. */
void export_custom_properties(const FbxExportContext &ctx,
                              ufbxw_id element,
                              const Object &armature,
                              const bPoseChannel &pchan);

}  // namespace blender::io::fbx
