/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 *
 * Conversion of a standalone #Mesh into the #MeshData chunks the geometry processor consumes.
 */

#include <string>

#include "BLI_span.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include "usd_stage_reader.hh"

namespace blender {
struct Mesh;
}

namespace blender::draw::usd_direct {

/**
 * Convert \a mesh to one #MeshData chunk per material that has faces. \a face_material_indices
 * holds, per face, an index into \a material_paths or -1 for a face without material; it may be
 * empty when the mesh has no bindings, which yields a single chunk. Each chunk holds only the
 * vertices its faces use. The chunk transform is left as identity.
 *
 * Normals are per vertex when the mesh is completely smooth without custom normals, otherwise per
 * triangle corner. UVs are those of the active UV map, per triangle corner.
 *
 * With \a keep_all_vertices every chunk holds all vertices of \a mesh in their original order
 * instead of only the ones its faces use, so a chunk vertex index is the mesh vertex index.
 */
Vector<MeshData> convert_mesh_to_mesh_data(const Mesh &mesh,
                                           Span<int> face_material_indices,
                                           Span<std::string> material_paths,
                                           StringRef prim_path,
                                           bool keep_all_vertices = false);

}  // namespace blender::draw::usd_direct
