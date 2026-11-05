/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup bmesh
 */

#include "BLI_span.hh"
#include "BLI_vector.hh"
#include "bmesh_class.hh"

namespace blender {
struct FenceSelection {
  /* Faces fenced in by closed loops of edges */
  Vector<BMFace *> fenced_faces;
  /* Fence edges that lie on isolated shells. */
  Vector<BMEdge *> shell_fence_edges;
};

/**
 * Finds pairs of faces fenced in by closed loops of \a edges.
 *
 * \return The FenceSelection.
 */
FenceSelection BM_mesh_fence_select(Span<BMEdge *> edges);
}  // namespace blender
