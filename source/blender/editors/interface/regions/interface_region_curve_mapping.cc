/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edinterface
 */

#include "DNA_userdef_types.h"

#include "BKE_context.hh"

#include "UI_interface_c.hh"
#include "WM_api.hh"
#include "WM_types.hh"

#include "RNA_access.hh"

#include "interface_intern.hh"

namespace blender::ui {

Block *block_func_CURVE_MAPPING(bContext *C, PopupBlockHandle *handle, void *arg_but)
{
  ButtonCurveMapping *but = static_cast<ButtonCurveMapping *>(arg_but);

  Block *block = block_begin(C, handle->region, __func__, EmbossType::Emboss);
  block->direction = UI_DIR_UP;
  block->flag = BLOCK_LOOP | BLOCK_KEEP_OPEN | BLOCK_OUT_1;
  block_theme_style_set(block, BLOCK_THEME_STYLE_POPUP);
  block_bounds_set_normal(block, 0.5 * UI_UNIT_X);

  const uiStyle *style = style_get_dpi();
  Layout &layout = block_layout(
      block, LayoutDirection::Vertical, LayoutType::Panel, 0, 0, 10 * UI_UNIT_X, 0, 0, style);

  template_curve_mapping(&layout,
                         &but->rnapoin,
                         RNA_property_identifier(but->rnaprop),
                         but->labels,
                         but->levels,
                         but->brush,
                         but->neg_slope,
                         but->tone,
                         false);

  block_layout_resolve(block);

  return block;
}

}  // namespace blender::ui
