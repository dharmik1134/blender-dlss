/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spoutliner
 */

#include "tree_element_id_image.hh"
#include "DNA_image_types.h"
#include "UI_interface_c.hh"

namespace blender {

namespace ui {
struct TooltipData;
}
namespace ed::outliner {

ARegion *image_tooltip_fn(bContext *C, ID *id, const int xy[2])
{
  const float init_position[2] = {float(xy[0]) + 35.0f * UI_SCALE_FAC,
                                  float(xy[1]) + 35.0f * UI_SCALE_FAC};
  return ui::tooltip_create_from_func(
      C,
      [&](ui::TooltipData &data) { ui::tooltip_from_image(*id_cast<Image *>(id), data); },
      init_position);
}
}  // namespace ed::outliner
}  // namespace blender
