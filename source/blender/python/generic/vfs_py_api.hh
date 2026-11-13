/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup pygen
 */

#pragma once

#include <Python.h>

namespace blender {

/** Type object of `bpy.vfs.VfsPath`, exposed for isinstance and documentation. */
extern PyTypeObject BPyVfsPath_Type;

[[nodiscard]] PyObject *BPyInit_vfs();

}  // namespace blender
