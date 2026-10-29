/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spoutliner
 */

#pragma once

#include "tree_element_id.hh"

namespace blender {
struct ID;
struct bContext;

namespace ed::outliner {

ARegion *image_tooltip_fn(bContext *C, ID *id, const int xy[2]);

class TreeElementIDImage final : public TreeElementID {
 public:
  TreeElementIDImage(TreeElement &legacy_te, ID &id) : TreeElementID(legacy_te, id)
  {
    this->tooltip_fn = image_tooltip_fn;
  }
};

}  // namespace ed::outliner
}  // namespace blender
