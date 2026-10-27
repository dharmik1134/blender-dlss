/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spuserpref
 */

#include <fmt/format.h>

#include "RNA_access.hh"
#include "RNA_prototypes.hh"

#include "BKE_blender_project.hh"
#include "BKE_context.hh"
#include "BKE_screen.hh"

#include "BLI_listbase.hh"
#include "BLI_string.hh"
#include "BLI_string_utf8.hh"

#include "BLT_translation.hh"

#include "UI_tree_view.hh"
// #include "UI_interface_layout.hh"

namespace blender {

enum class ProjectVariablesListItemKind {
  BUILT_IN_PROJECT_NAME,
  BUILT_IN_PROJECT_ROOT,
  CUSTOM,
};

struct ProjectVariablesListItem : public ui::AbstractTreeViewItem {
  /** Index in the UI list. */
  int ui_list_index;

  /** The project the variable belongs to. */
  bke::BlenderProject *project;

  ProjectVariablesListItemKind kind;

  /** Index into the `bke::BlenderProject.variables` list.
   *
   * Only used when `kind` is `ProjectVariablesListItemKind::CUSTOM`.
   */
  int variable_index = -1;

  ProjectVariablesListItem(int ui_list_index,
                           bke::BlenderProject *project,
                           ProjectVariablesListItemKind kind,
                           int variable_index)
      : ui_list_index(ui_list_index), project(project), kind(kind), variable_index(variable_index)
  {
    switch (kind) {
      case ProjectVariablesListItemKind::BUILT_IN_PROJECT_NAME: {
        /* The ":built_in" at the end is to avoid collisions with the labels
         * from custom variables, which use their name as the label. Variable
         * names can't contain ":", so this guarantees non-colliding labels. */
        this->label_ = "project_name:built_in";
        break;
      }

      case ProjectVariablesListItemKind::BUILT_IN_PROJECT_ROOT: {
        /* The ":built_in" at the end is for the reasons described above. */
        this->label_ = "project_root:built_in";
        break;
      }

      case ProjectVariablesListItemKind::CUSTOM: {
        this->label_ = project->variables[variable_index]->name_get();
        break;
      }
    }
  }

  /**
   * Return the value of the custom variable as a string.
   *
   * Only for `ProjectVariablesListItemKind::CUSTOM` variables, not built-ins.
   */
  std::string custom_var_value_string()
  {
    BLI_assert(this->kind == ProjectVariablesListItemKind::CUSTOM);

    const bke::ProjectVariable &var = *this->project->variables[this->variable_index];

    switch (var.type_get()) {
      case bke::ProjectVariableType::STRING:
        return var.value_string_get();
      case bke::ProjectVariableType::INT:
        return fmt::format("{}", var.value_int_get());
      case bke::ProjectVariableType::FLOAT:
        return fmt::format("{}", var.value_float_get());
    }

    BLI_assert_unreachable();
  }

  void build_row(ui::Layout &row) override
  {
    ui::Layout &left = row.row(true);
    ui::Layout &right = row.row(true);
    right.alignment_set(ui::LayoutAlign::Right);
    right.active_set(false);

    switch (this->kind) {
      case ProjectVariablesListItemKind::BUILT_IN_PROJECT_NAME: {
        left.active_set(false);
        left.label("project_name", ICON_NONE);
        right.label(this->project->get_name(), ICON_NONE);
        break;
      }

      case ProjectVariablesListItemKind::BUILT_IN_PROJECT_ROOT: {
        left.active_set(false);
        left.label("project_root", ICON_NONE);
        right.label(this->project->get_root_path(), ICON_NONE);
        break;
      }

      case ProjectVariablesListItemKind::CUSTOM: {
        // PointerRNA var_rna_ptr = this->rna_pointer_for_custom_variable();
        left.label(this->project->variables[this->variable_index]->name_get(), ICON_NONE);
        // left.prop(
        //   &var_rna_ptr,
        //   "name",
        //   ui::ITEM_R_NO_BG,
        //   "",
        //   ICON_NONE
        // );
        right.label(this->custom_var_value_string(), ICON_NONE);
        // right.prop(
        //   &var_rna_ptr,
        //   "value",
        //   ui::ITEM_R_NO_BG,
        //   "",
        //   ICON_NONE
        // );
        break;
      }
    }
  }

  void on_activate(bContext &C) override
  {
    BKE_blender_project_write_callback(CTX_data_main(&C), [&](bke::BlenderProject *project) {
      if (project == nullptr) {
        return;
      }
      project->active_variable_ui_index = this->ui_list_index;
    });
  }

  std::optional<bool> should_be_active() const override
  {
    return this->project->active_variable_ui_index == this->ui_list_index;
  }

  bool supports_renaming() const override
  {
    return this->kind == ProjectVariablesListItemKind::CUSTOM;
  }

  bool rename(const bContext &C, StringRefNull new_name) override
  {
    BLI_assert(this->kind == ProjectVariablesListItemKind::CUSTOM);
    this->project->rename_variable(variable_index, new_name);
    return true;
  }

  StringRef get_rename_string() const override
  {
    switch (kind) {
      case ProjectVariablesListItemKind::BUILT_IN_PROJECT_NAME: {
        return "project_name";
      }

      case ProjectVariablesListItemKind::BUILT_IN_PROJECT_ROOT: {
        return "project_root";
      }

      case ProjectVariablesListItemKind::CUSTOM: {
        return this->project->variables[variable_index]->name_get();
      }
    }
  }

  PointerRNA rna_pointer_for_custom_variable()
  {
    BLI_assert(this->kind == ProjectVariablesListItemKind::CUSTOM);

    PointerRNA project_ptr = RNA_pointer_create_discrete(nullptr, RNA_BlenderProject, project);
    PointerRNA variable_ptr = RNA_pointer_create_with_parent(
        project_ptr, RNA_ProjectVariable, this->project->variables[this->variable_index].get());

    return variable_ptr;
  }
};

struct ProjectVariablesList : ui::AbstractTreeView {
  bke::BlenderProject *project;

  ProjectVariablesList(bke::BlenderProject &project) : project(&project) {}

  void build_tree() override
  {
    int ui_list_index = 0;

    /* Add built-in project variables to the top of the list. */
    this->add_tree_item<ProjectVariablesListItem>(
        ui_list_index++, this->project, ProjectVariablesListItemKind::BUILT_IN_PROJECT_NAME, -1);
    this->add_tree_item<ProjectVariablesListItem>(
        ui_list_index++, this->project, ProjectVariablesListItemKind::BUILT_IN_PROJECT_ROOT, -1);

    for (int var_index = 0; var_index < this->project->variables.size(); var_index++) {
      this->add_tree_item<ProjectVariablesListItem>(
          ui_list_index++, this->project, ProjectVariablesListItemKind::CUSTOM, var_index);
    }

    this->is_flat_ = true;
  }
};

static void project_variables_panel_draw(const bContext *C, Panel *panel)
{
  /* We unfortunately can't use `BKE_blender_project_write_callback()` here,
   * which is normally what should be used, because there are other project
   * locks that are made in the RNA code that's called by this. */
  bke::BlenderProject *project = BKE_blender_project_get(CTX_data_main(C));
  if (project == nullptr) {
    return;
  }

  ui::Layout &layout = *panel->layout;

  /* The variables list. */
  ui::Layout &row = layout.row(false);
  ui::Block *block = row.block();
  ui::AbstractTreeView *tree_view = ui::block_add_view(
      *block, "Project Variables", std::make_unique<ProjectVariablesList>(*project));
  tree_view->set_default_rows(5);
  ui::TreeViewBuilder::build_tree_view(*C, *tree_view, row);

  /* The add/remove/move buttons. */
  ui::Layout &col = row.column(true);
  col.menu("PROJECT_MT_variable_add", "", ICON_ADD);
  col.op("project.variable_remove", "", ICON_REMOVE);
  col.separator();
  PointerRNA props = col.op("project.variable_move", "", ICON_TRIA_UP);
  RNA_enum_set_identifier(const_cast<bContext *>(C), &props, "direction", "UP");
  props = col.op("project.variable_move", "", ICON_TRIA_DOWN);
  RNA_enum_set_identifier(const_cast<bContext *>(C), &props, "direction", "DOWN");

  const int active_variable_index = project->active_variable_ui_index -
                                    BUILT_IN_PROJECT_VARIABLE_COUNT;
  if (active_variable_index < 0) {
    /* Built-in variable. */
    return;
  }
  if (active_variable_index >= project->variables.size()) {
    return;
  }

  bke::ProjectVariable *variable = project->variables[active_variable_index].get();
  PointerRNA project_ptr = RNA_pointer_create_discrete(nullptr, RNA_BlenderProject, project);
  PointerRNA variable_ptr = RNA_pointer_create_with_parent(
      project_ptr, RNA_ProjectVariable, variable);

  ui::Layout &details_column = layout.column(false);
  details_column.use_property_split_set(true);
  details_column.alignment_set(ui::LayoutAlign::Left);
  details_column.separator();

  details_column.prop(&variable_ptr, "type", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  if (variable->type_get() == bke::ProjectVariableType::STRING) {
    details_column.prop(&variable_ptr, "subtype", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  }
  details_column.prop(&variable_ptr, "name", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  details_column.prop(&variable_ptr, "value", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  details_column.prop(&variable_ptr, "description", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

void project_variables_panel_register(ARegionType &region_type)
{
  PanelType *panel_type = MEM_new_zeroed<PanelType>(__func__);
  STRNCPY_UTF8(panel_type->idname, "PROJECT_PT_variables");
  STRNCPY_UTF8(panel_type->label, N_("Variables"));
  STRNCPY_UTF8(panel_type->category, N_("Variables"));
  STRNCPY_UTF8(panel_type->translation_context, BLT_I18NCONTEXT_DEFAULT_BPYRNA);
  STRNCPY(panel_type->context, "project");
  panel_type->space_type = SPACE_PROJECT;
  panel_type->region_type = RGN_TYPE_WINDOW;
  panel_type->draw = project_variables_panel_draw;
  panel_type->order = 10; /* Make sure the category are put after the other base categories. */
  BLI_addtail(&region_type.paneltypes, panel_type);
}

}  // namespace blender
