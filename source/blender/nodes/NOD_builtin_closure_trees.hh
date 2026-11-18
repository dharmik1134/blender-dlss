/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#pragma once

#include "DNA_node_types.h"

namespace blender {

struct bNodeTree;
struct ColorBand;
struct CurveMapping;

namespace bke {
class bNodeTreeZone;
}

namespace nodes {

/** TODO: Comment on what these trees are used for and who owns them. */
struct BuiltinClosureTree {
  bNodeTree *tree = nullptr;
  const bke::bNodeTreeZone *zone = nullptr;
};

/** TODO: Comment. */
BuiltinClosureTree build_color_ramp_closure_tree(const ColorBand &color_ramp,
                                                 eNodeTree_Type tree_type);

/** TODO: Comment. */
BuiltinClosureTree build_curve_mapping_closure_tree(const CurveMapping &curve_mapping,
                                                    ClosureSocketValueType type,
                                                    eNodeTree_Type tree_type);

}  // namespace nodes
}  // namespace blender
