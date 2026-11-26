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

/**
 * Compositor and shader nodes evaluate built-in closures (for color ramp and curve mappings) by
 * creating a fake closure zone that is then evaluated like any other closure zone.
 *
 * Each built-in closure is put into a separate node tree for now because editing the node tree
 * after evaluation has started on it does not work reliably due to e.g. topology caches.
 */
struct BuiltinClosureTree {
  /** The tree owning the closure zone. */
  bNodeTree *tree = nullptr;
  /** The actual closure zone that should be evaluated. */
  const bke::bNodeTreeZone *zone = nullptr;
};

/**
 * Create a closure zone that contains a color ramp node.
 *
 * \note: The caller is responsible for freeing the returned node tree.
 */
BuiltinClosureTree build_color_ramp_closure_tree(const ColorBand &color_ramp,
                                                 eNodeTree_Type tree_type);

/**
 * Create a closure zone that contains a curve mapping node.
 *
 * \note: The caller is responsible for freeing the returned node tree.
 */
BuiltinClosureTree build_curve_mapping_closure_tree(const CurveMapping &curve_mapping,
                                                    ClosureSocketValueType type,
                                                    eNodeTree_Type tree_type);

}  // namespace nodes
}  // namespace blender
