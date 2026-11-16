/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include "fbx_export_context.hh"

namespace blender::io::fbx {

float4x4 export_node_matrix(const FbxExportNode &record);

void export_transforms(FbxExportContext &ctx);

}  // namespace blender::io::fbx
