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
}

namespace blender::io::fbx {

struct FbxExportContext;

void export_custom_properties(const FbxExportContext &ctx, ufbxw_id element, const ID &id);

}  // namespace blender::io::fbx
