/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include "fbx_export_context.hh"

namespace blender {
struct bNode;
}

namespace blender::io::fbx {

ufbxw_texture export_texture(FbxExportContext &ctx, const bNode &image_node);

}  // namespace blender::io::fbx
