/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup geo
 */

#pragma once

#include "BLI_index_mask.hh"
#include "BLI_math_matrix_types.hh"

#include "BKE_curves.hh"

namespace blender::geometry {

/**
 * Create new curves tracing the outline of the selected curves.
 *
 * The outline is generated in the XY plane of the space defined by \a transform.
 *
 * \param src_curves: Curves with the input strokes.
 * \param strokes: Selection of the curves to create the outline of.
 * \param transform: Transform to apply to strokes.
 * \param corner_subdivisions: Subdivisions for corners and start/end cap.
 * \param outline_radius: Radius of the new outline curves.
 * \param outline_offset: Offset of the outline from the original curves.
 * \param material_index: The material index for the new outline curves.
 */
bke::CurvesGeometry outline_curves(const bke::CurvesGeometry &src_curves,
                                   const IndexMask &strokes,
                                   const float4x4 &transform,
                                   int corner_subdivisions,
                                   float outline_radius,
                                   float outline_offset,
                                   int material_index);

}  // namespace blender::geometry
