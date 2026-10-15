/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spview3d
 *
 * Compositor node gizmos drawn over the viewport compositor result.
 */

#include "WM_api.hh"
#include "WM_types.hh"

#include "NOD_compositor_gizmos.hh"

#include "view3d_intern.hh"

namespace blender {

/* -------------------------------------------------------------------- */
/** \name Split
 * \{ */

void VIEW3D_GGT_compositor_split(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Split Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_split";

  /* The gizmos are laid out in region pixel-space, so scale them independently of the view
   * (see #wm_gizmo_calculate_scale). */
  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::split_poll_space_view3d;
  gzgt->setup = nodes::gizmos::split_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::split_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::split_refresh;
}

/** \} */

}  // namespace blender
