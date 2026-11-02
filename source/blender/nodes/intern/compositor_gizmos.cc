/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include <optional>

#include "BLI_listbase_iterator.hh"
#include "BLI_math_matrix_c.hh"
#include "BLI_math_rotation_c.hh"
#include "BLI_math_vector.hh"
#include "BLI_math_vector_c.hh"
#include "BLI_rect.hh"
#include "BLI_string.hh"

#include "BKE_compositor.hh"
#include "BKE_context.hh"
#include "BKE_image.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"

#include "DNA_listBase.h"
#include "DNA_node_types.h"
#include "DNA_scene_types.h"
#include "DNA_screen_types.h"
#include "DNA_space_types.h"
#include "DNA_userdef_types.h"
#include "DNA_view3d_types.h"
#include "DNA_windowmanager_types.h"

#include "ED_gizmo_library.hh"
#include "ED_image.hh"

#include "IMB_imbuf_types.hh"

#include "RNA_access.hh"
#include "RNA_prototypes.hh"

#include "WM_api.hh"
#include "WM_types.hh"

#include "NOD_compositor_gizmos.hh" /* Own include. */
#include "NOD_eval_log.hh"

namespace blender::nodes::gizmos {

/* -------------------------------------------------------------------- */
/** \name Local Utilities
 * \{ */

static float2 GIZMO_NODE_DEFAULT_DIMS{64.0f, 64.0f};

static float2 node_gizmo_safe_calc_dims(const ImBuf *ibuf, const float2 &fallback_dims)
{
  if (ibuf && ibuf->x > 0 && ibuf->y > 0) {
    return float2{float(ibuf->x), float(ibuf->y)};
  }

  /* We typically want to divide by dims, so avoid returning zero here. */
  BLI_assert(!math::is_any_zero(fallback_dims));
  return fallback_dims;
}

static void node_gizmo_calc_matrix_space_with_image_dims(const ARegion *region,
                                                         const float zoom,
                                                         const float2 space_offset,
                                                         const float2 &image_dims,
                                                         const float2 &image_offset,
                                                         float matrix_space[4][4])
{
  unit_m4(matrix_space);
  mul_v3_fl(matrix_space[0], zoom * image_dims.x);
  mul_v3_fl(matrix_space[1], zoom * image_dims.y);
  matrix_space[3][0] = ((region->winx / 2) + space_offset.x) -
                       ((image_dims.x / 2.0f - image_offset.x + 0.5f) * zoom);
  matrix_space[3][1] = ((region->winy / 2) + space_offset.y) -
                       ((image_dims.y / 2.0f - image_offset.y + 0.5f) * zoom);
}

static void node_gizmo_calc_matrix_space(const ARegion *region,
                                         const float zoom,
                                         const float2 offset,
                                         float matrix_space[4][4])
{
  unit_m4(matrix_space);
  mul_v3_fl(matrix_space[0], zoom);
  mul_v3_fl(matrix_space[1], zoom);
  matrix_space[3][0] = (region->winx / 2) - offset.x - 0.5f * zoom;
  matrix_space[3][1] = (region->winy / 2) - offset.y - 0.5f * zoom;
}

/* Bounds of the composited image of the viewport compositor, in region pixels. */
struct ViewportCompositorBounds {
  /* Bounds of the whole composited image. */
  float2 display_min = {0.0f, 0.0f};
  float2 display_size = {0.0f, 0.0f};
  /* Bounds of the visible part of the composited image. */
  float2 data_min = {0.0f, 0.0f};
  float2 data_size = {0.0f, 0.0f};
  /* Offset of the data window within the display window. */
  float2 data_offset = {0.0f, 0.0f};
  /* Size of a pixel relative to the render resolution. */
  float2 pixel_size = {1.0f, 1.0f};
};

static bool view3d_compositor_bounds(const bContext &C, ViewportCompositorBounds &r_bounds)
{
  const View3D *v3d = CTX_wm_view3d(&C);
  const RegionView3D *rv3d = CTX_wm_region_view3d(&C);
  const ARegion *region = CTX_wm_region(&C);
  const Scene *scene = CTX_data_scene(&C);
  const Depsgraph *depsgraph = CTX_data_depsgraph_pointer(&C);
  if (v3d == nullptr || rv3d == nullptr || region == nullptr || scene == nullptr ||
      depsgraph == nullptr)
  {
    return false;
  }

  const int2 region_size(region->winx, region->winy);
  const std::optional<bke::compositor::ViewportCompositingRegion> compositor_region =
      bke::compositor::get_viewport_compositing_region(
          *scene, *depsgraph, *v3d, *rv3d, region_size, region_size, true);
  if (!compositor_region) {
    return false;
  }

  r_bounds.display_min = float2(compositor_region->display_min);
  r_bounds.display_size = float2(compositor_region->display_size);
  r_bounds.data_min = float2(compositor_region->data_min);
  r_bounds.data_size = float2(compositor_region->data_size);
  r_bounds.data_offset = float2(compositor_region->data_offset);
  r_bounds.pixel_size = compositor_region->pixel_size;
  return true;
}

enum class ViewportGizmoSpace {
  /** Image pixel coordinates relative to the center of the visible (data) window. */
  Data,
  /** Image coordinates relative to the center of the whole (display) window. */
  Display,
  /** Normalized coordinates relative to the data window. */
  DataNormalized,
};

struct ViewportGizmoMapping {
  float2 dims = {0.0f, 0.0f};
  float2 offset = {0.0f, 0.0f};
  float2 origin = {0.0f, 0.0f};
  float2 scale = {1.0f, 1.0f};
  float2 pixel_size = {1.0f, 1.0f};
};

static bool view3d_gizmo_mapping(const bContext &C,
                                 const ViewportGizmoSpace space,
                                 ViewportGizmoMapping &r_mapping)
{
  ViewportCompositorBounds compositor_bounds;
  if (!view3d_compositor_bounds(C, compositor_bounds)) {
    return false;
  }

  r_mapping.pixel_size = compositor_bounds.pixel_size;

  switch (space) {
    case ViewportGizmoSpace::Data:
      /* The visible part of the image maps one to one onto the region, and the gizmo coordinates
       * are relative to the center of that image. */
      r_mapping.dims = compositor_bounds.data_size;
      r_mapping.origin = compositor_bounds.data_min + 0.5f * compositor_bounds.data_size;
      break;
    case ViewportGizmoSpace::Display:
      /* The gizmo coordinates are relative to the whole image, whose center is offset by the data
       * window offset because the gizmos add that offset to their coordinates. */
      r_mapping.dims = compositor_bounds.display_size;
      r_mapping.offset = compositor_bounds.data_offset;
      r_mapping.origin = compositor_bounds.display_min + 0.5f * compositor_bounds.display_size -
                         compositor_bounds.data_offset;
      break;
    case ViewportGizmoSpace::DataNormalized:
      r_mapping.dims = compositor_bounds.data_size;
      r_mapping.origin = compositor_bounds.data_min;
      r_mapping.scale = compositor_bounds.data_size;
      break;
  }

  return true;
}

/* Map the image space of a gizmo onto the region. */
static void node_gizmo_calc_matrix_space_view3d(const ViewportGizmoMapping &mapping,
                                                float matrix_space[4][4])
{
  unit_m4(matrix_space);
  matrix_space[0][0] = mapping.scale.x;
  matrix_space[1][1] = mapping.scale.y;
  /* Half pixel offset, matches the image editor gizmos. */
  matrix_space[3][0] = mapping.origin.x - 0.5f;
  matrix_space[3][1] = mapping.origin.y - 0.5f;
}

/* Node group of the active compositor effect evaluated by the viewport compositor, or nullptr. */
static bNodeTree *view3d_compositor_tree(const bContext &C)
{
  Scene *scene = CTX_data_scene(&C);
  if (scene == nullptr) {
    return nullptr;
  }
  const SceneCompositorEffect *effect = bke::compositor::get_active_effect(*scene);
  return effect != nullptr ? effect->node_group : nullptr;
}

static void node_gizmo_set_space_scale_basis(const bContext &C, wmGizmo &gz, const float factor)
{
  gz.scale_basis = CTX_wm_view3d(&C) != nullptr ? factor * U.gizmo_size : factor;
}

static bool node_gizmo_is_set_visible(const SpaceNode &snode)
{
  if ((snode.flag & SNODE_BACKDRAW) == 0) {
    return false;
  }

  if (!snode.edittree || snode.edittree->type != NTREE_COMPOSIT) {
    return false;
  }

  if (!(snode.gizmo_flag & (SNODE_GIZMO_HIDE | SNODE_GIZMO_HIDE_ACTIVE_NODE))) {
    return true;
  }

  return false;
}

static bool image_gizmo_is_set_visible(const SpaceImage &sima)
{
  if (!ELEM(sima.mode, SI_MODE_VIEW, SI_MODE_MASK)) {
    return false;
  }

  if (sima.gizmo_flag & SI_GIZMO_HIDE_ACTIVE_NODE) {
    return false;
  }

  Image *image = ED_space_image(&sima);
  if (!(image && image->source == IMA_SRC_VIEWER && image->type == IMA_TYPE_COMPOSITE)) {
    return false;
  }

  return true;
}

static bool gizmo_is_interacting(const wmGizmo &gz)
{
  return gz.interaction_data != nullptr;
}

/** The compositor clears its log at the start of every evaluation, so syncing during those times
 * would make the gizmo jump to the fallback values. */
static bool should_sync_gizmo_state_from_log(const bContext &C,
                                             const bNode &node,
                                             const wmGizmo &gz)
{
  if (gizmo_is_interacting(gz)) {
    return false;
  }

  eval_log::ContextualNodeTreeLogs tree_logs = eval_log::NodesEvalLog::get_contextual_tree_logs(C);
  eval_log::NodeTreeLog *tree_log = tree_logs.get_main_tree_log(node);
  if (!tree_log) {
    return false;
  }

  tree_log->ensure_evaluated_gizmo_nodes();
  return tree_log->evaluated_gizmo_nodes.contains(node.identifier);
}

static bool view3d_gizmo_is_set_visible(const View3D &v3d,
                                        const RegionView3D &rv3d,
                                        const Scene &scene)
{
  if (v3d.gizmo_flag & (V3D_GIZMO_HIDE | V3D_GIZMO_HIDE_SCENE_EFFECT)) {
    return false;
  }

  if (!bke::compositor::is_viewport_compositor_enabled(v3d, rv3d)) {
    return false;
  }

  const SceneCompositorEffect *effect = bke::compositor::get_active_effect(scene);
  if (effect == nullptr) {
    return false;
  }

  return bke::compositor::is_effect_enabled(*effect, bke::compositor::ExecutionMode::Preview);
}

static bNodeTree *view3d_gizmo_active_tree(const bContext &C)
{
  const View3D *v3d = CTX_wm_view3d(&C);
  const RegionView3D *rv3d = CTX_wm_region_view3d(&C);
  if (v3d == nullptr || rv3d == nullptr) {
    return nullptr;
  }

  if (!view3d_gizmo_is_set_visible(*v3d, *rv3d, *CTX_data_scene(&C))) {
    return nullptr;
  }

  return view3d_compositor_tree(C);
}

static bNodeTree *gizmo_active_tree(const bContext &C)
{
  if (SpaceNode *snode = CTX_wm_space_node(&C)) {
    if (snode->edittree != nullptr && snode->edittree->type == NTREE_COMPOSIT) {
      return snode->edittree;
    }
    return nullptr;
  }

  if (CTX_wm_space_image(&C) != nullptr) {
    const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(C);
    return snode != nullptr ? snode->edittree : nullptr;
  }

  if (CTX_wm_view3d(&C) != nullptr) {
    return view3d_gizmo_active_tree(C);
  }

  return nullptr;
}

static std::pair<bNodeTree *, bNode *> gizmo_active_node(const bContext &C)
{
  bNodeTree *tree = gizmo_active_tree(C);
  bNode *node = tree != nullptr ? bke::node_get_active(*tree) : nullptr;
  return {tree, node};
}

struct CompositorGizmoSpace {
  float2 dims = {0.0f, 0.0f};
  float2 offset = {0.0f, 0.0f};
  float2 pixel_size = {1.0f, 1.0f};
};

/* Fill in the image space of the space of the given context.
 * Returns false if it is unavailable. */
static bool gizmo_image_space(const bContext &C,
                              const ViewportGizmoSpace space,
                              const float2 &fallback_dims,
                              CompositorGizmoSpace &r_space)
{
  if (CTX_wm_view3d(&C)) {
    ViewportGizmoMapping mapping;
    if (!view3d_gizmo_mapping(C, space, mapping)) {
      return false;
    }
    r_space.dims = mapping.dims;
    r_space.offset = mapping.offset;
    r_space.pixel_size = mapping.pixel_size;
    return true;
  }

  Image *image = BKE_image_ensure_viewer(CTX_data_main(&C), IMA_TYPE_COMPOSITE, "Viewer Node");
  void *lock;
  ImBuf *ibuf = BKE_image_acquire_ibuf(image, nullptr, &lock);

  if (ibuf == nullptr) [[unlikely]] {
    BKE_image_release_ibuf(image, ibuf, lock);
    return false;
  }

  r_space.dims = node_gizmo_safe_calc_dims(ibuf, fallback_dims);
  r_space.offset = flag_is_set(ibuf->flags, ImBufFlags::HasDisplayWindow) ?
                       float2(ibuf->display_offset) :
                       float2(0.0f);

  BKE_image_release_ibuf(image, ibuf, lock);
  return true;
}

static void apply_socket_callback(
    bNode &node,
    const UString socket_identifier,
    const FunctionRef<void(PointerRNA &, PropertyRNA *, int)> callback,
    const int index = 0)
{
  bNodeSocket *socket = bke::node_find_socket(node, SOCK_IN, socket_identifier);
  BLI_assert(socket != nullptr);
  PointerRNA ptr = RNA_pointer_create_discrete(&node.owner_tree().id, RNA_NodeSocket, socket);
  PropertyRNA *prop = RNA_struct_find_property(&ptr, "default_value");
  callback(ptr, prop, index);
}

static void gizmo_group_enable_undo(wmGizmoGroup *gzgroup)
{
  for (wmGizmo &gz : gzgroup->gizmos) {
    WM_gizmo_set_flag(&gz, WM_GIZMO_NEEDS_UNDO, true);
  }
}

/* The log of the image connected to the given input socket. */
static const eval_log::ImageInfoLog *gizmo_input_image_log(const bContext &C,
                                                           const bNode &node,
                                                           const UString socket_name)
{
  const bNodeSocket *image_input = bke::node_find_socket(node, SOCK_IN, socket_name);
  if (!image_input) {
    return nullptr;
  }

  eval_log::ContextualNodeTreeLogs tree_logs = eval_log::NodesEvalLog::get_contextual_tree_logs(C);
  eval_log::NodeTreeLog *tree_log = tree_logs.get_main_tree_log(*image_input);
  if (!tree_log) {
    return nullptr;
  }

  tree_log->ensure_socket_values();
  return dynamic_cast<const eval_log::ImageInfoLog *>(
      tree_log->find_socket_value_log(*image_input));
}

/** \} */

struct NodeBBoxWidgetGroup {
  wmGizmo *border;

  struct {
    float2 dims;
    float2 offset;
    float2 pixel_size;
  } state;

  struct {
    PointerRNA ptr;
    PropertyRNA *prop;
    bContext *context;
  } update_data;
};

static bool show_box_mask_gizmo(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);
  if (node == nullptr) {
    return false;
  }

  if (node->is_type("CompositorNodeBoxMask"_ustr)) {
    node_tree.ensure_topology_cache();
    for (bNodeSocket &input : node->inputs) {
      if (STR_ELEM(input.name, "Position", "Size", "Rotation") && input.is_directly_linked()) {
        return false;
      }
    }
    return true;
  }

  return false;
}

bool box_mask_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_box_mask_gizmo(*snode->edittree);
}

bool box_mask_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_box_mask_gizmo(*snode->edittree);
}

bool box_mask_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_box_mask_gizmo(*tree);
}

void box_mask_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *mask_group = MEM_new<NodeBBoxWidgetGroup>(__func__);
  mask_group->border = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  node_gizmo_set_space_scale_basis(*C, *mask_group->border, 1.0f);

  RNA_enum_set(mask_group->border->ptr,
               "transform",
               ED_GIZMO_CAGE_XFORM_FLAG_TRANSLATE | ED_GIZMO_CAGE_XFORM_FLAG_ROTATE |
                   ED_GIZMO_CAGE_XFORM_FLAG_SCALE);

  RNA_enum_set(mask_group->border->ptr,
               "draw_options",
               ED_GIZMO_CAGE_DRAW_FLAG_XFORM_CENTER_HANDLE |
                   ED_GIZMO_CAGE_DRAW_FLAG_CORNER_HANDLES);

  gzgroup->customdata = mask_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeBBoxWidgetGroup *>(customdata));
  };

  gizmo_group_enable_undo(gzgroup);
}

void bbox_draw_prepare_space_node(const bContext *C, wmGizmoGroup *gzgroup)
{
  ARegion *region = CTX_wm_region(C);
  wmGizmo *gz = gzgroup->gizmos.first();

  SpaceNode *snode = CTX_wm_space_node(C);

  node_gizmo_calc_matrix_space(
      region, snode->zoom, float2{-snode->xof, -snode->yof}, gz->matrix_space);
}

void bbox_draw_prepare_space_image(const bContext *C, wmGizmoGroup *gzgroup)
{
  ARegion *region = CTX_wm_region(C);
  wmGizmo *gz = gzgroup->gizmos.first();

  SpaceImage *sima = CTX_wm_space_image(C);
  const float2 offset = float2{sima->xof, sima->yof} * sima->zoom;

  node_gizmo_calc_matrix_space(region, sima->zoom, offset, gz->matrix_space);
}

/* Build the split gizmo matrix in the image pixel-space of the given dims and offset. */
static void split_gizmo_calc_matrix(const bNode &node,
                                    const float2 &dims,
                                    const float2 &offset,
                                    float matrix[4][4])
{
  const bNodeSocket *pos_input = bke::node_find_socket(node, SOCK_IN, "Position"_ustr);
  const float2 pos = pos_input->default_value_typed<bNodeSocketValueVector>()->value;

  const bNodeSocket *rotation_input = bke::node_find_socket(node, SOCK_IN, "Rotation"_ustr);
  const float rotation = rotation_input->default_value_typed<bNodeSocketValueFloat>()->value;

  const float gizmo_width = 0.1f;
  float rot[3][3];
  axis_angle_to_mat3_single(rot, 'Z', rotation);
  loc_rot_size_to_mat4(
      matrix,
      float3{(pos.x - 0.5f) * dims.x + offset.x, (pos.y - 0.5f) * dims.y + offset.y, 0.0f},
      rot,
      float3{gizmo_width, std::numeric_limits<float>::epsilon(), 1.0f});
}

static void gizmo_node_box_mask_prop_matrix_get(const wmGizmo *gz,
                                                wmGizmoProperty *gz_prop,
                                                void *value_p)
{
  float (*matrix)[4] = static_cast<float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *mask_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 dims = mask_group->state.dims;
  const float2 offset = mask_group->state.offset;
  const bNode *node = static_cast<const bNode *>(gz_prop->custom_func.user_data);
  const float aspect = dims.x / dims.y;

  float loc[3], rot[3][3], size[3];
  mat4_to_loc_rot_size(loc, rot, size, matrix);

  const bNodeSocket *rotation_input = bke::node_find_socket(*node, SOCK_IN, "Rotation"_ustr);
  const float rotation = rotation_input->default_value_typed<bNodeSocketValueFloat>()->value;
  axis_angle_to_mat3_single(rot, 'Z', rotation);

  const bNodeSocket *position_input = bke::node_find_socket(*node, SOCK_IN, "Position"_ustr);
  const float2 position = position_input->default_value_typed<bNodeSocketValueVector>()->value;
  loc[0] = (position.x - 0.5) * dims.x + offset.x;
  loc[1] = (position.y - 0.5) * dims.y + offset.y;
  loc[2] = 0;

  const bNodeSocket *size_input = bke::node_find_socket(*node, SOCK_IN, "Size"_ustr);
  const float2 size_value = size_input->default_value_typed<bNodeSocketValueVector>()->value;
  size[0] = size_value.x;
  size[1] = size_value.y * aspect;
  size[2] = 1;

  loc_rot_size_to_mat4(matrix, loc, rot, size);
}

static void gizmo_node_bbox_update(NodeBBoxWidgetGroup *bbox_group)
{
  RNA_property_update(
      bbox_group->update_data.context, &bbox_group->update_data.ptr, bbox_group->update_data.prop);
}

static void gizmo_node_box_mask_prop_matrix_set(const wmGizmo *gz,
                                                wmGizmoProperty *gz_prop,
                                                const void *value_p)
{
  const float (*matrix)[4] = static_cast<const float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *mask_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 dims = mask_group->state.dims;
  const float2 offset = mask_group->state.offset;
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  bNodeSocket *position_input = bke::node_find_socket(*node, SOCK_IN, "Position"_ustr);
  const float2 position = position_input->default_value_typed<bNodeSocketValueVector>()->value;

  bNodeSocket *size_input = bke::node_find_socket(*node, SOCK_IN, "Size"_ustr);
  const float2 size_value = size_input->default_value_typed<bNodeSocketValueVector>()->value;

  const float aspect = dims.x / dims.y;
  rctf rct;
  rct.xmin = position.x - size_value.x / 2;
  rct.xmax = position.x + size_value.x / 2;
  rct.ymin = position.y - size_value.y / 2;
  rct.ymax = position.y + size_value.y / 2;

  float loc[3];
  float rot[3][3];
  float size[3];
  mat4_to_loc_rot_size(loc, rot, size, matrix);

  float eul[3];

  /* Rotation can't be extracted from matrix when the gizmo width or height is zero. */
  if (size[0] != 0 and size[1] != 0) {
    mat4_to_eul(eul, matrix);
    bNodeSocket *rotation_input = bke::node_find_socket(*node, SOCK_IN, "Rotation"_ustr);
    rotation_input->default_value_typed<bNodeSocketValueFloat>()->value = eul[2];
  }

  BLI_rctf_resize(&rct, fabsf(size[0]), fabsf(size[1]) / aspect);
  BLI_rctf_recenter(
      &rct, ((loc[0] - offset.x) / dims.x) + 0.5, ((loc[1] - offset.y) / dims.y) + 0.5);

  size_input->default_value_typed<bNodeSocketValueVector>()->value[0] = size[0];
  size_input->default_value_typed<bNodeSocketValueVector>()->value[1] = size[1] / aspect;
  position_input->default_value_typed<bNodeSocketValueVector>()->value[0] = rct.xmin + size[0] / 2;
  position_input->default_value_typed<bNodeSocketValueVector>()->value[1] = rct.ymin +
                                                                            size[1] / aspect / 2;

  gizmo_node_bbox_update(mask_group);
}

static void gizmo_node_box_mask_foreach_rna_prop(
    wmGizmoProperty *gz_prop,
    const FunctionRef<void(PointerRNA &ptr, PropertyRNA *prop, int index)> callback)
{
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  apply_socket_callback(*node, "Position"_ustr, callback, -1);
  apply_socket_callback(*node, "Size"_ustr, callback, -1);
  apply_socket_callback(*node, "Rotation"_ustr, callback);
}

static float2 translate_gizmo_input_offset(const bContext &C,
                                           const bNode &node,
                                           const UString socket_name);
static float2 gizmo_input_dims_from_log(const bContext &C,
                                        const bNode &node,
                                        const UString socket_name,
                                        const float2 &fallback);

static void box_mask_refresh_impl(const bContext &C,
                                  wmGizmoGroup &gzgroup,
                                  const ViewportCompositorBounds *view3d_bounds)
{
  NodeBBoxWidgetGroup *mask_group = static_cast<NodeBBoxWidgetGroup *>(gzgroup.customdata);
  wmGizmo *gz = mask_group->border;

  auto [tree, node] = gizmo_active_node(C);
  if (node == nullptr) {
    WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
    return;
  }

  if (CTX_wm_view3d(&C) != nullptr) {
    /* The mask is normalized relative to the display window of its input image, which is not
     * necessarily the camera region. Without a linked input image, the mask is relative to the
     * whole composited image instead. */
    ViewportCompositorBounds owned_bounds;
    if (view3d_bounds == nullptr) {
      if (!view3d_compositor_bounds(C, owned_bounds)) {
        WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
        return;
      }
      view3d_bounds = &owned_bounds;
    }
    mask_group->state.dims = gizmo_input_dims_from_log(
        C, *node, "Mask"_ustr, float2(view3d_bounds->display_size));
    mask_group->state.offset = translate_gizmo_input_offset(C, *node, "Mask"_ustr);
    const eval_log::ImageInfoLog *image_log = gizmo_input_image_log(C, *node, "Mask"_ustr);
    mask_group->state.pixel_size = image_log ? image_log->pixel_size : float2(1.0f);
  }
  else {
    CompositorGizmoSpace space;
    if (!gizmo_image_space(C, ViewportGizmoSpace::Display, GIZMO_NODE_DEFAULT_DIMS, space)) {
      WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
      return;
    }
    mask_group->state.dims = space.dims;
    mask_group->state.offset = space.offset;
  }

  RNA_float_set_array(gz->ptr, "dimensions", mask_group->state.dims);
  WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, false);

  mask_group->update_data.context = const_cast<bContext *>(&C);
  bNodeSocket *source_input = bke::node_find_socket(*node, SOCK_IN, "Mask"_ustr);
  mask_group->update_data.ptr = RNA_pointer_create_discrete(
      &tree->id, RNA_NodeSocket, source_input);
  mask_group->update_data.prop = RNA_struct_find_property(&mask_group->update_data.ptr, "enabled");
  BLI_assert(mask_group->update_data.prop != nullptr);

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_node_box_mask_prop_matrix_get;
  params.value_set_fn = gizmo_node_box_mask_prop_matrix_set;
  params.range_get_fn = nullptr;
  params.user_data = node;
  params.foreach_rna_prop_fn = gizmo_node_box_mask_foreach_rna_prop;
  WM_gizmo_target_property_def_func(gz, "matrix", &params);
}

void box_mask_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  box_mask_refresh_impl(*C, *gzgroup, nullptr);
}

static void node_input_to_rect(const bNode *node,
                               const float2 &dims,
                               const float2 offset,
                               const float2 pixel_size,
                               rctf *r_rect)
{
  const bNodeSocket *x_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  PointerRNA x_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(x_input));
  const float xmin = float(RNA_int_get(&x_input_rna_pointer, "default_value")) * pixel_size.x;

  const bNodeSocket *y_input = bke::node_find_socket(*node, SOCK_IN, "Y"_ustr);
  PointerRNA y_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(y_input));
  const float ymin = float(RNA_int_get(&y_input_rna_pointer, "default_value")) * pixel_size.y;

  const bNodeSocket *width_input = bke::node_find_socket(*node, SOCK_IN, "Width"_ustr);
  PointerRNA width_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(width_input));
  const float width = float(RNA_int_get(&width_input_rna_pointer, "default_value")) * pixel_size.x;

  const bNodeSocket *height_input = bke::node_find_socket(*node, SOCK_IN, "Height"_ustr);
  PointerRNA height_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(height_input));
  const float height = float(RNA_int_get(&height_input_rna_pointer, "default_value")) *
                       pixel_size.y;

  r_rect->xmin = (xmin + offset.x) / dims.x;
  r_rect->xmax = (xmin + width + offset.x) / dims.x;
  r_rect->ymin = (ymin + offset.y) / dims.y;
  r_rect->ymax = (ymin + height + offset.y) / dims.y;
}

static void node_input_from_rect(bNode *node,
                                 const rctf *rect,
                                 const float2 &dims,
                                 const float2 &offset,
                                 const float2 &pixel_size)
{
  bNodeSocket *x_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  PointerRNA x_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(x_input));

  bNodeSocket *y_input = bke::node_find_socket(*node, SOCK_IN, "Y"_ustr);
  PointerRNA y_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(y_input));

  bNodeSocket *width_input = bke::node_find_socket(*node, SOCK_IN, "Width"_ustr);
  PointerRNA width_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(width_input));

  bNodeSocket *height_input = bke::node_find_socket(*node, SOCK_IN, "Height"_ustr);
  PointerRNA height_input_rna_pointer = RNA_pointer_create_discrete(
      nullptr, RNA_NodeSocket, const_cast<bNodeSocket *>(height_input));

  const float xmin = (rect->xmin * dims.x - offset.x) / pixel_size.x;
  const float xmax = (rect->xmax * dims.x - offset.x) / pixel_size.x;
  const float width = xmax - xmin;
  const float ymin = (rect->ymin * dims.y - offset.y) / pixel_size.y;
  const float ymax = (rect->ymax * dims.y - offset.y) / pixel_size.y;
  const float height = ymax - ymin;

  RNA_int_set(&x_input_rna_pointer, "default_value", math::round(xmin));
  RNA_int_set(&y_input_rna_pointer, "default_value", math::round(ymin));
  RNA_int_set(&width_input_rna_pointer, "default_value", math::round(width));
  RNA_int_set(&height_input_rna_pointer, "default_value", math::round(height));
}

static void gizmo_node_crop_prop_matrix_get(const wmGizmo *gz,
                                            wmGizmoProperty *gz_prop,
                                            void *value_p)
{
  float (*matrix)[4] = static_cast<float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *crop_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 dims = crop_group->state.dims;
  const float2 offset = crop_group->state.offset;
  const float2 pixel_size = crop_group->state.pixel_size;
  const bNode *node = static_cast<const bNode *>(gz_prop->custom_func.user_data);

  rctf rct;
  node_input_to_rect(node, dims, offset, pixel_size, &rct);

  matrix[0][0] = fabsf(BLI_rctf_size_x(&rct));
  matrix[1][1] = fabsf(BLI_rctf_size_y(&rct));
  matrix[3][0] = (BLI_rctf_cent_x(&rct) - 0.5f) * dims[0];
  matrix[3][1] = (BLI_rctf_cent_y(&rct) - 0.5f) * dims[1];
}

static void gizmo_node_crop_prop_matrix_set(const wmGizmo *gz,
                                            wmGizmoProperty *gz_prop,
                                            const void *value_p)
{
  const float (*matrix)[4] = static_cast<const float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *crop_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 dims = crop_group->state.dims;
  const float2 offset = crop_group->state.offset;
  const float2 pixel_size = crop_group->state.pixel_size;
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  rctf rct;
  node_input_to_rect(node, dims, offset, pixel_size, &rct);
  BLI_rctf_resize(&rct, fabsf(matrix[0][0]), fabsf(matrix[1][1]));
  BLI_rctf_recenter(&rct, ((matrix[3][0]) / dims[0]) + 0.5f, ((matrix[3][1]) / dims[1]) + 0.5f);
  rctf rct_isect{};
  rct_isect.xmin = offset.x / dims.x;
  rct_isect.xmax = offset.x / dims.x + 1;
  rct_isect.ymin = offset.y;
  rct_isect.ymax = offset.y / dims.y + 1;
  BLI_rctf_isect(&rct_isect, &rct, &rct);
  node_input_from_rect(node, &rct, dims, offset, pixel_size);
  gizmo_node_bbox_update(crop_group);
}

static bool show_crop_gizmo(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (!node || !node->is_type("CompositorNodeCrop"_ustr)) {
    return false;
  }

  node_tree.ensure_topology_cache();
  for (bNodeSocket &input : node->inputs) {
    if (!STREQ(input.name, "Image") && input.is_directly_linked()) {
      /* Note: the Image input could be connected to a single value input, in which case the
       * gizmo has no effect. */
      return false;
    }
    if (STREQ(input.name, "Alpha Crop") && !input.is_directly_linked()) {
      PointerRNA input_rna_pointer = RNA_pointer_create_discrete(nullptr, RNA_NodeSocket, &input);
      if (RNA_boolean_get(&input_rna_pointer, "default_value")) {
        /* If Alpha Crop is not set, the image size changes depending on the input parameters,
         * so we can't usefully edit the crop in this case. */
        return true;
      }
    }
  }

  return false;
}

bool crop_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_crop_gizmo(*snode->edittree);
}

bool crop_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_crop_gizmo(*snode->edittree);
}

void crop_draw_prepare_space_node(const bContext *C, wmGizmoGroup *gzgroup)
{
  ARegion *region = CTX_wm_region(C);
  wmGizmo *gz = gzgroup->gizmos.first();

  SpaceNode *snode = CTX_wm_space_node(C);

  node_gizmo_calc_matrix_space(region, snode->zoom, {-snode->xof, -snode->yof}, gz->matrix_space);
}

static void gizmo_node_crop_foreach_rna_prop(
    wmGizmoProperty *gz_prop,
    const FunctionRef<void(PointerRNA &ptr, PropertyRNA *prop, int index)> callback)
{
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  apply_socket_callback(*node, "X"_ustr, callback);
  apply_socket_callback(*node, "Y"_ustr, callback);
  apply_socket_callback(*node, "Width"_ustr, callback);
  apply_socket_callback(*node, "Height"_ustr, callback);
}

void crop_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *crop_group = static_cast<NodeBBoxWidgetGroup *>(gzgroup->customdata);
  wmGizmo *gz = crop_group->border;

  auto [tree, node] = gizmo_active_node(*C);

  CompositorGizmoSpace space;
  if (node == nullptr ||
      !gizmo_image_space(*C, ViewportGizmoSpace::Data, GIZMO_NODE_DEFAULT_DIMS, space))
  {
    WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
    return;
  }

  crop_group->state.dims = space.dims;
  crop_group->state.offset = space.offset;

  if (CTX_wm_view3d(C) != nullptr) {
    crop_group->state.pixel_size = space.pixel_size;
  }
  else {
    /* In the node and image editors, pixel-unit values need to be scaled by the pixel size of the
     * node's input image, which is only available from the evaluation log. */
    const SpaceNode *snode = CTX_wm_space_node(C);
    if (snode == nullptr) {
      snode = bke::compositor::get_active_compositor_node_editor(*C);
    }
    if (snode != nullptr && should_sync_gizmo_state_from_log(*C, *node, *gz)) {
      const eval_log::ImageInfoLog *image_log = gizmo_input_image_log(*C, *node, "Image"_ustr);
      crop_group->state.pixel_size = image_log ? image_log->pixel_size : float2(1.0f);
    }
  }

  RNA_float_set_array(gz->ptr, "dimensions", crop_group->state.dims);
  WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, false);

  crop_group->update_data.context = const_cast<bContext *>(C);
  bNodeSocket *source_input = bke::node_find_socket(*node, SOCK_IN, "Alpha Crop"_ustr);
  crop_group->update_data.ptr = RNA_pointer_create_discrete(
      &tree->id, RNA_NodeSocket, source_input);
  crop_group->update_data.prop = RNA_struct_find_property(&crop_group->update_data.ptr, "enabled");
  BLI_assert(crop_group->update_data.prop != nullptr);

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_node_crop_prop_matrix_get;
  params.value_set_fn = gizmo_node_crop_prop_matrix_set;
  params.range_get_fn = nullptr;
  params.user_data = node;
  params.foreach_rna_prop_fn = gizmo_node_crop_foreach_rna_prop;
  WM_gizmo_target_property_def_func(gz, "matrix", &params);
}

void crop_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *crop_group = MEM_new<NodeBBoxWidgetGroup>(__func__);
  crop_group->state.pixel_size = float2(1.0f);

  crop_group->border = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  node_gizmo_set_space_scale_basis(*C, *crop_group->border, 1.0f);

  RNA_enum_set(crop_group->border->ptr,
               "transform",
               ED_GIZMO_CAGE_XFORM_FLAG_TRANSLATE | ED_GIZMO_CAGE_XFORM_FLAG_SCALE);
  RNA_enum_set(crop_group->border->ptr,
               "draw_options",
               ED_GIZMO_CAGE_DRAW_FLAG_XFORM_CENTER_HANDLE |
                   ED_GIZMO_CAGE_DRAW_FLAG_CORNER_HANDLES);

  gzgroup->customdata = crop_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeBBoxWidgetGroup *>(customdata));
  };

  gizmo_group_enable_undo(gzgroup);
}

struct NodeGlareWidgetGroup {
  wmGizmo *gizmo;

  struct {
    float2 dims;
    float2 offset;
  } state;
};

static bool show_glare_gizmo(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (!node || !node->is_type("CompositorNodeGlare"_ustr)) {
    return false;
  }

  bNodeSocket &type_socket = *bke::node_find_socket(*node, SOCK_IN, "Type"_ustr);
  node_tree.ensure_topology_cache();
  if (type_socket.is_directly_linked()) {
    return false;
  }

  if (type_socket.default_value_typed<bNodeSocketValueMenu>()->value != CMP_NODE_GLARE_SUN_BEAMS) {
    return false;
  }

  for (bNodeSocket &input : node->inputs) {
    if (STR_ELEM(input.name, "Sun Position") && input.is_directly_linked()) {
      return false;
    }
  }
  return true;
}

bool glare_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_glare_gizmo(*snode->edittree);
}

void glare_draw_prepare_space_image(const bContext *C, wmGizmoGroup *gzgroup)
{

  NodeGlareWidgetGroup *glare_group = static_cast<NodeGlareWidgetGroup *>(gzgroup->customdata);
  ARegion *region = CTX_wm_region(C);
  wmGizmo *gz = gzgroup->gizmos.first();

  SpaceImage *sima = CTX_wm_space_image(C);
  const float2 offset = float2{-sima->xof, -sima->yof} * sima->zoom;

  node_gizmo_calc_matrix_space_with_image_dims(region,
                                               sima->zoom,
                                               offset,
                                               glare_group->state.dims,
                                               glare_group->state.offset,
                                               gz->matrix_space);
}

bool glare_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_glare_gizmo(*snode->edittree);
}

bool glare_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_glare_gizmo(*tree);
}

void glare_draw_prepare_space_node(const bContext *C, wmGizmoGroup *gzgroup)
{

  NodeGlareWidgetGroup *glare_group = static_cast<NodeGlareWidgetGroup *>(gzgroup->customdata);
  ARegion *region = CTX_wm_region(C);
  wmGizmo *gz = gzgroup->gizmos.first();

  SpaceNode *snode = CTX_wm_space_node(C);

  node_gizmo_calc_matrix_space_with_image_dims(region,
                                               snode->zoom,
                                               {snode->xof, snode->yof},
                                               glare_group->state.dims,
                                               glare_group->state.offset,
                                               gz->matrix_space);
}

void glare_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeGlareWidgetGroup *glare_group = MEM_new_uninitialized<NodeGlareWidgetGroup>(__func__);

  glare_group->gizmo = WM_gizmo_new("GIZMO_GT_move_3d", gzgroup, nullptr);
  wmGizmo *gz = glare_group->gizmo;

  RNA_enum_set(gz->ptr, "draw_style", ED_GIZMO_MOVE_STYLE_CROSS_2D);

  node_gizmo_set_space_scale_basis(*C, *gz, 0.05f / 75.0f);

  gzgroup->customdata = glare_group;

  gizmo_group_enable_undo(gzgroup);
}

void glare_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeGlareWidgetGroup *glare_group = static_cast<NodeGlareWidgetGroup *>(gzgroup->customdata);
  wmGizmo *gz = glare_group->gizmo;

  auto [tree, node] = gizmo_active_node(*C);

  /* The sun position is relative to the data window. */
  CompositorGizmoSpace space;
  if (node == nullptr ||
      !gizmo_image_space(*C, ViewportGizmoSpace::DataNormalized, GIZMO_NODE_DEFAULT_DIMS, space))
  {
    WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
    return;
  }

  glare_group->state.dims = space.dims;
  glare_group->state.offset = space.offset;

  /* Need to set property here for undo. TODO: would prefer to do this in _init. */
  bNodeSocket *source_input = bke::node_find_socket(*node, SOCK_IN, "Sun Position"_ustr);
  PointerRNA socket_pointer = RNA_pointer_create_discrete(&tree->id, RNA_NodeSocket, source_input);
  WM_gizmo_target_property_def_rna(gz, "offset", &socket_pointer, "default_value", -1);

  WM_gizmo_set_flag(gz, WM_GIZMO_DRAW_MODAL, true);
}

struct NodeCornerPinWidgetGroup {
  wmGizmo *gizmos[4];

  struct {
    float2 dims;
    float2 offset;
  } state;
};

static bool show_corner_pin(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (node && node->is_type("CompositorNodeCornerPin"_ustr)) {
    return true;
  }

  return false;
}

bool corner_pin_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_corner_pin(*snode->edittree);
}

bool corner_pin_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_corner_pin(*snode->edittree);
}

bool corner_pin_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_corner_pin(*tree);
}

void corner_pin_draw_prepare_space_node(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeCornerPinWidgetGroup *cpin_group = static_cast<NodeCornerPinWidgetGroup *>(
      gzgroup->customdata);
  ARegion *region = CTX_wm_region(C);

  SpaceNode *snode = CTX_wm_space_node(C);

  float matrix_space[4][4];
  node_gizmo_calc_matrix_space_with_image_dims(region,
                                               snode->zoom,
                                               {snode->xof, snode->yof},
                                               cpin_group->state.dims,
                                               cpin_group->state.offset,
                                               matrix_space);

  for (int i = 0; i < 4; i++) {
    wmGizmo *gz = cpin_group->gizmos[i];
    copy_m4_m4(gz->matrix_space, matrix_space);
  }
}

void corner_pin_draw_prepare_space_image(const bContext *C, wmGizmoGroup *gzgroup)
{

  ARegion *region = CTX_wm_region(C);
  SpaceImage *sima = CTX_wm_space_image(C);

  NodeCornerPinWidgetGroup *cpin_group = static_cast<NodeCornerPinWidgetGroup *>(
      gzgroup->customdata);

  const float2 offset = float2{-sima->xof, -sima->yof} * sima->zoom;

  for (wmGizmo &gz : gzgroup->gizmos) {
    node_gizmo_calc_matrix_space_with_image_dims(region,
                                                 sima->zoom,
                                                 offset,
                                                 cpin_group->state.dims,
                                                 cpin_group->state.offset,
                                                 gz.matrix_space);
  }
}

void corner_pin_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeCornerPinWidgetGroup *cpin_group = MEM_new_uninitialized<NodeCornerPinWidgetGroup>(__func__);
  const wmGizmoType *gzt_move_3d = WM_gizmotype_find("GIZMO_GT_move_3d", false);

  for (int i = 0; i < 4; i++) {
    cpin_group->gizmos[i] = WM_gizmo_new_ptr(gzt_move_3d, gzgroup, nullptr);
    wmGizmo *gz = cpin_group->gizmos[i];

    RNA_enum_set(gz->ptr, "draw_style", ED_GIZMO_MOVE_STYLE_CROSS_2D);

    node_gizmo_set_space_scale_basis(*C, *gz, 0.05f / 75.0f);
  }

  gzgroup->customdata = cpin_group;

  gizmo_group_enable_undo(gzgroup);
}

void corner_pin_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeCornerPinWidgetGroup *cpin_group = static_cast<NodeCornerPinWidgetGroup *>(
      gzgroup->customdata);

  auto [tree, node] = gizmo_active_node(*C);

  /* The corner positions are relative to the data window. */
  CompositorGizmoSpace space;
  if (node == nullptr ||
      !gizmo_image_space(*C, ViewportGizmoSpace::DataNormalized, GIZMO_NODE_DEFAULT_DIMS, space))
  {
    for (int i = 0; i < 4; i++) {
      WM_gizmo_set_flag(cpin_group->gizmos[i], WM_GIZMO_HIDDEN, true);
    }
    return;
  }

  cpin_group->state.dims = space.dims;
  cpin_group->state.offset = space.offset;

  /* need to set property here for undo. TODO: would prefer to do this in _init. */
  int i = 0;
  for (bNodeSocket *sock = node->inputs.first(); sock && i < 4; sock = sock->next) {
    if (sock->type == SOCK_VECTOR) {
      wmGizmo *gz = cpin_group->gizmos[i++];

      PointerRNA sockptr = RNA_pointer_create_discrete(&tree->id, RNA_NodeSocket, sock);
      WM_gizmo_target_property_def_rna(gz, "offset", &sockptr, "default_value", -1);

      WM_gizmo_set_flag(gz, WM_GIZMO_DRAW_MODAL, true);
    }
  }
}

static void view3d_gizmo_space_sync(const bContext &C, wmGizmoGroup &gzgroup, const float2 &dims)
{
  bNode *node = gizmo_active_node(C).second;
  if (node == nullptr) {
    return;
  }

  for (wmGizmo &gz : gzgroup.gizmos) {
    if (RNA_struct_find_property(gz.ptr, "dimensions")) {
      RNA_float_set_array(gz.ptr, "dimensions", dims);
    }
    /* Gizmo types cache the values of the target properties, so those have to be re-evaluated. */
    for (wmGizmoProperty &gz_prop : gz.target_properties) {
      if (gz_prop.custom_func.user_data == node && gz_prop.type != nullptr &&
          gz.type->property_update != nullptr)
      {
        gz.type->property_update(&gz, &gz_prop);
      }
    }
  }
}

/* Draw preparation for the compositor gizmo groups of the 3D viewport. Unlike the image and node
 * editors, the compositor region changes while zooming the camera view without triggering a gizmo
 * refresh. */
static void view3d_gizmo_draw_prepare(const bContext &C,
                                      wmGizmoGroup &gzgroup,
                                      float2 &r_dims,
                                      float2 &r_offset,
                                      const ViewportGizmoSpace space)
{
  ViewportGizmoMapping mapping;
  if (!view3d_gizmo_mapping(C, space, mapping)) {
    return;
  }

  /* The cached geometry is only valid for the mapping it was computed with, so re-evaluate it once
   * the region no longer matches. */
  if (!(r_dims == mapping.dims) || !(r_offset == mapping.offset)) {
    r_dims = mapping.dims;
    r_offset = mapping.offset;
    view3d_gizmo_space_sync(C, gzgroup, r_dims);
  }

  float matrix_space[4][4];
  node_gizmo_calc_matrix_space_view3d(mapping, matrix_space);

  for (wmGizmo &gz : gzgroup.gizmos) {
    copy_m4_m4(gz.matrix_space, matrix_space);
  }
}

void bbox_draw_prepare_space_view3d(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *bbox_group = static_cast<NodeBBoxWidgetGroup *>(gzgroup->customdata);
  view3d_gizmo_draw_prepare(
      *C, *gzgroup, bbox_group->state.dims, bbox_group->state.offset, ViewportGizmoSpace::Data);
}

/* Refresh callback of the gizmos that work in output image pixels relative to the center of the
 * whole composited image. The compositor bounds are passed in when they are already known, so that
 * the draw preparation doesn't have to compute them a second time. */
using CenteredGizmoRefreshFn = void (*)(const bContext &C,
                                        wmGizmoGroup &gzgroup,
                                        const ViewportCompositorBounds *view3d_bounds);

static void transform_refresh_impl(const bContext &C,
                                   wmGizmoGroup &gzgroup,
                                   const ViewportCompositorBounds *view3d_bounds);
static void translate_refresh_impl(const bContext &C,
                                   wmGizmoGroup &gzgroup,
                                   const ViewportCompositorBounds *view3d_bounds);
static void scale_refresh_impl(const bContext &C,
                               wmGizmoGroup &gzgroup,
                               const ViewportCompositorBounds *view3d_bounds);

/* Draw preparation for the gizmos that work in output image pixels relative to the center of the
 * whole composited image, rather than to the center of its visible part. */
static void view3d_gizmo_draw_prepare_centered(const bContext &C,
                                               wmGizmoGroup &gzgroup,
                                               CenteredGizmoRefreshFn refresh_fn)
{
  ViewportCompositorBounds bounds;
  if (!view3d_compositor_bounds(C, bounds)) {
    return;
  }

  /* The state of these gizmos is derived from the evaluation log, which the viewport compositor
   * replaces on every redraw. Re-read it here, because a new evaluation changes the state - by
   * zooming the camera view for instance - without triggering a gizmo refresh. */
  NodeBBoxWidgetGroup *bbox_group = static_cast<NodeBBoxWidgetGroup *>(gzgroup.customdata);
  if (!gizmo_is_interacting(*bbox_group->border)) {
    refresh_fn(C, gzgroup, &bounds);
  }

  float matrix_space[4][4];
  unit_m4(matrix_space);
  matrix_space[3][0] = bounds.display_min.x + 0.5f * bounds.display_size.x - 0.5f;
  matrix_space[3][1] = bounds.display_min.y + 0.5f * bounds.display_size.y - 0.5f;

  for (wmGizmo &gz : gzgroup.gizmos) {
    copy_m4_m4(gz.matrix_space, matrix_space);
  }
}

void mask_draw_prepare_space_view3d(const bContext *C, wmGizmoGroup *gzgroup)
{
  view3d_gizmo_draw_prepare_centered(*C, *gzgroup, box_mask_refresh_impl);
}

void glare_draw_prepare_space_view3d(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeGlareWidgetGroup *glare_group = static_cast<NodeGlareWidgetGroup *>(gzgroup->customdata);
  view3d_gizmo_draw_prepare(*C,
                            *gzgroup,
                            glare_group->state.dims,
                            glare_group->state.offset,
                            ViewportGizmoSpace::DataNormalized);
}

void corner_pin_draw_prepare_space_view3d(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeCornerPinWidgetGroup *cpin_group = static_cast<NodeCornerPinWidgetGroup *>(
      gzgroup->customdata);
  view3d_gizmo_draw_prepare(*C,
                            *gzgroup,
                            cpin_group->state.dims,
                            cpin_group->state.offset,
                            ViewportGizmoSpace::DataNormalized);
}

void transform_draw_prepare_space_view3d(const bContext *C, wmGizmoGroup *gzgroup)
{
  view3d_gizmo_draw_prepare_centered(*C, *gzgroup, transform_refresh_impl);
}

void translate_draw_prepare_space_view3d(const bContext *C, wmGizmoGroup *gzgroup)
{
  view3d_gizmo_draw_prepare_centered(*C, *gzgroup, translate_refresh_impl);
}

void scale_draw_prepare_space_view3d(const bContext *C, wmGizmoGroup *gzgroup)
{
  view3d_gizmo_draw_prepare_centered(*C, *gzgroup, scale_refresh_impl);
}

static bool show_ellipse_mask_gizmo(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (node && node->is_type("CompositorNodeEllipseMask"_ustr)) {
    node_tree.ensure_topology_cache();
    for (bNodeSocket &input : node->inputs) {
      if (STR_ELEM(input.name, "Position", "Size", "Rotation") && input.is_directly_linked()) {
        return false;
      }
    }
    return true;
  }

  return false;
}

bool ellipse_mask_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_ellipse_mask_gizmo(*snode->edittree);
}

bool ellipse_mask_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_ellipse_mask_gizmo(*snode->edittree);
}

bool ellipse_mask_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_ellipse_mask_gizmo(*tree);
}

void ellipse_mask_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *mask_group = MEM_new<NodeBBoxWidgetGroup>(__func__);
  mask_group->border = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  node_gizmo_set_space_scale_basis(*C, *mask_group->border, 1.0f);

  RNA_enum_set(mask_group->border->ptr,
               "transform",
               ED_GIZMO_CAGE_XFORM_FLAG_TRANSLATE | ED_GIZMO_CAGE_XFORM_FLAG_ROTATE |
                   ED_GIZMO_CAGE_XFORM_FLAG_SCALE);
  RNA_enum_set(mask_group->border->ptr, "draw_style", ED_GIZMO_CAGE2D_STYLE_CIRCLE);
  RNA_enum_set(mask_group->border->ptr,
               "draw_options",
               ED_GIZMO_CAGE_DRAW_FLAG_XFORM_CENTER_HANDLE |
                   ED_GIZMO_CAGE_DRAW_FLAG_CORNER_HANDLES);

  gzgroup->customdata = mask_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeBBoxWidgetGroup *>(customdata));
  };

  gizmo_group_enable_undo(gzgroup);
}

static void gizmo_node_split_foreach_rna_prop(
    wmGizmoProperty *gz_prop,
    const FunctionRef<void(PointerRNA &ptr, PropertyRNA *prop, int index)> callback)
{
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  apply_socket_callback(*node, "Position"_ustr, callback, -1);
  apply_socket_callback(*node, "Rotation"_ustr, callback);
}

static void gizmo_node_split_prop_matrix_get(const wmGizmo *gz,
                                             wmGizmoProperty *gz_prop,
                                             void *value_p)
{
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *split_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const bNode *node = static_cast<const bNode *>(gz_prop->custom_func.user_data);
  split_gizmo_calc_matrix(*node,
                          split_group->state.dims,
                          split_group->state.offset,
                          reinterpret_cast<float (*)[4]>(value_p));
}

static void gizmo_node_split_prop_matrix_set(const wmGizmo *gz,
                                             wmGizmoProperty *gz_prop,
                                             const void *value_p)
{
  const float (*matrix)[4] = reinterpret_cast<const float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *split_group = reinterpret_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 dims = split_group->state.dims;
  const float2 offset = split_group->state.offset;
  bNode *node = reinterpret_cast<bNode *>(gz_prop->custom_func.user_data);

  bNodeSocket *position_input = bke::node_find_socket(*node, SOCK_IN, "Position"_ustr);
  bNodeSocket *rotation_input = bke::node_find_socket(*node, SOCK_IN, "Rotation"_ustr);

  float pos_x = (matrix[3][0] - offset.x) + dims.x * 0.5;
  float pos_y = (matrix[3][1] - offset.y) + dims.y * 0.5;

  /* Prevent dragging the gizmo outside the image. */
  pos_x = math::clamp(pos_x, 0.0f, dims.x);
  pos_y = math::clamp(pos_y, 0.0f, dims.y);

  position_input->default_value_typed<bNodeSocketValueVector>()->value[0] = pos_x / dims.x;
  position_input->default_value_typed<bNodeSocketValueVector>()->value[1] = pos_y / dims.y;

  float3 eul;
  mat4_to_eul(eul, matrix);

  rotation_input->default_value_typed<bNodeSocketValueFloat>()->value = eul[2];

  gizmo_node_bbox_update(split_group);
}

static bool show_split(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (node && node->is_type("CompositorNodeSplit"_ustr)) {
    node_tree.ensure_topology_cache();
    for (bNodeSocket &input : node->inputs) {
      if (STR_ELEM(input.name, "Position", "Rotation") && input.is_directly_linked()) {
        return false;
      }
    }
    return true;
  }

  return false;
}

void split_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *split_group = reinterpret_cast<NodeBBoxWidgetGroup *>(gzgroup->customdata);
  wmGizmo *gz = split_group->border;

  auto [tree, node] = gizmo_active_node(*C);

  /* Larger fallback size otherwise the gizmo would be partially hidden. */
  CompositorGizmoSpace space;
  if (node == nullptr ||
      !gizmo_image_space(*C, ViewportGizmoSpace::Data, float2{1000.0f, 1000.0f}, space))
  {
    WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
    return;
  }

  split_group->state.dims = space.dims;
  split_group->state.offset = space.offset;

  RNA_float_set_array(gz->ptr, "dimensions", split_group->state.dims);
  WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, false);

  split_group->update_data.context = const_cast<bContext *>(C);
  bNodeSocket *source_input = bke::node_find_socket(*node, SOCK_IN, "Position"_ustr);
  split_group->update_data.ptr = RNA_pointer_create_discrete(
      &tree->id, RNA_NodeSocket, source_input);
  split_group->update_data.prop = RNA_struct_find_property(&split_group->update_data.ptr,
                                                           "enabled");

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_node_split_prop_matrix_get;
  params.value_set_fn = gizmo_node_split_prop_matrix_set;
  params.range_get_fn = nullptr;
  params.user_data = node;
  params.foreach_rna_prop_fn = gizmo_node_split_foreach_rna_prop;
  WM_gizmo_target_property_def_func(gz, "matrix", &params);
}

bool split_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_split(*snode->edittree);
}

bool split_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_split(*snode->edittree);
}

bool split_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_split(*tree);
}

void split_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *split_group = MEM_new<NodeBBoxWidgetGroup>(__func__);
  split_group->border = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  RNA_enum_set(split_group->border->ptr,
               "transform",
               ED_GIZMO_CAGE_XFORM_FLAG_TRANSLATE | ED_GIZMO_CAGE_XFORM_FLAG_ROTATE);
  RNA_enum_set(split_group->border->ptr, "draw_options", ED_GIZMO_CAGE_DRAW_FLAG_NOP);

  /* The 3D viewport group is screen-space scaled (#WM_GIZMOGROUPTYPE_SCALE), which does not apply
   * the gizmo size preference that the image and node editors use. Compensate here so the handles
   * keep the same screen size in every space. */
  if (CTX_wm_view3d(C) != nullptr) {
    split_group->border->scale_basis = U.gizmo_size;
  }

  gzgroup->customdata = split_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeBBoxWidgetGroup *>(customdata));
  };

  gizmo_group_enable_undo(gzgroup);
}

struct NodeTransformWidgetGroup {
  wmGizmo *gizmo;

  struct {
    float2 offset;
  } state;
};

static void gizmo_node_backdrop_prop_matrix_get(const wmGizmo *gz,
                                                wmGizmoProperty *gz_prop,
                                                void *value_p)
{
  float (*matrix)[4] = static_cast<float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  const SpaceNode *snode = static_cast<const SpaceNode *>(gz_prop->custom_func.user_data);
  NodeTransformWidgetGroup *transform_group = static_cast<NodeTransformWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 offset = transform_group->state.offset;
  matrix[0][0] = snode->zoom;
  matrix[1][1] = snode->zoom;
  matrix[3][0] = snode->xof + (offset.x - 0.5f) * snode->zoom;
  matrix[3][1] = snode->yof + (offset.y - 0.5f) * snode->zoom;
}

static void gizmo_node_backdrop_prop_matrix_set(const wmGizmo *gz,
                                                wmGizmoProperty *gz_prop,
                                                const void *value_p)
{
  const float (*matrix)[4] = static_cast<const float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeTransformWidgetGroup *transform_group = static_cast<NodeTransformWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 offset = transform_group->state.offset;
  SpaceNode *snode = static_cast<SpaceNode *>(gz_prop->custom_func.user_data);
  snode->zoom = matrix[0][0];
  snode->xof = matrix[3][0] - (offset.x - 0.5f) * snode->zoom;
  snode->yof = matrix[3][1] - (offset.y - 0.5f) * snode->zoom;
}

bool viewer_poll(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  bNode *node = bke::node_get_active(*snode->edittree);

  if (node && node->is_type("CompositorNodeViewer"_ustr)) {
    return true;
  }

  return false;
}

void viewer_setup(const bContext * /*C*/, wmGizmoGroup *gzgroup)
{
  /* The backdrop transform only changes the editor view, so it does not create undo steps. */
  NodeTransformWidgetGroup *transform_group = MEM_new<NodeTransformWidgetGroup>(__func__);

  transform_group->gizmo = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  RNA_enum_set(transform_group->gizmo->ptr,
               "transform",
               ED_GIZMO_CAGE_XFORM_FLAG_TRANSLATE | ED_GIZMO_CAGE_XFORM_FLAG_SCALE_UNIFORM);
  RNA_enum_set(transform_group->gizmo->ptr,
               "draw_options",
               ED_GIZMO_CAGE_DRAW_FLAG_XFORM_CENTER_HANDLE |
                   ED_GIZMO_CAGE_DRAW_FLAG_CORNER_HANDLES);

  gzgroup->customdata = transform_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeTransformWidgetGroup *>(customdata));
  };
}

void viewer_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  Main *bmain = CTX_data_main(C);
  NodeTransformWidgetGroup *transform_group = static_cast<NodeTransformWidgetGroup *>(
      gzgroup->customdata);
  wmGizmo *cage = transform_group->gizmo;
  const ARegion *region = CTX_wm_region(C);
  /* center is always at the origin */
  const float origin[3] = {float(region->winx / 2), float(region->winy / 2), 0.0f};

  void *lock;
  Image *ima = BKE_image_ensure_viewer(bmain, IMA_TYPE_COMPOSITE, "Viewer Node");
  ImBuf *ibuf = BKE_image_acquire_ibuf(ima, nullptr, &lock);

  if (ibuf == nullptr) [[unlikely]] {
    WM_gizmo_set_flag(cage, WM_GIZMO_HIDDEN, true);
    BKE_image_release_ibuf(ima, ibuf, lock);
    return;
  }

  transform_group->state.offset = flag_is_set(ibuf->flags, ImBufFlags::HasDisplayWindow) ?
                                      float2(ibuf->display_offset) :
                                      float2(0.0f);
  const float2 dims = node_gizmo_safe_calc_dims(ibuf, GIZMO_NODE_DEFAULT_DIMS);

  RNA_float_set_array(cage->ptr, "dimensions", dims);
  WM_gizmo_set_matrix_location(cage, origin);
  WM_gizmo_set_flag(cage, WM_GIZMO_HIDDEN, false);

  /* Need to set property here for undo. TODO: would prefer to do this in _init. */
  SpaceNode *snode = CTX_wm_space_node(C);
#if 0
  PointerRNA nodeptr = RNA_pointer_create_discrete(snode->id, RNA_SpaceNodeEditor, snode);
  WM_gizmo_target_property_def_rna(cage, "offset", &nodeptr, "backdrop_offset", -1);
  WM_gizmo_target_property_def_rna(cage, "scale", &nodeptr, "backdrop_zoom", -1);
#endif

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_node_backdrop_prop_matrix_get;
  params.value_set_fn = gizmo_node_backdrop_prop_matrix_set;
  params.range_get_fn = nullptr;
  params.user_data = snode;
  WM_gizmo_target_property_def_func(cage, "matrix", &params);

  BKE_image_release_ibuf(ima, ibuf, lock);
}

static void gizmo_node_translate_prop_offset_get(const wmGizmo *gz,
                                                 wmGizmoProperty *gz_prop,
                                                 void *value_p)
{
  float *gz_offset = static_cast<float(*)>(value_p);
  BLI_assert(gz_prop->type->array_length == 3);
  NodeBBoxWidgetGroup *translate_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 offset = translate_group->state.offset;
  const float2 pixel_size = translate_group->state.pixel_size;
  const bNode *node = static_cast<const bNode *>(gz_prop->custom_func.user_data);

  const bNodeSocket *x_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  const float x = x_input->default_value_typed<bNodeSocketValueFloat>()->value;

  const bNodeSocket *y_input = bke::node_find_socket(*node, SOCK_IN, "Y"_ustr);
  const float y = y_input->default_value_typed<bNodeSocketValueFloat>()->value;

  gz_offset[0] = x * pixel_size.x + offset.x;
  gz_offset[1] = y * pixel_size.y + offset.y;
  gz_offset[2] = 0.0f;
}

static void gizmo_node_translate_prop_offset_set(const wmGizmo *gz,
                                                 wmGizmoProperty *gz_prop,
                                                 const void *value_p)
{
  const float *gz_offset = static_cast<const float(*)>(value_p);
  BLI_assert(gz_prop->type->array_length == 3);
  NodeBBoxWidgetGroup *translate_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 offset = translate_group->state.offset;
  const float2 pixel_size = translate_group->state.pixel_size;
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  bNodeSocket *x_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  bNodeSocket *y_input = bke::node_find_socket(*node, SOCK_IN, "Y"_ustr);

  x_input->default_value_typed<bNodeSocketValueFloat>()->value = (gz_offset[0] - offset.x) /
                                                                 pixel_size.x;
  y_input->default_value_typed<bNodeSocketValueFloat>()->value = (gz_offset[1] - offset.y) /
                                                                 pixel_size.y;

  gizmo_node_bbox_update(translate_group);
}

void translate_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *translate_group = MEM_new<NodeBBoxWidgetGroup>(__func__);

  translate_group->state.dims = GIZMO_NODE_DEFAULT_DIMS;
  translate_group->state.offset = float2(0.0f);
  translate_group->state.pixel_size = float2(1.0f);

  translate_group->border = WM_gizmo_new("GIZMO_GT_move_3d", gzgroup, nullptr);

  /* The 3D viewport group is screen-space scaled (#WM_GIZMOGROUPTYPE_SCALE), which does not apply
   * the gizmo size preference that the image and node editors use. Compensate here so the gizmo
   * keeps the same screen size in every space. */
  node_gizmo_set_space_scale_basis(*C, *translate_group->border, 1.0f);

  RNA_enum_set(translate_group->border->ptr, "draw_style", ED_GIZMO_MOVE_STYLE_CROSS_2D);

  gzgroup->customdata = translate_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeBBoxWidgetGroup *>(customdata));
  };

  gizmo_group_enable_undo(gzgroup);
}

static float2 translate_gizmo_input_offset(const bContext &C,
                                           const bNode &node,
                                           const UString socket_name)
{
  const eval_log::ImageInfoLog *image_log = gizmo_input_image_log(C, node, socket_name);
  if (!image_log) {
    return float2(0.0f);
  }

  /* Logging considers data and display size. */
  return image_log->transformation.location();
}

static void gizmo_node_translate_foreach_rna_prop(
    wmGizmoProperty *gz_prop,
    const FunctionRef<void(PointerRNA &ptr, PropertyRNA *prop, int index)> callback)
{
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  apply_socket_callback(*node, "X"_ustr, callback);
  apply_socket_callback(*node, "Y"_ustr, callback);
}

void translate_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  translate_refresh_impl(*C, *gzgroup, nullptr);
}

static void translate_refresh_impl(const bContext &C,
                                   wmGizmoGroup &gzgroup,
                                   const ViewportCompositorBounds *view3d_bounds)
{
  NodeBBoxWidgetGroup *translate_group = static_cast<NodeBBoxWidgetGroup *>(gzgroup.customdata);
  wmGizmo *gz = translate_group->border;

  auto [tree, node] = gizmo_active_node(C);
  if (node == nullptr) {
    WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
    return;
  }

  if (CTX_wm_view3d(&C) != nullptr) {
    ViewportCompositorBounds owned_bounds;
    if (view3d_bounds == nullptr) {
      if (!view3d_compositor_bounds(C, owned_bounds)) {
        WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
        return;
      }
      view3d_bounds = &owned_bounds;
    }
    translate_group->state.dims = float2(view3d_bounds->data_size);
  }
  else {
    Main *bmain = CTX_data_main(&C);
    void *lock;
    Image *ima = BKE_image_ensure_viewer(bmain, IMA_TYPE_COMPOSITE, "Viewer Node");
    ImBuf *ibuf = BKE_image_acquire_ibuf(ima, nullptr, &lock);

    if (ibuf == nullptr) [[unlikely]] {
      WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
      BKE_image_release_ibuf(ima, ibuf, lock);
      return;
    }
    translate_group->state.dims = node_gizmo_safe_calc_dims(ibuf, GIZMO_NODE_DEFAULT_DIMS);
    BKE_image_release_ibuf(ima, ibuf, lock);
  }

  WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, false);

  if (should_sync_gizmo_state_from_log(C, *node, *gz)) {
    translate_group->state.offset = translate_gizmo_input_offset(C, *node, "Image"_ustr);
    const eval_log::ImageInfoLog *image_log = gizmo_input_image_log(C, *node, "Image"_ustr);
    translate_group->state.pixel_size = image_log ? image_log->pixel_size : float2(1.0f);
  }

  translate_group->update_data.context = const_cast<bContext *>(&C);
  bNodeSocket *source_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  translate_group->update_data.ptr = RNA_pointer_create_discrete(
      &tree->id, RNA_NodeSocket, source_input);
  translate_group->update_data.prop = RNA_struct_find_property(&translate_group->update_data.ptr,
                                                               "enabled");
  BLI_assert(translate_group->update_data.prop != nullptr);

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_node_translate_prop_offset_get;
  params.value_set_fn = gizmo_node_translate_prop_offset_set;
  params.range_get_fn = nullptr;
  params.user_data = node;
  params.foreach_rna_prop_fn = gizmo_node_translate_foreach_rna_prop;
  WM_gizmo_target_property_def_func(gz, "offset", &params);

  WM_gizmo_set_flag(gz, WM_GIZMO_DRAW_MODAL, true);
}

static bool show_translate_gizmo(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (!node || !node->is_type("CompositorNodeTranslate"_ustr)) {
    return false;
  }

  node_tree.ensure_topology_cache();
  for (bNodeSocket &input : node->inputs) {
    if (STR_ELEM(input.name, "X", "Y") && input.is_directly_linked()) {
      return false;
    }
  }
  return true;
}

bool translate_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_translate_gizmo(*snode->edittree);
}

bool translate_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_translate_gizmo(*snode->edittree);
}

bool translate_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_translate_gizmo(*tree);
}

static bool show_transform_gizmo(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (!node || !node->is_type("CompositorNodeTransform"_ustr)) {
    return false;
  }

  node_tree.ensure_topology_cache();
  for (bNodeSocket &input : node->inputs) {
    if (STR_ELEM(input.identifier, "X", "Y", "Angle", "Scale") && input.is_directly_linked()) {
      return false;
    }
  }
  return true;
}

bool transform_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_transform_gizmo(*snode->edittree);
}

bool transform_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_transform_gizmo(*snode->edittree);
}

bool transform_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_transform_gizmo(*tree);
}

void transform_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *transform_group = MEM_new<NodeBBoxWidgetGroup>(__func__);

  transform_group->state.dims = GIZMO_NODE_DEFAULT_DIMS;
  transform_group->state.offset = float2(0.0f);
  transform_group->state.pixel_size = float2(1.0f);

  transform_group->border = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  node_gizmo_set_space_scale_basis(*C, *transform_group->border, 1.0f);

  RNA_enum_set(transform_group->border->ptr,
               "transform",
               ED_GIZMO_CAGE_XFORM_FLAG_TRANSLATE | ED_GIZMO_CAGE_XFORM_FLAG_ROTATE |
                   ED_GIZMO_CAGE_XFORM_FLAG_SCALE_UNIFORM);

  RNA_enum_set(transform_group->border->ptr,
               "draw_options",
               ED_GIZMO_CAGE_DRAW_FLAG_XFORM_CENTER_HANDLE |
                   ED_GIZMO_CAGE_DRAW_FLAG_CORNER_HANDLES);

  gzgroup->customdata = transform_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeBBoxWidgetGroup *>(customdata));
  };

  gizmo_group_enable_undo(gzgroup);
}

static float2 node_gizmo_transformed_offset(const float2 &offset,
                                            const float2 &scale,
                                            const float rotation)
{
  const float2 scaled_offset = offset * scale;
  float2 transformed_offset;
  /* The nodes transform the input image around the origin of the compositing space, so the
   * location of the input image is transformed as well. */
  rotate_v2_v2fl(transformed_offset, scaled_offset, rotation);
  return transformed_offset;
}

static void gizmo_node_transform_prop_matrix_get(const wmGizmo *gz,
                                                 wmGizmoProperty *gz_prop,
                                                 void *value_p)
{
  float (*matrix)[4] = static_cast<float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *mask_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  // const float2 dims = mask_group->state.dims;
  const float2 offset = mask_group->state.offset;
  const float2 pixel_size = mask_group->state.pixel_size;
  const bNode *node = static_cast<const bNode *>(gz_prop->custom_func.user_data);

  float loc[3], rot[3][3], size[3];
  mat4_to_loc_rot_size(loc, rot, size, matrix);

  const bNodeSocket *rotation_input = bke::node_find_socket(*node, SOCK_IN, "Angle"_ustr);
  const float rotation = rotation_input->default_value_typed<bNodeSocketValueFloat>()->value;
  axis_angle_to_mat3_single(rot, 'Z', rotation);

  const bNodeSocket *scale_input = bke::node_find_socket(*node, SOCK_IN, "Scale"_ustr);
  const float scale = scale_input->default_value_typed<bNodeSocketValueFloat>()->value;
  size[0] = scale;
  size[1] = scale;
  size[2] = 1.0f;

  const bNodeSocket *x_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  const float x = x_input->default_value_typed<bNodeSocketValueFloat>()->value * pixel_size.x;

  const bNodeSocket *y_input = bke::node_find_socket(*node, SOCK_IN, "Y"_ustr);
  const float y = y_input->default_value_typed<bNodeSocketValueFloat>()->value * pixel_size.y;

  const float2 transformed_offset = node_gizmo_transformed_offset(offset, float2(scale), rotation);
  loc[0] = x + transformed_offset.x;
  loc[1] = y + transformed_offset.y;
  loc[2] = 0.0f;

  loc_rot_size_to_mat4(matrix, loc, rot, size);
}

static void gizmo_node_transform_prop_matrix_set(const wmGizmo *gz,
                                                 wmGizmoProperty *gz_prop,
                                                 const void *value_p)
{
  const float (*matrix)[4] = static_cast<const float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *transform_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 offset = transform_group->state.offset;
  const float2 pixel_size = transform_group->state.pixel_size;
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  bNodeSocket *x_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  bNodeSocket *y_input = bke::node_find_socket(*node, SOCK_IN, "Y"_ustr);
  bNodeSocket *scale_input = bke::node_find_socket(*node, SOCK_IN, "Scale"_ustr);
  bNodeSocket *rotation_input = bke::node_find_socket(*node, SOCK_IN, "Angle"_ustr);

  float loc[3];
  float rot[3][3];
  float size[3];
  mat4_to_loc_rot_size(loc, rot, size, matrix);

  float eul[3];

  /* Rotation can't be extracted from matrix when the gizmo width or height is zero. */
  bNodeSocketValueFloat *rotation = rotation_input->default_value_typed<bNodeSocketValueFloat>();
  if (size[0] != 0 and size[1] != 0) {
    /* Take angle closest to the current angle. */
    const float oldrot[3] = {0.0f, 0.0f, rotation->value};
    mat4_to_compatible_eulO(eul, oldrot, EULER_ORDER_XYZ, matrix);
    rotation->value = eul[2];
  }

  const float scale = size[0];
  scale_input->default_value_typed<bNodeSocketValueFloat>()->value = scale;

  const float2 transformed_offset = node_gizmo_transformed_offset(
      offset, float2(scale), rotation->value);
  x_input->default_value_typed<bNodeSocketValueFloat>()->value = (loc[0] - transformed_offset.x) /
                                                                 pixel_size.x;
  y_input->default_value_typed<bNodeSocketValueFloat>()->value = (loc[1] - transformed_offset.y) /
                                                                 pixel_size.y;

  gizmo_node_bbox_update(transform_group);
}

static float2 gizmo_input_dims_from_log(const bContext &C,
                                        const bNode &node,
                                        const UString socket_name,
                                        const float2 &fallback)
{
  const eval_log::ImageInfoLog *image_log = gizmo_input_image_log(C, node, socket_name);
  if (!image_log) {
    return fallback;
  }

  /* The logged size does not have the image transformation applied. */
  const float3x3 &transformation = image_log->transformation;
  const float2 scale = float2(math::length(transformation.x_axis()),
                              math::length(transformation.y_axis()));

  /* Gizmo coordinates are in display pixels, so the size is the whole image, not the visible data
   * window. The two only differ when the image does not fit in the region, e.g. when zoomed in. */
  return float2(image_log->display_size) * scale;
}

static void gizmo_node_transform_foreach_rna_prop(
    wmGizmoProperty *gz_prop,
    const FunctionRef<void(PointerRNA &ptr, PropertyRNA *prop, int index)> callback)
{
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  apply_socket_callback(*node, "X"_ustr, callback);
  apply_socket_callback(*node, "Y"_ustr, callback);
  apply_socket_callback(*node, "Angle"_ustr, callback);
  apply_socket_callback(*node, "Scale"_ustr, callback);
}

void transform_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  transform_refresh_impl(*C, *gzgroup, nullptr);
}

static void transform_refresh_impl(const bContext &C,
                                   wmGizmoGroup &gzgroup,
                                   const ViewportCompositorBounds *view3d_bounds)
{
  NodeBBoxWidgetGroup *transform_group = static_cast<NodeBBoxWidgetGroup *>(gzgroup.customdata);
  wmGizmo *gz = transform_group->border;

  auto [tree, node] = gizmo_active_node(C);
  if (node == nullptr) {
    WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
    return;
  }

  /* Fallback for the size of the node's input image, used while the evaluation log doesn't know
   * it yet. The image being composited is closer to the actual size than an arbitrary default. */
  float2 fallback_dims = GIZMO_NODE_DEFAULT_DIMS;
  if (CTX_wm_view3d(&C) != nullptr) {
    ViewportCompositorBounds owned_bounds;
    if (view3d_bounds == nullptr) {
      if (!view3d_compositor_bounds(C, owned_bounds)) {
        WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
        return;
      }
      view3d_bounds = &owned_bounds;
    }
    fallback_dims = float2(view3d_bounds->data_size);
  }
  else {
    Main *bmain = CTX_data_main(&C);
    void *lock;
    Image *ima = BKE_image_ensure_viewer(bmain, IMA_TYPE_COMPOSITE, "Render Result");
    ImBuf *ibuf = BKE_image_acquire_ibuf(ima, nullptr, &lock);

    if (ibuf == nullptr) [[unlikely]] {
      WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
      BKE_image_release_ibuf(ima, ibuf, lock);
      return;
    }
    fallback_dims = node_gizmo_safe_calc_dims(ibuf, GIZMO_NODE_DEFAULT_DIMS);
    BKE_image_release_ibuf(ima, ibuf, lock);
  }

  WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, false);

  if (should_sync_gizmo_state_from_log(C, *node, *gz)) {
    transform_group->state.offset = translate_gizmo_input_offset(C, *node, "Image"_ustr);
    transform_group->state.dims = gizmo_input_dims_from_log(C, *node, "Image"_ustr, fallback_dims);
    const eval_log::ImageInfoLog *image_log = gizmo_input_image_log(C, *node, "Image"_ustr);
    transform_group->state.pixel_size = image_log ? image_log->pixel_size : float2(1.0f);
  }
  RNA_float_set_array(gz->ptr, "dimensions", transform_group->state.dims);

  transform_group->update_data.context = const_cast<bContext *>(&C);
  bNodeSocket *source_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  transform_group->update_data.ptr = RNA_pointer_create_discrete(
      &tree->id, RNA_NodeSocket, source_input);
  transform_group->update_data.prop = RNA_struct_find_property(&transform_group->update_data.ptr,
                                                               "enabled");
  BLI_assert(transform_group->update_data.prop != nullptr);

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_node_transform_prop_matrix_get;
  params.value_set_fn = gizmo_node_transform_prop_matrix_set;
  params.range_get_fn = nullptr;
  params.user_data = node;
  params.foreach_rna_prop_fn = gizmo_node_transform_foreach_rna_prop;
  WM_gizmo_target_property_def_func(gz, "matrix", &params);
}

static bool node_scale_is_absolute(const bNode &node)
{
  const bNodeSocket *type_input = bke::node_find_socket(node, SOCK_IN, "Type"_ustr);
  return type_input->default_value_typed<bNodeSocketValueMenu>()->value == CMP_NODE_SCALE_ABSOLUTE;
}

static float2 node_scale_gizmo_scale_get(const bNode &node, const float2 &dims)
{
  const bNodeSocket *x_input = bke::node_find_socket(node, SOCK_IN, "X"_ustr);
  const bNodeSocket *y_input = bke::node_find_socket(node, SOCK_IN, "Y"_ustr);
  const float2 value = float2(x_input->default_value_typed<bNodeSocketValueFloat>()->value,
                              y_input->default_value_typed<bNodeSocketValueFloat>()->value);

  return node_scale_is_absolute(node) ? value / dims : value;
}

static void node_scale_gizmo_scale_set(bNode &node, const float2 &dims, const float2 &scale)
{
  bNodeSocket *x_input = bke::node_find_socket(node, SOCK_IN, "X"_ustr);
  bNodeSocket *y_input = bke::node_find_socket(node, SOCK_IN, "Y"_ustr);

  const float2 value = node_scale_is_absolute(node) ? scale * dims : scale;

  x_input->default_value_typed<bNodeSocketValueFloat>()->value = value.x;
  y_input->default_value_typed<bNodeSocketValueFloat>()->value = value.y;
}

static void gizmo_node_scale_prop_matrix_get(const wmGizmo *gz,
                                             wmGizmoProperty *gz_prop,
                                             void *value_p)
{
  float (*matrix)[4] = static_cast<float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  const NodeBBoxWidgetGroup *scale_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 dims = scale_group->state.dims;
  const float2 offset = scale_group->state.offset;
  const bNode *node = static_cast<const bNode *>(gz_prop->custom_func.user_data);

  const float2 scale = node_scale_gizmo_scale_get(*node, dims);

  float rot[3][3];
  unit_m3(rot);

  const float2 location = node_gizmo_transformed_offset(offset, scale, 0.0f);
  loc_rot_size_to_mat4(
      matrix, float3{location.x, location.y, 0.0f}, rot, float3{scale.x, scale.y, 1.0f});
}

static void gizmo_node_scale_prop_matrix_set(const wmGizmo *gz,
                                             wmGizmoProperty *gz_prop,
                                             const void *value_p)
{
  const float (*matrix)[4] = static_cast<const float (*)[4]>(value_p);
  BLI_assert(gz_prop->type->array_length == 16);
  NodeBBoxWidgetGroup *scale_group = static_cast<NodeBBoxWidgetGroup *>(
      gz->parent_gzgroup->customdata);
  const float2 dims = scale_group->state.dims;
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  float loc[3], rot[3][3], size[3];
  mat4_to_loc_rot_size(loc, rot, size, matrix);

  node_scale_gizmo_scale_set(*node, dims, float2(size[0], size[1]));

  gizmo_node_bbox_update(scale_group);
}

static void gizmo_node_scale_foreach_rna_prop(
    wmGizmoProperty *gz_prop,
    const FunctionRef<void(PointerRNA &ptr, PropertyRNA *prop, int index)> callback)
{
  bNode *node = static_cast<bNode *>(gz_prop->custom_func.user_data);

  apply_socket_callback(*node, "X"_ustr, callback);
  apply_socket_callback(*node, "Y"_ustr, callback);
}

void scale_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  scale_refresh_impl(*C, *gzgroup, nullptr);
}

static void scale_refresh_impl(const bContext &C,
                               wmGizmoGroup &gzgroup,
                               const ViewportCompositorBounds *view3d_bounds)
{
  NodeBBoxWidgetGroup *scale_group = static_cast<NodeBBoxWidgetGroup *>(gzgroup.customdata);
  wmGizmo *gz = scale_group->border;

  auto [tree, node] = gizmo_active_node(C);
  if (node == nullptr) {
    WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
    return;
  }

  /* Fallback for the size of the node's input image, used while the evaluation log doesn't know
   * it yet. The image being composited is closer to the actual size than an arbitrary default. */
  float2 fallback_dims = GIZMO_NODE_DEFAULT_DIMS;
  if (CTX_wm_view3d(&C) != nullptr) {
    ViewportCompositorBounds owned_bounds;
    if (view3d_bounds == nullptr) {
      if (!view3d_compositor_bounds(C, owned_bounds)) {
        WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
        return;
      }
      view3d_bounds = &owned_bounds;
    }
    fallback_dims = float2(view3d_bounds->data_size);
  }
  else {
    Main *bmain = CTX_data_main(&C);
    void *lock;
    Image *ima = BKE_image_ensure_viewer(bmain, IMA_TYPE_COMPOSITE, "Render Result");
    ImBuf *ibuf = BKE_image_acquire_ibuf(ima, nullptr, &lock);

    if (ibuf == nullptr) [[unlikely]] {
      WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
      BKE_image_release_ibuf(ima, ibuf, lock);
      return;
    }
    fallback_dims = node_gizmo_safe_calc_dims(ibuf, GIZMO_NODE_DEFAULT_DIMS);
    BKE_image_release_ibuf(ima, ibuf, lock);
  }

  WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, false);

  if (should_sync_gizmo_state_from_log(C, *node, *gz)) {
    scale_group->state.offset = translate_gizmo_input_offset(C, *node, "Image"_ustr);
    scale_group->state.dims = gizmo_input_dims_from_log(C, *node, "Image"_ustr, fallback_dims);
  }
  RNA_float_set_array(gz->ptr, "dimensions", scale_group->state.dims);

  scale_group->update_data.context = const_cast<bContext *>(&C);
  bNodeSocket *source_input = bke::node_find_socket(*node, SOCK_IN, "X"_ustr);
  scale_group->update_data.ptr = RNA_pointer_create_discrete(
      &tree->id, RNA_NodeSocket, source_input);
  scale_group->update_data.prop = RNA_struct_find_property(&scale_group->update_data.ptr,
                                                           "enabled");
  BLI_assert(scale_group->update_data.prop != nullptr);

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_node_scale_prop_matrix_get;
  params.value_set_fn = gizmo_node_scale_prop_matrix_set;
  params.range_get_fn = nullptr;
  params.user_data = node;
  params.foreach_rna_prop_fn = gizmo_node_scale_foreach_rna_prop;
  WM_gizmo_target_property_def_func(gz, "matrix", &params);
}

void scale_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  NodeBBoxWidgetGroup *scale_group = MEM_new<NodeBBoxWidgetGroup>(__func__);

  scale_group->state.dims = GIZMO_NODE_DEFAULT_DIMS;
  scale_group->state.offset = float2(0.0f);

  scale_group->border = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  /* The 3D viewport group is screen-space scaled (#WM_GIZMOGROUPTYPE_SCALE), which does not apply
   * the gizmo size preference that the image and node editors use. Compensate here so the handles
   * keep the same screen size in every space. */
  node_gizmo_set_space_scale_basis(*C, *scale_group->border, 1.0f);

  RNA_enum_set(scale_group->border->ptr, "transform", ED_GIZMO_CAGE_XFORM_FLAG_SCALE);
  RNA_enum_set(scale_group->border->ptr, "draw_options", ED_GIZMO_CAGE_DRAW_FLAG_CORNER_HANDLES);

  gzgroup->customdata = scale_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<NodeBBoxWidgetGroup *>(customdata));
  };

  gizmo_group_enable_undo(gzgroup);
}

static bool show_scale_gizmo(bNodeTree &node_tree)
{
  bNode *node = bke::node_get_active(node_tree);

  if (!node || !node->is_type("CompositorNodeScale"_ustr)) {
    return false;
  }

  node_tree.ensure_topology_cache();
  for (bNodeSocket &input : node->inputs) {
    if (STR_ELEM(input.identifier, "X", "Y", "Type") && input.is_directly_linked()) {
      return false;
    }
  }
  return true;
}

bool scale_poll_space_node(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  SpaceNode *snode = CTX_wm_space_node(C);
  if (snode == nullptr) {
    return false;
  }
  if (!node_gizmo_is_set_visible(*snode)) {
    return false;
  }

  return show_scale_gizmo(*snode->edittree);
}

bool scale_poll_space_image(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  const SpaceImage *sima = CTX_wm_space_image(C);
  if (sima == nullptr) {
    return false;
  }

  if (!image_gizmo_is_set_visible(*sima)) {
    return false;
  }

  const SpaceNode *snode = bke::compositor::get_active_compositor_node_editor(*C);
  if (snode == nullptr || snode->edittree == nullptr) {
    return false;
  }

  return show_scale_gizmo(*snode->edittree);
}

bool scale_poll_space_view3d(const bContext *C, wmGizmoGroupType * /*gzgt*/)
{
  bNodeTree *tree = view3d_gizmo_active_tree(*C);
  return tree != nullptr && show_scale_gizmo(*tree);
}

/* -------------------------------------------------------------------- */
/** \name Gizmo Nodes
 * \{ */

bool node_has_gizmo(const bNode &node)
{
  return node.is_type("CompositorNodeBoxMask"_ustr) || node.is_type("CompositorNodeCrop"_ustr) ||
         node.is_type("CompositorNodeEllipseMask"_ustr) ||
         node.is_type("CompositorNodeGlare"_ustr) ||
         node.is_type("CompositorNodeCornerPin"_ustr) ||
         node.is_type("CompositorNodeSplit"_ustr) ||
         node.is_type("CompositorNodeTranslate"_ustr) ||
         node.is_type("CompositorNodeTransform"_ustr) ||
         node.is_type("CompositorNodeScale"_ustr) || node.is_type("CompositorNodeViewer"_ustr);
}

/** \} */

}  // namespace blender::nodes::gizmos
