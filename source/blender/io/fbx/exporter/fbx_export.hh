/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

namespace blender {

struct FBXExportParams;
struct bContext;

namespace io::fbx {

void exporter_main(bContext *C, const FBXExportParams &params);

}  // namespace io::fbx

}  // namespace blender
