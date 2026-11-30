/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

namespace blender {

struct Depsgraph;
struct FBXExportParams;
struct Main;
struct bContext;

namespace io::fbx {

bool build_export_depsgraph(Main *bmain, Depsgraph *depsgraph, const FBXExportParams &params);

void exporter_main(bContext *C, const FBXExportParams &params);

}  // namespace io::fbx

}  // namespace blender
