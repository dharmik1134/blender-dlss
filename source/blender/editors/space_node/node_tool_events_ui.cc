/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "MEM_guardedalloc.h"

#include "BKE_context.hh"
#include "BKE_lib_id.hh"
#include "BKE_main_invariants.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "BKE_screen.hh"

#include "BLI_listbase.hh"
#include "BLI_string_utf8.hh"

#include "BLT_translation.hh"

#include "DNA_array_utils.hh"
#include "DNA_screen_types.h"
#include "DNA_space_types.h"
#include "DNA_userdef_types.h"

#include "ED_undo.hh"

#include "NOD_geometry_nodes_modal_events.hh"

#include "RNA_access.hh"
#include "RNA_define.hh"
#include "RNA_prototypes.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"
#include "UI_tree_view.hh"

#include "WM_api.hh"
#include "WM_keymap.hh"
#include "WM_types.hh"

#include "node_intern.hh"

namespace blender::ed::space_node {

static bool tool_events_edit_poll(bContext *C)
{
  const SpaceNode *snode = CTX_wm_space_node(C);
  if (!snode || !snode->edittree) {
    return false;
  }
  return snode->edittree->type == NTREE_GEOMETRY;
}

/** Any geometry node group can define events, not just node tools. */
static GeometryNodeAssetTraits &edit_tree_traits(bContext &C)
{
  bNodeTree &tree = *CTX_wm_space_node(&C)->edittree;
  if (!tree.geometry_node_asset_traits) {
    tree.geometry_node_asset_traits = MEM_new<GeometryNodeAssetTraits>(__func__);
  }
  return *tree.geometry_node_asset_traits;
}

/** The "event_index" property of the operator, or the active event if it isn't set. */
static GeometryNodeToolEvent *tool_event_from_op(bContext &C, wmOperator &op)
{
  GeometryNodeAssetTraits &traits = edit_tree_traits(C);
  const int index = RNA_int_get(op.ptr, "event_index");
  const int event_index = index >= 0 ? index : traits.active_modal_event_index;
  if (!IndexRange(traits.modal_events_num).contains(event_index)) {
    return nullptr;
  }
  return &traits.modal_events[event_index];
}

static void def_event_index_prop(wmOperatorType &ot)
{
  PropertyRNA *prop = RNA_def_int(ot.srna,
                                  "event_index",
                                  -1,
                                  -1,
                                  INT_MAX,
                                  "Event Index",
                                  "Index of the event, or -1 for the active event",
                                  -1,
                                  INT_MAX);
  RNA_def_property_flag(prop, PROP_SKIP_SAVE | PROP_HIDDEN);
}

/** The events are part of the asset meta-data and define the node tool's modal keymap. */
static void tool_events_changed(bContext &C, bNodeTree &tree)
{
  bke::node_update_asset_metadata(tree);
  BKE_main_ensure_invariants(*CTX_data_main(&C), tree.id);
  WM_event_add_notifier(&C, NC_NODE | ND_NODE_ASSET_DATA, nullptr);
  WM_event_add_notifier(&C, NC_NODE | NA_EDITED, &tree.id);
}

template<typename T> static T &append_item(T *&items, int &items_num)
{
  T *new_items = MEM_new_array<T>(items_num + 1, __func__);
  std::copy_n(items, items_num, new_items);
  MEM_SAFE_DELETE(items);
  items = new_items;
  items_num++;
  items[items_num - 1] = {};
  return items[items_num - 1];
}

static void free_tool_event(GeometryNodeToolEvent *event)
{
  MEM_SAFE_DELETE(event->description);
  MEM_SAFE_DELETE(event->bindings);
}

static void free_tool_event_binding(GeometryNodeToolEventBinding * /*binding*/) {}

static wmOperatorStatus tool_event_add_exec(bContext *C, wmOperator *op)
{
  bNodeTree &tree = *CTX_wm_space_node(C)->edittree;
  GeometryNodeAssetTraits &traits = edit_tree_traits(*C);

  GeometryNodeToolEvent &event = append_item(traits.modal_events, traits.modal_events_num);
  event.type = GeometryNodeToolEventType(RNA_enum_get(op->ptr, "type"));
  bke::node_tool_event_unique_name(traits, event);
  traits.active_modal_event_index = traits.modal_events_num - 1;
  traits.modal_event_binding_is_active = false;

  switch (event.type) {
    case GeometryNodeToolEventType::Button: {
      append_item(event.bindings, event.bindings_num);
      break;
    }
    case GeometryNodeToolEventType::Value: {
      /* Value events are mostly meant for inputs like these, so they are a helpful default. */
      const std::array<std::pair<wmEventType, GeometryNodeToolEventValueMapping>, 3> defaults = {{
          {WHEELUPMOUSE, GeometryNodeToolEventValueMapping::Increase},
          {WHEELDOWNMOUSE, GeometryNodeToolEventValueMapping::Decrease},
          {MOUSEPAN, GeometryNodeToolEventValueMapping::AxisY},
      }};
      for (const auto &[type, mapping] : defaults) {
        GeometryNodeToolEventBinding &binding = append_item(event.bindings, event.bindings_num);
        binding.type = type;
        binding.value_mapping = mapping;
      }
      break;
    }
  }

  tool_events_changed(*C, tree);
  return OPERATOR_FINISHED;
}

static void NODE_OT_tool_event_add(wmOperatorType *ot)
{
  static const EnumPropertyItem type_items[] = {
      {int(GeometryNodeToolEventType::Button),
       "BUTTON",
       ICON_MOUSE_LMB,
       "Button",
       "An input like a key or a mouse button that is pressed and released"},
      {int(GeometryNodeToolEventType::Value),
       "VALUE",
       ICON_MOUSE_MMB_SCROLL,
       "Value",
       "A number that inputs like the mouse wheel increase and decrease"},
      {0, nullptr, 0, nullptr, nullptr},
  };

  ot->name = "Add Modal Event";
  ot->description = "Add an event that the modal node tool reacts to";
  ot->idname = "NODE_OT_tool_event_add";

  ot->exec = tool_event_add_exec;
  ot->poll = tool_events_edit_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  RNA_def_enum(ot->srna, "type", type_items, int(GeometryNodeToolEventType::Button), "Type", "");
}

static wmOperatorStatus tool_event_remove_exec(bContext *C, wmOperator *op)
{
  bNodeTree &tree = *CTX_wm_space_node(C)->edittree;
  GeometryNodeAssetTraits &traits = edit_tree_traits(*C);
  const GeometryNodeToolEvent *event = tool_event_from_op(*C, *op);
  if (!event) {
    return OPERATOR_CANCELLED;
  }
  dna::array::remove_index(&traits.modal_events,
                           &traits.modal_events_num,
                           &traits.active_modal_event_index,
                           int(event - traits.modal_events),
                           free_tool_event);
  traits.modal_event_binding_is_active = false;
  tool_events_changed(*C, tree);
  return OPERATOR_FINISHED;
}

static void NODE_OT_tool_event_remove(wmOperatorType *ot)
{
  ot->name = "Remove Modal Event";
  ot->description = "Remove an event of the modal node tool";
  ot->idname = "NODE_OT_tool_event_remove";

  ot->exec = tool_event_remove_exec;
  ot->poll = tool_events_edit_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  def_event_index_prop(*ot);
}

static wmOperatorStatus tool_event_binding_add_exec(bContext *C, wmOperator *op)
{
  bNodeTree &tree = *CTX_wm_space_node(C)->edittree;
  GeometryNodeAssetTraits &traits = edit_tree_traits(*C);
  GeometryNodeToolEvent *event = tool_event_from_op(*C, *op);
  if (!event) {
    return OPERATOR_CANCELLED;
  }
  append_item(event->bindings, event->bindings_num);
  event->active_binding_index = event->bindings_num - 1;
  traits.active_modal_event_index = int(event - traits.modal_events);
  traits.modal_event_binding_is_active = true;
  tool_events_changed(*C, tree);
  return OPERATOR_FINISHED;
}

static void NODE_OT_tool_event_binding_add(wmOperatorType *ot)
{
  ot->name = "Add Modal Event Binding";
  ot->description = "Add a default input for an event of the modal node tool";
  ot->idname = "NODE_OT_tool_event_binding_add";

  ot->exec = tool_event_binding_add_exec;
  ot->poll = tool_events_edit_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  def_event_index_prop(*ot);
}

static wmOperatorStatus tool_event_binding_remove_exec(bContext *C, wmOperator *op)
{
  bNodeTree &tree = *CTX_wm_space_node(C)->edittree;
  GeometryNodeAssetTraits &traits = edit_tree_traits(*C);
  GeometryNodeToolEvent *event = tool_event_from_op(*C, *op);
  if (!event) {
    return OPERATOR_CANCELLED;
  }
  const int index = RNA_int_get(op->ptr, "index");
  const int binding_index = index >= 0 ? index : event->active_binding_index;
  if (!IndexRange(event->bindings_num).contains(binding_index)) {
    return OPERATOR_CANCELLED;
  }
  dna::array::remove_index(&event->bindings,
                           &event->bindings_num,
                           &event->active_binding_index,
                           binding_index,
                           free_tool_event_binding);
  if (event->bindings_num == 0) {
    traits.modal_event_binding_is_active = false;
  }
  tool_events_changed(*C, tree);
  return OPERATOR_FINISHED;
}

static void NODE_OT_tool_event_binding_remove(wmOperatorType *ot)
{
  ot->name = "Remove Modal Event Binding";
  ot->description = "Remove a default input of an event of the modal node tool";
  ot->idname = "NODE_OT_tool_event_binding_remove";

  ot->exec = tool_event_binding_remove_exec;
  ot->poll = tool_events_edit_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  def_event_index_prop(*ot);
  PropertyRNA *prop = RNA_def_int(ot->srna,
                                  "index",
                                  -1,
                                  -1,
                                  INT_MAX,
                                  "Index",
                                  "Index of the binding, or -1 for the active binding",
                                  -1,
                                  INT_MAX);
  RNA_def_property_flag(prop, PROP_SKIP_SAVE | PROP_HIDDEN);
}

void node_tool_events_operatortypes()
{
  WM_operatortype_append(NODE_OT_tool_event_add);
  WM_operatortype_append(NODE_OT_tool_event_remove);
  WM_operatortype_append(NODE_OT_tool_event_binding_add);
  WM_operatortype_append(NODE_OT_tool_event_binding_remove);
}

static std::string binding_to_string(const GeometryNodeToolEventBinding &binding)
{
  const std::string str = WM_keymap_item_raw_to_string(binding.shift,
                                                       binding.ctrl,
                                                       binding.alt,
                                                       binding.oskey,
                                                       binding.hyper,
                                                       binding.keymodifier,
                                                       KM_PRESS,
                                                       binding.type,
                                                       false)
                              .value_or("");
  return str.empty() ? IFACE_("None") : str;
}

static std::string value_mapping_name(const GeometryNodeToolEventBinding &binding)
{
  PointerRNA ptr = RNA_pointer_create_discrete(
      nullptr,
      RNA_GeometryNodeToolEventBinding,
      const_cast<GeometryNodeToolEventBinding *>(&binding));
  PropertyRNA *prop = RNA_struct_find_property(&ptr, "value_mapping");
  const char *name = nullptr;
  if (!RNA_property_enum_name_gettexted(nullptr, &ptr, prop, int(binding.value_mapping), &name)) {
    return "";
  }
  return name;
}

/** Draw a binding in a single row, without the buttons to edit it. */
static void draw_binding_label(ui::Layout &row,
                               const GeometryNodeToolEvent &event,
                               const GeometryNodeToolEventBinding &binding)
{
  row.label(binding_to_string(binding), ICON_NONE);
  if (event.type == GeometryNodeToolEventType::Value) {
    ui::Layout &sub = row.row(true);
    sub.active_set(false);
    sub.label(value_mapping_name(binding), ICON_NONE);
  }
}

static int event_type_icon(const GeometryNodeToolEventType type)
{
  return type == GeometryNodeToolEventType::Button ? ICON_MOUSE_LMB : ICON_MOUSE_MMB_SCROLL;
}

/** A binding that the edited node group defines itself. */
class ToolEventBindingItem : public ui::AbstractTreeViewItem {
  GeometryNodeAssetTraits &traits_;
  int event_index_;
  int binding_index_;

 public:
  ToolEventBindingItem(GeometryNodeAssetTraits &traits,
                       const int event_index,
                       const int binding_index)
      : traits_(traits), event_index_(event_index), binding_index_(binding_index)
  {
    /* The label identifies the item in the tree, so it has to stay the same while the binding is
     * edited. */
    label_ = std::to_string(binding_index);
  }

  void build_row(ui::Layout &row) override
  {
    const GeometryNodeToolEvent &event = traits_.modal_events[event_index_];
    draw_binding_label(row, event, event.bindings[binding_index_]);
    ui::Layout &buttons = row.row(true);
    buttons.alignment_set(ui::LayoutAlign::Right);
    buttons.emboss_set(ui::EmbossType::None);
    PointerRNA op_ptr = buttons.op("node.tool_event_binding_remove", "", ICON_X);
    RNA_int_set(&op_ptr, "event_index", event_index_);
    RNA_int_set(&op_ptr, "index", binding_index_);
  }

  void on_activate(bContext &C) override
  {
    traits_.active_modal_event_index = event_index_;
    traits_.modal_events[event_index_].active_binding_index = binding_index_;
    traits_.modal_event_binding_is_active = true;
    WM_event_add_notifier(&C, NC_NODE | ND_DISPLAY, nullptr);
  }

  std::optional<bool> should_be_active() const override
  {
    return traits_.modal_event_binding_is_active &&
           traits_.active_modal_event_index == event_index_ &&
           traits_.modal_events[event_index_].active_binding_index == binding_index_;
  }
};

/**
 * An event or a binding from a nested group. It is only shown for reference, since it is edited
 * in the group that defines it.
 */
class InheritedItem : public ui::AbstractTreeViewItem {
  std::string text_;
  int icon_;
  std::string group_name_;
  const GeometryNodeToolEvent *event_ = nullptr;
  const GeometryNodeToolEventBinding *binding_ = nullptr;

 public:
  InheritedItem(std::string label,
                std::string text,
                const int icon,
                const bNodeTree &group,
                const GeometryNodeToolEvent *event = nullptr,
                const GeometryNodeToolEventBinding *binding = nullptr)
      : text_(std::move(text)),
        icon_(icon),
        group_name_(BKE_id_name(group.id)),
        event_(event),
        binding_(binding)
  {
    label_ = std::move(label);
  }

  void build_row(ui::Layout &row) override
  {
    ui::Layout &sub = row.row(true);
    sub.active_set(false);
    if (binding_) {
      draw_binding_label(sub, *event_, *binding_);
    }
    else {
      sub.label(text_, icon_);
    }
    ui::Layout &group_row = row.row(true);
    group_row.active_set(false);
    group_row.alignment_set(ui::LayoutAlign::Right);
    group_row.label(group_name_, ICON_NODETREE);
  }
};

/** An event that doesn't have to be defined, because a node like Mouse Position implies it. */
class BuiltinEventItem : public ui::AbstractTreeViewItem {
  int icon_;

 public:
  BuiltinEventItem(std::string label, const int icon) : icon_(icon)
  {
    label_ = std::move(label);
  }

  void build_row(ui::Layout &row) override
  {
    ui::Layout &sub = row.row(true);
    sub.active_set(false);
    sub.label(label_, icon_);
    ui::Layout &right = row.row(true);
    right.active_set(false);
    right.alignment_set(ui::LayoutAlign::Right);
    right.label(IFACE_("Built-in"), ICON_NONE);
  }
};

/** An event that the edited node group defines itself. */
class ToolEventItem : public ui::AbstractTreeViewItem {
  bNodeTree &tree_;
  GeometryNodeAssetTraits &traits_;
  int event_index_;

 public:
  ToolEventItem(bNodeTree &tree, const int event_index)
      : tree_(tree), traits_(*tree.geometry_node_asset_traits), event_index_(event_index)
  {
    label_ = traits_.modal_events[event_index].name;
  }

  void build_row(ui::Layout &row) override
  {
    const GeometryNodeToolEvent &event = traits_.modal_events[event_index_];
    row.label(label_, event_type_icon(event.type));
    ui::Layout &buttons = row.row(true);
    buttons.alignment_set(ui::LayoutAlign::Right);
    buttons.emboss_set(ui::EmbossType::None);
    PointerRNA add_ptr = buttons.op("node.tool_event_binding_add", "", ICON_ADD);
    RNA_int_set(&add_ptr, "event_index", event_index_);
    PointerRNA remove_ptr = buttons.op("node.tool_event_remove", "", ICON_X);
    RNA_int_set(&remove_ptr, "event_index", event_index_);
  }

  void on_activate(bContext &C) override
  {
    traits_.active_modal_event_index = event_index_;
    traits_.modal_event_binding_is_active = false;
    WM_event_add_notifier(&C, NC_NODE | ND_DISPLAY, nullptr);
  }

  std::optional<bool> should_be_active() const override
  {
    return !traits_.modal_event_binding_is_active &&
           traits_.active_modal_event_index == event_index_;
  }

  bool supports_renaming() const override
  {
    return !ID_IS_LINKED(&tree_);
  }

  bool rename(const bContext &C, StringRefNull new_name) override
  {
    GeometryNodeToolEvent &event = traits_.modal_events[event_index_];
    /* Use RNA to make the name unique. */
    PointerRNA event_ptr = RNA_pointer_create_discrete(
        &tree_.id, RNA_GeometryNodeToolEvent, &event);
    PropertyRNA *prop = RNA_struct_find_property(&event_ptr, "name");
    RNA_property_string_set(&event_ptr, prop, new_name.c_str());
    RNA_property_update(&const_cast<bContext &>(C), &event_ptr, prop);
    ED_undo_push(&const_cast<bContext &>(C), "Rename Modal Event");
    /* Update the label so that the item still matches its new version in the next redraw. */
    label_ = event.name;
    return true;
  }
};

/**
 * Lists the events of the edited node group and of its nested groups together, since a node tool
 * reacts to all of them. Definitions with the same name are shown as a single event, see
 * #nodes::merge_modal_event_definitions.
 */
class ToolEventsView : public ui::AbstractTreeView {
  bNodeTree &tree_;
  nodes::ModalEventsInfo info_;

 public:
  ToolEventsView(bNodeTree &tree, nodes::ModalEventsInfo info)
      : tree_(tree), info_(std::move(info))
  {
  }

  void build_tree() override
  {
    if (info_.uses_mouse_position) {
      this->add_tree_item<BuiltinEventItem>(IFACE_("Mouse Position"), ICON_MOUSE_MOVE);
    }

    /* Group the definitions by name, in the order the names first appear. */
    Vector<StringRef> names;
    Map<StringRef, Vector<const nodes::ModalEventDefinition *>> definitions_by_name;
    for (const nodes::ModalEventDefinition &definition : info_.definitions) {
      const StringRef name = definition.event->name;
      if (name.is_empty()) {
        continue;
      }
      definitions_by_name
          .lookup_or_add_cb(name,
                            [&]() {
                              names.append(name);
                              return Vector<const nodes::ModalEventDefinition *>();
                            })
          .append(&definition);
    }

    for (const StringRef name : names) {
      const Span<const nodes::ModalEventDefinition *> definitions = definitions_by_name.lookup(
          name);
      /* The edited group's own events come first, see #nodes::gather_modal_events. */
      const nodes::ModalEventDefinition &first = *definitions.first();
      const GeometryNodeToolEventType type = first.event->type;

      ui::AbstractTreeViewItem *event_item = nullptr;
      if (first.tree == &tree_) {
        GeometryNodeAssetTraits &traits = *tree_.geometry_node_asset_traits;
        const int event_index = int(first.event - traits.modal_events);
        event_item = &this->add_tree_item<ToolEventItem>(tree_, event_index);
        for (const int i : IndexRange(first.event->bindings_num)) {
          event_item->add_tree_item<ToolEventBindingItem>(traits, event_index, i);
        }
      }
      else {
        event_item = &this->add_tree_item<InheritedItem>(
            name, name, event_type_icon(type), *first.tree);
      }
      event_item->uncollapse_by_default();

      for (const nodes::ModalEventDefinition *definition : definitions) {
        if (definition->tree == &tree_) {
          continue;
        }
        const std::string group_name = BKE_id_name(definition->tree->id);
        if (definition->event->type != type) {
          event_item->add_tree_item<InheritedItem>(group_name,
                                                   IFACE_("Ignored, the event type is different"),
                                                   ICON_ERROR,
                                                   *definition->tree);
          continue;
        }
        for (const int i : IndexRange(definition->event->bindings_num)) {
          event_item->add_tree_item<InheritedItem>(group_name + ":" + std::to_string(i),
                                                   "",
                                                   ICON_NONE,
                                                   *definition->tree,
                                                   definition->event,
                                                   &definition->event->bindings[i]);
        }
      }
    }
  }
};

static bool tool_events_panel_poll(const bContext *C, PanelType * /*pt*/)
{
  if (!USER_EXPERIMENTAL_TEST(&U, use_modal_node_tools)) {
    return false;
  }
  const SpaceNode *snode = CTX_wm_space_node(C);
  if (!snode || !snode->edittree) {
    return false;
  }
  const bNodeTree &tree = *snode->edittree;
  if (tree.type != NTREE_GEOMETRY) {
    return false;
  }
  if (tree.geometry_node_asset_traits && tree.geometry_node_asset_traits->modal_events_num > 0) {
    /* Keep showing the events after the last node that uses them is removed, so that they can
     * still be edited and removed. */
    return true;
  }
  return nodes::gather_modal_events(tree).has_event_nodes;
}

/** Whether the input provides the kind of motion that the value mapping reads. */
static bool value_mapping_supported(const wmEventType type,
                                    const GeometryNodeToolEventValueMapping mapping)
{
  switch (mapping) {
    case GeometryNodeToolEventValueMapping::Increase:
    case GeometryNodeToolEventValueMapping::Decrease:
      /* Continuous inputs send many events for a single gesture. */
      return type != NDOF_MOTION && !ISMOUSE_MOTION(type) &&
             !ELEM(type, MOUSEPAN, MOUSEZOOM, MOUSEROTATE);
    case GeometryNodeToolEventValueMapping::AxisX:
    case GeometryNodeToolEventValueMapping::AxisY:
      return type == NDOF_MOTION || type == MOUSEPAN || ISMOUSE_MOTION(type);
    case GeometryNodeToolEventValueMapping::AxisZ:
      return ELEM(type, NDOF_MOTION, MOUSEZOOM);
    case GeometryNodeToolEventValueMapping::RotationX:
    case GeometryNodeToolEventValueMapping::RotationY:
      return type == NDOF_MOTION;
    case GeometryNodeToolEventValueMapping::RotationZ:
      return ELEM(type, NDOF_MOTION, MOUSEROTATE);
  }
  return false;
}

static void draw_binding_properties(ui::Layout &layout,
                                    const GeometryNodeToolEvent &event,
                                    PointerRNA &binding_ptr)
{
  const auto &binding = *static_cast<const GeometryNodeToolEventBinding *>(binding_ptr.data);
  /* Similar to the keymap editor, see `rna_keymap_ui.py`. */
  layout.prop(&binding_ptr, "map_type", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(&binding_ptr, "type", ui::ITEM_R_FULL_EVENT, std::nullopt, ICON_NONE);
  if (event.type == GeometryNodeToolEventType::Value) {
    layout.prop(&binding_ptr, "value_mapping", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  }
  if (binding.type != EVENT_NONE) {
    if (event.type == GeometryNodeToolEventType::Button && !ISKEYBOARD_OR_BUTTON(binding.type)) {
      layout.label(RPT_("Only inputs that are released work for button events"), ICON_ERROR);
    }
    if (event.type == GeometryNodeToolEventType::Value &&
        !value_mapping_supported(binding.type, binding.value_mapping))
    {
      layout.label(RPT_("The mapping does not fit the input"), ICON_ERROR);
    }
  }
  layout.prop(&binding_ptr, "key_modifier", ui::ITEM_R_EVENT, std::nullopt, ICON_NONE);
  ui::Layout &repeat_row = layout.row(true);
  repeat_row.active_set(ISKEYBOARD(binding.type));
  repeat_row.prop(&binding_ptr, "repeat", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  ui::Layout &col = layout.column(true, IFACE_("Modifiers"));
  col.prop(&binding_ptr, "shift", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(&binding_ptr, "ctrl", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(&binding_ptr, "alt", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(&binding_ptr, "oskey", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(&binding_ptr, "hyper", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

static void tool_events_panel_draw(const bContext *C, Panel *panel)
{
  SpaceNode &snode = *CTX_wm_space_node(C);
  bNodeTree &tree = *snode.edittree;
  ui::Layout &layout = *panel->layout;

  ui::Block *block = layout.block();
  ui::AbstractTreeView *tree_view = block_add_view(
      *block,
      "Node Tool Modal Events",
      std::make_unique<ToolEventsView>(tree, nodes::gather_modal_events(tree)));
  tree_view->set_default_rows(5);
  ui::TreeViewBuilder::build_tree_view(*C, *tree_view, layout);

  layout.op_menu_enum(C, "NODE_OT_tool_event_add", "type", IFACE_("Add Event"), ICON_ADD);

  GeometryNodeAssetTraits *traits = tree.geometry_node_asset_traits;
  if (!traits || !IndexRange(traits->modal_events_num).contains(traits->active_modal_event_index))
  {
    return;
  }
  GeometryNodeToolEvent &event = traits->modal_events[traits->active_modal_event_index];

  layout.separator();
  layout.use_property_split_set(true);
  layout.use_property_decorate_set(false);

  if (traits->modal_event_binding_is_active &&
      IndexRange(event.bindings_num).contains(event.active_binding_index))
  {
    PointerRNA binding_ptr = RNA_pointer_create_discrete(
        &tree.id, RNA_GeometryNodeToolEventBinding, &event.bindings[event.active_binding_index]);
    draw_binding_properties(layout, event, binding_ptr);
    return;
  }

  PointerRNA event_ptr = RNA_pointer_create_discrete(&tree.id, RNA_GeometryNodeToolEvent, &event);
  layout.prop(&event_ptr, "type", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(&event_ptr, "description", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

void node_tool_events_panel_register(ARegionType *art)
{
  PanelType *pt = MEM_new_zeroed<PanelType>(__func__);
  STRNCPY_UTF8(pt->idname, "NODE_PT_geometry_node_tool_modal_events");
  STRNCPY_UTF8(pt->label, N_("Modal Events"));
  STRNCPY_UTF8(pt->category, "Group");
  STRNCPY_UTF8(pt->translation_context, BLT_I18NCONTEXT_DEFAULT_BPYRNA);
  pt->order = 10;
  pt->draw = tool_events_panel_draw;
  pt->poll = tool_events_panel_poll;
  BLI_addtail(&art->paneltypes, pt);
}

}  // namespace blender::ed::space_node
