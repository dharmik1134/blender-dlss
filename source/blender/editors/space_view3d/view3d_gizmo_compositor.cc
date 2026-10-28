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
/** \name Box Mask
 * \{ */

void VIEW3D_GGT_compositor_box_mask(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Box Mask Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_box_mask";

  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::box_mask_poll_space_view3d;
  gzgt->setup = nodes::gizmos::box_mask_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::mask_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::box_mask_refresh;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Glare
 * \{ */

void VIEW3D_GGT_compositor_glare(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Glare Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_glare";

  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::glare_poll_space_view3d;
  gzgt->setup = nodes::gizmos::glare_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::glare_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::glare_refresh;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Corner Pin
 * \{ */

void VIEW3D_GGT_compositor_corner_pin(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Corner Pin Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_corner_pin";

  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::corner_pin_poll_space_view3d;
  gzgt->setup = nodes::gizmos::corner_pin_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::corner_pin_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::corner_pin_refresh;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Ellipse Mask
 * \{ */

void VIEW3D_GGT_compositor_ellipse_mask(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Ellipse Mask Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_ellipse_mask";

  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::ellipse_mask_poll_space_view3d;
  gzgt->setup = nodes::gizmos::ellipse_mask_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::mask_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::box_mask_refresh;
}

/** \} */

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
  gzgt->draw_prepare = nodes::gizmos::bbox_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::split_refresh;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Transform
 * \{ */

void VIEW3D_GGT_compositor_transform(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Transform Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_transform";

  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::transform_poll_space_view3d;
  gzgt->setup = nodes::gizmos::transform_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::transform_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::transform_refresh;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Translate
 * \{ */

void VIEW3D_GGT_compositor_translate(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Translate Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_translate";

  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::translate_poll_space_view3d;
  gzgt->setup = nodes::gizmos::translate_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::translate_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::translate_refresh;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Scale
 * \{ */

void VIEW3D_GGT_compositor_scale(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Scale Node Widget";
  gzgt->idname = "VIEW3D_GGT_compositor_scale";

  gzgt->flag |= WM_GIZMOGROUPTYPE_PERSISTENT | WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL |
                WM_GIZMOGROUPTYPE_SCALE;

  gzgt->poll = nodes::gizmos::scale_poll_space_view3d;
  gzgt->setup = nodes::gizmos::scale_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->draw_prepare = nodes::gizmos::scale_draw_prepare_space_view3d;
  gzgt->refresh = nodes::gizmos::scale_refresh;
}

/** \} */

}  // namespace blender
