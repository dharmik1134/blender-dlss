/* SPDX-FileCopyrightText: 2008 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spapi
 */

#include <cstdlib>

#include "MEM_guardedalloc.h"

#include <fmt/format.h>

#include "DNA_space_enums.h"
#include "DNA_space_types.h"
#include "DNA_windowmanager_types.h"

#include "BLI_listbase.hh"
#include "BLI_string.hh"

#include "BKE_context.hh"
#include "BKE_screen.hh"

#include "BLO_read_write.hh"

#include "GPU_state.hh"

#include "UI_interface.hh"
#include "UI_interface_c.hh"
#include "UI_resources.hh"
#include "UI_view2d.hh"

#include "ED_anim_api.hh"
#include "ED_armature.hh"
#include "ED_asset.hh"
#include "ED_clip.hh"
#include "ED_curve.hh"
#include "ED_curves.hh"
#include "ED_curves_sculpt.hh"
#include "ED_fileselect.hh"
#include "ED_geometry.hh"
#include "ED_gizmo_library.hh"
#include "ED_gpencil_legacy.hh"
#include "ED_grease_pencil.hh"
#include "ED_lattice.hh"
#include "ED_markers.hh"
#include "ED_mask.hh"
#include "ED_mball.hh"
#include "ED_mesh.hh"
#include "ED_node.hh"
#include "ED_object.hh"
#include "ED_paint.hh"
#include "ED_physics.hh"
#include "ED_pointcloud.hh"
#include "ED_render.hh"
#include "ED_scene.hh"
#include "ED_screen.hh"
#include "ED_sculpt.hh"
#include "ED_sequencer.hh"
#include "ED_sound.hh"
#include "ED_space_api.hh"
#include "ED_transform.hh"
#include "ED_userpref.hh"
#include "ED_util.hh"
#include "ED_uvedit.hh"

#include "RNA_access.hh"
#include "RNA_define.hh"

#include "io_ops.hh"

namespace blender {

static const SpaceCustom *custom_space_from_area(const ScrArea *area)
{
  if (!area) {
    return nullptr;
  }
  const SpaceLink *space = area->spacedata.first_as<SpaceLink>();
  if (!(space && space->spacetype == SPACE_CUSTOM)) {
    return nullptr;
  }
  return reinterpret_cast<const SpaceCustom *>(space);
}

static SpaceType *custom_space_type_from_area(const ScrArea *area)
{
  const SpaceCustom *space = custom_space_from_area(area);
  return space ? BKE_spacetype_custom_find(space->idname) : nullptr;
}

static int custom_space_subtype_get(ScrArea *area)
{
  SpaceType *active_type = custom_space_type_from_area(area);
  const Span<SpaceType *> custom_types = BKE_spacetypes_custom_list();
  const int index = custom_types.first_index_try(active_type);
  return index == -1 ? 0 : index + 1;
}

static void custom_space_subtype_set(ScrArea *area, int value)
{
  SpaceCustom *space = area->spacedata.first_as<SpaceCustom>();
  const Span<SpaceType *> custom_types = BKE_spacetypes_custom_list();
  if (value > 0 && value <= custom_types.size()) {
    STRNCPY(space->idname, custom_types[value - 1]->idname);
  }
}

static void custom_space_subtype_item_extend(bContext * /*C*/,
                                             EnumPropertyItem **items,
                                             int *items_num)
{
  int value = 1;
  for (const SpaceType *custom_type : BKE_spacetypes_custom_list()) {
    const EnumPropertyItem item = {value++,
                                   RNA_struct_identifier(custom_type->rna_ext.srna),
                                   custom_type->iconid,
                                   custom_type->name,
                                   custom_type->description ? custom_type->description :
                                                              "Add-on-defined editor"};
    RNA_enum_item_add(items, items_num, &item);
  }
}

static StringRefNull custom_space_name_get(const ScrArea *area)
{
  const SpaceType *custom_type = custom_space_type_from_area(area);
  return custom_type ? custom_type->name : "Custom";
}

static int custom_space_icon_get(const ScrArea *area)
{
  const SpaceType *custom_type = custom_space_type_from_area(area);
  return custom_type ? custom_type->iconid : ICON_SCRIPT;
}

static SpaceLink *custom_space_create(const ScrArea * /*area*/, const Scene * /*scene*/)
{
  SpaceCustom *space = MEM_new<SpaceCustom>("custom space");
  space->spacetype = SPACE_CUSTOM;
  if (!BKE_spacetypes_custom_list().is_empty()) {
    STRNCPY(space->idname, BKE_spacetypes_custom_list().first()->idname);
  }

  ARegion *header = BKE_area_region_new();
  BLI_addtail(&space->regionbase, header);
  header->regiontype = RGN_TYPE_HEADER;
  header->alignment = (U.uiflag & USER_HEADER_BOTTOM) ? RGN_ALIGN_BOTTOM : RGN_ALIGN_TOP;

  ARegion *footer = BKE_area_region_new();
  BLI_addtail(&space->regionbase, footer);
  footer->regiontype = RGN_TYPE_FOOTER;
  footer->alignment = (U.uiflag & USER_HEADER_BOTTOM) ? RGN_ALIGN_TOP : RGN_ALIGN_BOTTOM;

  ARegion *toolbar = BKE_area_region_new();
  BLI_addtail(&space->regionbase, toolbar);
  toolbar->regiontype = RGN_TYPE_TOOLS;
  toolbar->alignment = RGN_ALIGN_LEFT;
  toolbar->flag = RGN_FLAG_HIDDEN;

  ARegion *sidebar = BKE_area_region_new();
  BLI_addtail(&space->regionbase, sidebar);
  sidebar->regiontype = RGN_TYPE_UI;
  sidebar->alignment = RGN_ALIGN_RIGHT;
  sidebar->flag = RGN_FLAG_HIDDEN;

  ARegion *main_region = BKE_area_region_new();
  BLI_addtail(&space->regionbase, main_region);
  main_region->regiontype = RGN_TYPE_WINDOW;

  return reinterpret_cast<SpaceLink *>(space);
}

static void custom_space_free(SpaceLink * /*sl*/) {}

static SpaceLink *custom_space_duplicate(SpaceLink *sl)
{
  return reinterpret_cast<SpaceLink *>(MEM_dupalloc(reinterpret_cast<SpaceCustom *>(sl)));
}

static void custom_space_blend_write(BlendWriter *writer, SpaceLink *sl)
{
  writer->write_struct_cast<SpaceCustom>(sl);
}

static void custom_space_main_region_init(wmWindowManager *wm, ARegion *region)
{
  ED_region_panels_init(wm, region);
}

static void custom_space_main_region_layout(const bContext *C, ARegion *region)
{
  const SpaceType *st = custom_space_type_from_area(CTX_wm_area(C));
  if (!(st && st->draw)) {
    ED_region_panels_layout(C, region);
  }
}

static void custom_space_main_region_draw(const bContext *C, ARegion *region)
{
  SpaceLink *space = CTX_wm_space_data(C);
  SpaceType *st = custom_space_type_from_area(CTX_wm_area(C));
  if (st && st->draw) {
    ui::theme::frame_buffer_clear(TH_BACK);
    st->draw(C, space);
  }
  else {
    ED_region_panels_draw(C, region);
  }
}

static void custom_space_header_region_init(wmWindowManager * /*wm*/, ARegion *region)
{
  ED_region_header_init(region);
}

static void custom_space_header_region_draw(const bContext *C, ARegion *region)
{
  ED_region_header(C, region);
}

static bool custom_space_footer_region_poll(const RegionPollParams *params)
{
  for (HeaderType &header_type : params->region->runtime->type->headertypes) {
    if (!header_type.poll || header_type.poll(params->context, &header_type)) {
      return true;
    }
  }
  return false;
}

static bool custom_space_fallback_header_poll(const bContext *C, HeaderType *header_type)
{
  const ARegion *region = CTX_wm_region(C);
  if (!(region && region->runtime && region->runtime->type)) {
    return true;
  }

  for (HeaderType &other_header_type : region->runtime->type->headertypes) {
    if (&other_header_type == header_type) {
      continue;
    }
    if (!other_header_type.poll || other_header_type.poll(C, &other_header_type)) {
      return false;
    }
  }
  return true;
}

static void custom_space_fallback_header_draw(const bContext *C, Header *header)
{
  ui::template_header(header->layout, const_cast<bContext *>(C));

  const SpaceCustom *space = custom_space_from_area(CTX_wm_area(C));
  if (space && BKE_spacetype_custom_find(space->idname)) {
    return;
  }

  const std::string message = space && space->idname[0] != '\0' ?
                                  fmt::format("Custom editor unavailable: {}", space->idname) :
                                  "Custom editor unavailable";
  header->layout->label(message, ICON_ERROR);
}

static void ed_spacetype_custom_register()
{
  std::unique_ptr<SpaceType> st = std::make_unique<SpaceType>();
  st->spaceid = SPACE_CUSTOM;
  STRNCPY(st->name, "Custom");
  STRNCPY(st->idname, "CUSTOM");
  st->create = custom_space_create;
  st->free = custom_space_free;
  st->duplicate = custom_space_duplicate;
  st->space_subtype_get = custom_space_subtype_get;
  st->space_subtype_set = custom_space_subtype_set;
  st->space_subtype_item_extend = custom_space_subtype_item_extend;
  st->space_name_get = custom_space_name_get;
  st->space_icon_get = custom_space_icon_get;
  st->blend_write = custom_space_blend_write;

  ARegionType *main_region = MEM_new_zeroed<ARegionType>("custom space window region");
  main_region->regionid = RGN_TYPE_WINDOW;
  main_region->init = custom_space_main_region_init;
  main_region->layout = custom_space_main_region_layout;
  main_region->draw = custom_space_main_region_draw;
  main_region->keymapflag = ED_KEYMAP_UI;
  BLI_addhead(&st->regiontypes, main_region);

  ARegionType *toolbar = MEM_new_zeroed<ARegionType>("custom space toolbar region");
  toolbar->regionid = RGN_TYPE_TOOLS;
  toolbar->flag = ARegionTypeFlag::UsePanelCategoryTabs;
  toolbar->prefsizex = UI_SIDEBAR_PANEL_WIDTH;
  toolbar->keymapflag = ED_KEYMAP_UI;
  toolbar->init = ED_region_panels_init;
  toolbar->snap_size = ED_region_generic_panel_region_snap_size;
  toolbar->layout = ED_region_panels_layout;
  toolbar->draw = ED_region_panels_draw;
  BLI_addhead(&st->regiontypes, toolbar);

  ARegionType *sidebar = MEM_new_zeroed<ARegionType>("custom space sidebar region");
  sidebar->regionid = RGN_TYPE_UI;
  sidebar->prefsizex = UI_SIDEBAR_PANEL_WIDTH;
  sidebar->keymapflag = ED_KEYMAP_UI;
  sidebar->init = ED_region_panels_init;
  sidebar->snap_size = ED_region_generic_panel_region_snap_size;
  sidebar->layout = ED_region_panels_layout;
  sidebar->draw = ED_region_panels_draw;
  BLI_addhead(&st->regiontypes, sidebar);

  ARegionType *header = MEM_new_zeroed<ARegionType>("custom space header region");
  header->regionid = RGN_TYPE_HEADER;
  header->prefsizey = HEADERY;
  header->keymapflag = ED_KEYMAP_UI | ED_KEYMAP_VIEW2D | ED_KEYMAP_HEADER;
  header->init = custom_space_header_region_init;
  header->draw = custom_space_header_region_draw;

  HeaderType *fallback_header = MEM_new_zeroed<HeaderType>("custom space fallback header");
  STRNCPY(fallback_header->idname, "CUSTOM_HT_fallback");
  fallback_header->space_type = SPACE_CUSTOM;
  fallback_header->region_type = RGN_TYPE_HEADER;
  fallback_header->poll = custom_space_fallback_header_poll;
  fallback_header->draw = custom_space_fallback_header_draw;
  BLI_addtail(&header->headertypes, fallback_header);

  BLI_addhead(&st->regiontypes, header);

  ARegionType *footer = MEM_new_zeroed<ARegionType>("custom space footer region");
  footer->regionid = RGN_TYPE_FOOTER;
  footer->prefsizey = HEADERY;
  footer->keymapflag = ED_KEYMAP_UI | ED_KEYMAP_VIEW2D | ED_KEYMAP_FOOTER;
  footer->poll = custom_space_footer_region_poll;
  footer->init = custom_space_header_region_init;
  footer->draw = custom_space_header_region_draw;
  BLI_addhead(&st->regiontypes, footer);

  BKE_spacetype_register(std::move(st));
}

void ED_spacetypes_init()
{
  using namespace blender::ed;
  /* UI unit is a variable, may be used in some space type initialization. */
  U.widget_unit = 20;

  /* Create space types. */
  ED_spacetype_outliner();
  ED_spacetype_view3d();
  ED_spacetype_ipo();
  ED_spacetype_image();
  ED_spacetype_node();
  ED_spacetype_buttons();
  ED_spacetype_info();
  ED_spacetype_file();
  ED_spacetype_action();
  ED_spacetype_nla();
  ED_spacetype_script();
  ED_spacetype_text();
  vse::ED_spacetype_sequencer();
  ED_spacetype_console();
  ED_spacetype_userpref();
  ED_spacetype_clip();
  ED_spacetype_project();
  ED_spacetype_statusbar();
  ED_spacetype_topbar();
  spreadsheet::register_spacetype();
  ed_spacetype_custom_register();

  /* Register operator types for screen and all spaces. */
  ED_operatortypes_userpref();
  ED_operatortypes_workspace();
  ED_operatortypes_scene();
  ED_operatortypes_scene_compositor();
  ED_menutypes_scene_compositor();
  ED_operatortypes_screen();
  ED_operatortypes_anim();
  ED_operatortypes_animchannels();
  asset::operatortypes_asset();
  ED_operatortypes_gpencil_legacy();
  ED_operatortypes_grease_pencil();
  object::operatortypes_object();
  ED_operatortypes_lattice();
  ED_operatortypes_mesh();
  geometry::operatortypes_geometry();
  sculpt_paint::operatortypes_sculpt();
  ED_operatortypes_sculpt_curves();
  ED_operatortypes_uvedit();
  ED_operatortypes_paint();
  ED_operatortypes_physics();
  ED_operatortypes_curve();
  curves::operatortypes_curves();
  pointcloud::operatortypes_pointcloud();
  ED_operatortypes_armature();
  ED_operatortypes_marker();
  ED_operatortypes_metaball();
  ED_operatortypes_sound();
  ED_operatortypes_render();
  ED_operatortypes_mask();
  ED_operatortypes_io();
  ED_operatortypes_edutils();

  ui::ED_operatortypes_view2d();
  ui::operatortypes_ui();

  ED_screen_user_menu_register();

  ui::uilisttypes_ui();

  /* Gizmo types. */
  ED_gizmotypes_button_2d();
  ED_gizmotypes_dial_3d();
  ED_gizmotypes_move_3d();
  ED_gizmotypes_arrow_3d();
  ED_gizmotypes_preselect_3d();
  ED_gizmotypes_primitive_3d();
  ED_gizmotypes_blank_3d();
  ED_gizmotypes_cage_2d();
  ED_gizmotypes_cage_3d();
  ED_gizmotypes_snap_3d();

  /* Register types for operators and gizmos. */
  for (const std::unique_ptr<SpaceType> &type : BKE_spacetypes_list()) {
    /* Initialize gizmo types first, operator types need them. */
    if (type->gizmos) {
      type->gizmos();
    }
    if (type->operatortypes) {
      type->operatortypes();
    }
  }
}

void ED_spacemacros_init()
{
  using namespace blender::ed;
  /* Macros must go last since they reference other operators.
   * They need to be registered after python operators too. */
  ED_operatormacros_armature();
  ED_operatormacros_mesh();
  ED_operatormacros_uvedit();
  ED_operatormacros_metaball();
  ED_operatormacros_node();
  object::operatormacros_object();
  ED_operatormacros_file();
  ED_operatormacros_graph();
  ED_operatormacros_action();
  ED_operatormacros_clip();
  ED_operatormacros_curve();
  curves::operatormacros_curves();
  pointcloud::operatormacros_pointcloud();
  ED_operatormacros_mask();
  vse::ED_operatormacros_sequencer();
  ED_operatormacros_paint();
  ED_operatormacros_grease_pencil();
  ED_operatormacros_nla();

  /* Register dropboxes (can use macros). */
  ui::dropboxes_ui();
  for (const std::unique_ptr<SpaceType> &type : BKE_spacetypes_list()) {
    if (type->dropboxes) {
      type->dropboxes();
    }
  }
}

void ED_spacetypes_keymap(wmKeyConfig *keyconf)
{
  using namespace blender::ed;
  ED_keymap_screen(keyconf);
  ED_keymap_anim(keyconf);
  ED_keymap_animchannels(keyconf);
  ED_keymap_gpencil_legacy(keyconf);
  ED_keymap_grease_pencil(keyconf);
  object::keymap_object(keyconf);
  ED_keymap_lattice(keyconf);
  ED_keymap_mesh(keyconf);
  ED_keymap_uvedit(keyconf);
  ED_keymap_curve(keyconf);
  curves::keymap_curves(keyconf);
  pointcloud::keymap_pointcloud(keyconf);
  ED_keymap_armature(keyconf);
  ED_keymap_physics(keyconf);
  ED_keymap_metaball(keyconf);
  ED_keymap_paint(keyconf);
  ED_keymap_mask(keyconf);
  ED_keymap_marker(keyconf);
  sculpt_paint::keymap_sculpt(keyconf);

  ui::ED_keymap_view2d(keyconf);
  ui::keymap_ui(keyconf);

  transform::keymap_transform(keyconf);

  for (const std::unique_ptr<SpaceType> &type : BKE_spacetypes_list()) {
    if (type->keymap) {
      type->keymap(keyconf);
    }
  }
}

/* ********************** Custom Draw Call API ***************** */

void *ED_region_draw_cb_activate(ARegionType *art,
                                 void (*draw)(const bContext *, ARegion *, void *),
                                 void *customdata,
                                 int type)
{
  RegionDrawCB *rdc = MEM_new_zeroed<RegionDrawCB>(__func__);

  BLI_addtail(&art->drawcalls, rdc);
  rdc->draw = draw;
  rdc->customdata = customdata;
  rdc->type = type;

  return rdc;
}

bool ED_region_draw_cb_exit(ARegionType *art, void *handle)
{
  for (RegionDrawCB &rdc : art->drawcalls) {
    if (&rdc == static_cast<RegionDrawCB *>(handle)) {
      BLI_remlink(&art->drawcalls, &rdc);
      MEM_delete(&rdc);
      return true;
    }
  }
  return false;
}

static void ed_region_draw_cb_draw(const bContext *C, ARegion *region, ARegionType *art, int type)
{
  for (RegionDrawCB &rdc : art->drawcalls.items_mutable()) {
    if (rdc.type == type) {
      rdc.draw(C, region, rdc.customdata);
    }
  }
}

void ED_region_draw_cb_draw(const bContext *C, ARegion *region, int type)
{
  ed_region_draw_cb_draw(C, region, region->runtime->type, type);
}

void ED_region_surface_draw_cb_draw(const bContext *C, ARegionType *art, int type)
{
  ed_region_draw_cb_draw(C, nullptr, art, type);
}

void ED_region_draw_cb_remove_by_type(ARegionType *art, void *draw_fn, void (*free)(void *))
{
  for (RegionDrawCB &rdc : art->drawcalls.items_mutable()) {
    if (rdc.draw == draw_fn) {
      if (free) {
        free(rdc.customdata);
      }
      BLI_remlink(&art->drawcalls, &rdc);
      MEM_delete(&rdc);
    }
  }
}

}  // namespace blender
