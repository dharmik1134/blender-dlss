/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <optional>

#include "DNA_modifier_types.h"
#include "DNA_node_types.h"

#include "NOD_geo_simulation.hh"
#include "NOD_socket_items.hh"

#include "RNA_access.hh"

#include "BLI_index_range.hh"

namespace blender {

struct NodesModifierData;
struct SpaceNode;
struct Object;

namespace nodes {

/** Settings for what should be exported. These can be defined by the node, the modifier, the
 * scene, or some combination. */
struct ExportParams {
  std::optional<IndexRange> frame_range;
  bool export_still;
};

/** Contextual data for the export node UI. */
struct ExportDrawContext {
  const bNode *node;
  int nested_node_id;
  SpaceNode *snode;
  const Object *object;
  const NodesModifierData *nmd;
  bool is_exportable_in_current_context;
  ExportParams params;
};

[[nodiscard]] bool get_export_draw_context(const bContext *C,
                                           const bNode &node,
                                           ExportDrawContext &r_ctx);

void draw_common_export_settings(bContext *C, ExportDrawContext &ctx, ui::Layout &layout);
void draw_export_button_row(const ExportDrawContext &ctx,
                            ui::Layout &layout,
                            bool is_in_sidebar = false);

}  // namespace nodes
}  // namespace blender
