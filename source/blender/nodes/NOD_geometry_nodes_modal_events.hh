/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup nodes
 *
 * Every geometry node group can define events that modal node tools react to, see
 * #GeometryNodeToolEvent. A tool reacts to the events of its own node group and of all the groups
 * nested in it, so that groups that implement some interaction can be reused in different tools.
 */

#include <string>

#include "BLI_span.hh"
#include "BLI_vector.hh"

#include "DNA_node_types.h"

namespace blender::nodes {

/** An event as it is defined by one node group. */
struct ModalEventDefinition {
  /** The node group that defines the event. */
  const bNodeTree *tree = nullptr;
  const GeometryNodeToolEvent *event = nullptr;
};

struct ModalEventsInfo {
  /** Whether the node group or one of its nested groups has a node that reads an event. */
  bool has_event_nodes = false;
  /**
   * Whether the node group or one of its nested groups has a Mouse Position node. The mouse
   * position acts like a built-in event that doesn't have to be defined by the node group, so that
   * a modal tool runs again when the mouse moves.
   */
  bool uses_mouse_position = false;
  /**
   * The events that the node group and its nested groups define. The group's own events come
   * first. Every group is only included once, even if it is used multiple times.
   */
  Vector<ModalEventDefinition> definitions;
};

ModalEventsInfo gather_modal_events(const bNodeTree &tree);

/** All definitions of an event with the same name combined. */
struct ModalEvent {
  std::string name;
  std::string description;
  GeometryNodeToolEventType type = GeometryNodeToolEventType::Button;
  Vector<GeometryNodeToolEventBinding> bindings;
};

/**
 * Combine the definitions of events with the same name. The first definition determines the type
 * and the description, and the bindings of all definitions with the same type are added together.
 * Definitions with a different type are ignored.
 */
Vector<ModalEvent> merge_modal_event_definitions(Span<ModalEventDefinition> definitions);

}  // namespace blender::nodes
