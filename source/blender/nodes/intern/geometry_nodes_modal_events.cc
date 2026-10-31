/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_map.hh"
#include "BLI_set.hh"

#include "BKE_node_runtime.hh"

#include "NOD_geometry_nodes_modal_events.hh"

namespace blender::nodes {

static void gather_modal_events_recursive(const bNodeTree &tree,
                                          Set<const bNodeTree *> &visited,
                                          ModalEventsInfo &info)
{
  if (!visited.add(&tree)) {
    return;
  }
  tree.ensure_topology_cache();
  if (!tree.nodes_by_type("GeometryNodeButtonEvent"_ustr).is_empty() ||
      !tree.nodes_by_type("GeometryNodeValueEvent"_ustr).is_empty())
  {
    info.has_event_nodes = true;
  }
  if (!tree.nodes_by_type("GeometryNodeToolMousePosition"_ustr).is_empty()) {
    info.has_event_nodes = true;
    info.uses_mouse_position = true;
  }
  if (const GeometryNodeAssetTraits *traits = tree.geometry_node_asset_traits) {
    for (const GeometryNodeToolEvent &event : Span(traits->modal_events, traits->modal_events_num))
    {
      info.definitions.append({&tree, &event});
    }
  }
  for (const bNode *node : tree.group_nodes()) {
    if (const bNodeTree *group = reinterpret_cast<const bNodeTree *>(node->id)) {
      gather_modal_events_recursive(*group, visited, info);
    }
  }
}

ModalEventsInfo gather_modal_events(const bNodeTree &tree)
{
  ModalEventsInfo info;
  Set<const bNodeTree *> visited;
  gather_modal_events_recursive(tree, visited, info);
  return info;
}

static bool bindings_equal(const GeometryNodeToolEventBinding &a,
                           const GeometryNodeToolEventBinding &b)
{
  return a.type == b.type && a.keymodifier == b.keymodifier && a.shift == b.shift &&
         a.ctrl == b.ctrl && a.alt == b.alt && a.oskey == b.oskey && a.hyper == b.hyper &&
         a.value_mapping == b.value_mapping && a.repeat == b.repeat;
}

Vector<ModalEvent> merge_modal_event_definitions(const Span<ModalEventDefinition> definitions)
{
  Vector<ModalEvent> events;
  Map<StringRef, int> index_by_name;
  for (const ModalEventDefinition &definition : definitions) {
    const GeometryNodeToolEvent &event = *definition.event;
    if (event.name[0] == '\0') {
      continue;
    }
    const int index = index_by_name.lookup_or_add_cb(event.name, [&]() {
      ModalEvent new_event;
      new_event.name = event.name;
      new_event.description = event.description ? event.description : "";
      new_event.type = event.type;
      events.append(std::move(new_event));
      return events.size() - 1;
    });
    ModalEvent &merged = events[index];
    if (merged.type != event.type) {
      continue;
    }
    for (const GeometryNodeToolEventBinding &binding : Span(event.bindings, event.bindings_num)) {
      const bool is_duplicate = std::ranges::any_of(
          merged.bindings, [&](const GeometryNodeToolEventBinding &other) {
            return bindings_equal(binding, other);
          });
      if (!is_duplicate) {
        merged.bindings.append(binding);
      }
    }
  }
  return events;
}

}  // namespace blender::nodes
