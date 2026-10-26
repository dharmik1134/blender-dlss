/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edinterface
 */

#include "BKE_colortools.hh"
#include "BKE_context.hh"
#include "BKE_library.hh"
#include "DNA_color_types.h"

#include "BLI_bounds.hh"
#include "BLI_math_base_c.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include "BLT_translation.hh"

#include "ED_screen.hh"
#include "ED_undo.hh"

#include "RNA_access.hh"
#include "RNA_prototypes.hh"

#include "UI_interface_c.hh"
#include "interface_intern.hh"
#include "interface_templates_intern.hh"

namespace blender::ui {

using blender::Vector;

namespace {
struct CurveRuntimeProperties {
  CurveMapPoint *last_pt = nullptr;
  float display_x = 0.0f;
};
}  // namespace

/**
 * Map a frequency from linear to logarithmic (0 to 1) domain.
 */
static float linear_to_log(const float x, const float min_x, const float max_x)
{
  if (min_x <= 0.0f || max_x <= min_x || x <= min_x) {
    return 0.0f;
  }
  if (x >= max_x) {
    return 1.0f;
  }
  return log(x / min_x) / log(max_x / min_x);
}
/**
 * Map a frequency from logarithmic (0 to 1) to linear domain.
 */
static float log_to_linear(const float norm_x, const float min_x, const float max_x)
{
  const float clamped_x = std::clamp(norm_x, 0.0f, 1.0f);
  return min_x * std::pow(max_x / min_x, clamped_x);
}

static bool curve_equalizer_can_zoom_out(CurveMapping *cumap)
{
  return (cumap->flag & CUMA_DO_CLIP) == 0 ||
         (BLI_rctf_size_x(&cumap->curr) < BLI_rctf_size_x(&cumap->clipr));
}

static bool curve_equalizer_can_zoom_in(CurveMapping *cumap)
{
  return (cumap->flag & CUMA_DO_CLIP) == 0 ||
         (BLI_rctf_size_x(&cumap->curr) > CURVE_ZOOM_MAX * BLI_rctf_size_x(&cumap->clipr));
}

static void curve_equalizer_zoom(CurveMapping &cumap, const float scale)
{
  const Bounds<float2> curr_bounds(float2(cumap.curr.xmin, cumap.curr.ymin),
                                   float2(cumap.curr.xmax, cumap.curr.ymax));
  const float2 offset = curr_bounds.size() * 0.5f * (scale - 1.0f);
  const Bounds<float2> new_bounds(curr_bounds.min - offset, curr_bounds.max + offset);

  Bounds<float2> clamped_bounds = new_bounds;
  /* Clamp to clip bounds if enabled, snap if the difference is small. */
  if (cumap.flag & CUMA_DO_CLIP) {
    const Bounds<float2> clip_bounds(float2(cumap.clipr.xmin, cumap.clipr.ymin),
                                     float2(cumap.clipr.xmax, cumap.clipr.ymax));
    const float2 threshold = 0.01f * clip_bounds.size();
    if (clamped_bounds.min.x < clip_bounds.min.x + threshold.x) {
      clamped_bounds.min.x = clip_bounds.min.x;
    }
    if (clamped_bounds.min.y < clip_bounds.min.y + threshold.y) {
      clamped_bounds.min.y = clip_bounds.min.y;
    }
    if (clamped_bounds.max.x > clip_bounds.max.x - threshold.x) {
      clamped_bounds.max.x = clip_bounds.max.x;
    }
    if (clamped_bounds.max.y > clip_bounds.max.y - threshold.y) {
      clamped_bounds.max.y = clip_bounds.max.y;
    }
  }
  cumap.curr.xmin = clamped_bounds.min.x;
  cumap.curr.ymin = clamped_bounds.min.y;
  cumap.curr.xmax = clamped_bounds.max.x;
  cumap.curr.ymax = clamped_bounds.max.y;
}

static void curve_equalizer_buttons_zoom_in(bContext *C, CurveMapping *cumap)
{
  if (!curve_equalizer_can_zoom_in(cumap)) {
    return;
  }

  curve_equalizer_zoom(*cumap, 0.7692f);

  ED_region_tag_redraw(CTX_wm_region(C));
}

static void curve_equalizer_buttons_zoom_out(bContext *C, CurveMapping *cumap)
{
  if (!curve_equalizer_can_zoom_out(cumap)) {
    return;
  }

  curve_equalizer_zoom(*cumap, 1.3f);

  ED_region_tag_redraw(CTX_wm_region(C));
}

static Block *curve_equalizer_tools_func(bContext *C, ARegion *region, void *cb_v)
{
  RNAUpdateCb &cb = *static_cast<RNAUpdateCb *>(cb_v);
  PointerRNA cumap_ptr = RNA_property_pointer_get(&cb.ptr, cb.prop);
  CurveMapping *cumap = static_cast<CurveMapping *>(cumap_ptr.data);

  short yco = 0;
  const short menuwidth = 10 * UI_UNIT_X;

  Block *block = block_begin(C, region, __func__, EmbossType::Emboss);

  Button *but = uiDefIconTextBut(block,
                                 ButtonType::ButMenu,
                                 ICON_BLANK1,
                                 IFACE_("Reset View"),
                                 0,
                                 yco -= UI_UNIT_Y,
                                 menuwidth,
                                 UI_UNIT_Y,
                                 nullptr,
                                 "");
  button_func_set(but, [cumap](bContext &C) {
    BKE_curvemapping_reset_view(cumap);
    ED_region_tag_redraw(CTX_wm_region(&C));
  });

  but = uiDefIconTextBut(block,
                         ButtonType::ButMenu,
                         ICON_BLANK1,
                         IFACE_("Reset Curve"),
                         0,
                         yco -= UI_UNIT_Y,
                         menuwidth,
                         UI_UNIT_Y,
                         nullptr,
                         "");
  button_func_set(but, [cumap, cb](bContext &C) {
    CurveMap *cuma = cumap->cm + cumap->cur;
    BKE_curvemap_reset(
        cuma, &cumap->clipr, CURVE_PRESET_CONSTANT_MEDIAN, CurveMapSlopeType::Negative);
    BKE_curvemapping_changed(cumap, false);
    rna_update_cb(C, cb);
    ED_undo_push(&C, "Reset Equalizer Curve");
    ED_region_tag_redraw(CTX_wm_region(&C));
  });

  block_direction_set(block, UI_DIR_DOWN);
  block_bounds_set_text(block, 3.0f * UI_UNIT_X);

  return block;
}

static void curve_equalizer_buttons_layout(Layout *layout,
                                           PointerRNA *ptr,
                                           const float min_x,
                                           const float max_x,
                                           const float max_y,
                                           const RNAUpdateCb &cb)
{
  Block *block = layout->block();
  CurveMapping *cumap = static_cast<CurveMapping *>(ptr->data);

  CurveMap *cm = cumap->cm + cumap->cur;
  const float dx = UI_UNIT_X;

  /* Set block update callback so edits to the curve notify Blender's RNA system. */
  block_funcN_set(block, rna_update_cb, MEM_new<RNAUpdateCb>(__func__, cb), nullptr);

  /* Sliders for selected curve point. */
  Vector<CurveMapPoint *> selected_points;
  bool point_last_or_first = false;
  for (int i = 0; i < cm->totpoint; i++) {
    const bool selected = (cm->curve[i].flag & CUMA_SELECT);
    if (selected) {
      selected_points.append(&cm->curve[i]);
    }
    if (ELEM(i, 0, cm->totpoint - 1) && selected) {
      point_last_or_first = true;
    }
  }

  /* Toolbar buttons */
  Layout *row = &layout->row(false);

  Layout *sub = &row->row(true);
  sub->alignment_set(LayoutAlign::Left);

  /* Auto clamped button. */
  Button *bt = uiDefIconBut(block,
                            ButtonType::But,
                            ICON_HANDLE_AUTOCLAMPED,
                            0,
                            0,
                            dx,
                            dx,
                            nullptr,
                            0.0,
                            0.0,
                            TIP_("Auto clamped"));
  button_func_set(bt, [cumap, cb](bContext &C) {
    CurveMap *cuma = cumap->cm + cumap->cur;
    BKE_curvemap_handle_set(cuma, HD_AUTO_ANIM);
    BKE_curvemapping_changed(cumap, false);
    rna_update_cb(C, cb);
  });
  for (const CurveMapPoint *cmp : selected_points) {
    if (cmp->flag & CUMA_HANDLE_AUTO_ANIM) {
      bt->flag |= UI_SELECT_DRAW;
    }
  }
  if (selected_points.is_empty()) {
    button_flag_enable(bt, BUT_DISABLED);
  }

  /* Vector handle button. */
  bt = uiDefIconBut(block,
                    ButtonType::But,
                    ICON_HANDLE_VECTOR,
                    0,
                    0,
                    dx,
                    dx,
                    nullptr,
                    0.0,
                    0.0,
                    TIP_("Vector handle"));
  button_func_set(bt, [cumap, cb](bContext &C) {
    CurveMap *cuma = cumap->cm + cumap->cur;
    BKE_curvemap_handle_set(cuma, HD_VECT);
    BKE_curvemapping_changed(cumap, false);
    rna_update_cb(C, cb);
  });
  for (const CurveMapPoint *cmp : selected_points) {
    if (cmp->flag & CUMA_HANDLE_VECTOR) {
      bt->flag |= UI_SELECT_DRAW;
    }
  }
  if (selected_points.is_empty()) {
    button_flag_enable(bt, BUT_DISABLED);
  }

  sub = &row->row(true);
  sub->alignment_set(LayoutAlign::Right);
  /* Zoom in */
  bt = uiDefIconBut(
      block, ButtonType::But, ICON_ZOOM_IN, 0, 0, dx, dx, nullptr, 0.0, 0.0, TIP_("Zoom in"));
  button_func_set(bt, [cumap](bContext &C) { curve_equalizer_buttons_zoom_in(&C, cumap); });
  if (!curve_equalizer_can_zoom_in(cumap)) {
    button_disable(bt, "");
  }

  /* Zoom out */
  bt = uiDefIconBut(
      block, ButtonType::But, ICON_ZOOM_OUT, 0, 0, dx, dx, nullptr, 0.0, 0.0, TIP_("Zoom out"));
  button_func_set(bt, [cumap](bContext &C) { curve_equalizer_buttons_zoom_out(&C, cumap); });
  if (!curve_equalizer_can_zoom_out(cumap)) {
    button_disable(bt, "");
  }

  /* Tools menu dropdown [ v ]. */
  RNAUpdateCb *tools_cb = MEM_new<RNAUpdateCb>(__func__, cb);
  bt = uiDefIconBlockBut(
      block, curve_equalizer_tools_func, tools_cb, ICON_NONE, 0, 0, dx, dx, TIP_("Tools"));
  button_funcN_set(bt, [](bContext *, void *, void *) {}, tools_cb, nullptr);

  /* Curve itself. */
  const int size = max_ii(layout->width(), UI_UNIT_X);
  layout->row(false);
  ButtonCurveMapping *curve_but = static_cast<ButtonCurveMapping *>(
      uiDefBut(block,
               ButtonType::Curve,
               IFACE_("Edit Curve Map"),
               0,
               0,
               size,
               8.0f * UI_UNIT_X,
               cumap,
               0.0f,
               1.0f,
               ""));
  curve_but->gradient_type = GRAD_EQ;
  if (!layout->active()) {
    button_flag_enable(curve_but, BUT_INACTIVE);
  }

  if (!selected_points.is_empty()) {
    Layout &details_row = layout->row(true);
    details_row.alignment_set(LayoutAlign::Left);

    auto curve_runtime = std::make_shared<CurveRuntimeProperties>();
    curve_runtime->last_pt = BKE_curvemap_active_get(cm);
    if (!curve_runtime->last_pt) {
      curve_runtime->last_pt = selected_points.first();
    }
    curve_runtime->display_x = log_to_linear(curve_runtime->last_pt->x, min_x, max_x);

    const float slider_min_freq = log_to_linear(cumap->clipr.xmin, min_x, max_x);
    const float slider_max_freq = log_to_linear(cumap->clipr.xmax, min_x, max_x);

    /* X-axis slider */
    bt = uiDefButV(block,
                   ButtonType::Num,
                   IFACE_("Frequency:"),
                   0,
                   0,
                   UI_UNIT_X * 7,
                   UI_UNIT_Y,
                   &curve_runtime->display_x,
                   slider_min_freq,
                   slider_max_freq,
                   TIP_("Frequency (Hz)"));
    button_number_step_size_set(bt, 1.0f);
    button_number_precision_set(bt, 2.0f);
    button_func_set(bt, [cumap, cb, curve_runtime, min_x, max_x](bContext &C) {
      curve_runtime->last_pt->x = linear_to_log(curve_runtime->display_x, min_x, max_x);
      BKE_curvemapping_changed(cumap, true);
      rna_update_cb(C, cb);
    });

    /* Y-axis slider */
    bt = uiDefButV(block,
                   ButtonType::Num,
                   IFACE_("Gain:"),
                   0,
                   0,
                   UI_UNIT_X * 5,
                   UI_UNIT_Y,
                   &curve_runtime->last_pt->y,
                   -max_y,
                   max_y,
                   TIP_("Gain (dB)"));
    button_number_step_size_set(bt, 1.0f);
    button_number_precision_set(bt, 2.0f);
    button_func_set(bt, [cumap, cb](bContext &C) {
      BKE_curvemapping_changed(cumap, true);
      rna_update_cb(C, cb);
    });

    /* Delete selected point button. */
    bt = uiDefIconBut(
        block, ButtonType::But, ICON_X, 0, 0, dx, dx, nullptr, 0.0, 0.0, TIP_("Delete point"));
    button_func_set(bt, [cumap, cb](bContext &C) {
      CurveMap *cuma = cumap->cm + cumap->cur;
      BKE_curvemap_remove(cuma, SELECT);
      BKE_curvemapping_changed(cumap, false);
      rna_update_cb(C, cb);
    });
    if (point_last_or_first) {
      button_flag_enable(bt, BUT_DISABLED);
    }
  }

  /* Reset block callback so subsequent buttons are not affected. */
  block_funcN_set(block, nullptr, nullptr, nullptr, nullptr, nullptr);
}

void template_curve_equalizer(Layout *layout,
                              PointerRNA *ptr,
                              const StringRefNull propname,
                              float min_x,
                              float max_x,
                              float max_y)
{
  PropertyRNA *prop = RNA_struct_find_property(ptr, propname.c_str());
  Block *block = layout->block();

  if (!prop) {
    RNA_warning(
        "curve property not found: %s.%s", RNA_struct_identifier(ptr->type), propname.c_str());
    return;
  }

  if (RNA_property_type(prop) != PROP_POINTER) {
    RNA_warning(
        "curve is not a pointer: %s.%s", RNA_struct_identifier(ptr->type), propname.c_str());
    return;
  }

  PointerRNA cptr = RNA_property_pointer_get(ptr, prop);
  if (!cptr.data || !RNA_struct_is_a(cptr.type, RNA_CurveMapping)) {
    return;
  }

  ID *id = cptr.owner_id;
  block_lock_set(block, (id && !ID_IS_EDITABLE(id)), ERROR_LIBDATA_MESSAGE);

  curve_equalizer_buttons_layout(layout, &cptr, min_x, max_x, max_y, RNAUpdateCb{*ptr, prop});
  block_lock_clear(block);
}

}  // namespace blender::ui
