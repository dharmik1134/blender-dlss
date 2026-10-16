/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup modifiers
 */

#pragma once

#include "BLI_array.hh"

namespace blender {

struct Mesh;

/**
 * Get the skin modifier root tag for every vertex. Roots are expected to be isolated, but
 * attribute interpolation (e.g. from subdivision) spreads the tag to neighboring vertices, so
 * every group of connected root vertices is reduced to a single root, keeping the one with the
 * lowest index (usually the original vertex).
 */
Array<bool> skin_modifier_roots_calc(const Mesh &mesh);

}  // namespace blender
