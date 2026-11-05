/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_bounds.hh"
#include "BLI_listbase.hh"
#include "BLI_math_geom_c.hh"
#include "BLI_math_matrix_c.hh"
#include "BLI_math_vector_c.hh"

#include "BKE_context.hh"
#include "BKE_curves.hh"
#include "BKE_curves_utils.hh"
#include "BKE_grease_pencil.hh"
#include "BKE_key.hh"
#include "BKE_scene.hh"
#include "BKE_tracking.hh"

#include "ED_curves.hh"
#include "ED_gizmo_library.hh"
#include "ED_gizmo_utils.hh"
#include "ED_grease_pencil.hh"
#include "ED_screen.hh"
#include "ED_view3d.hh"

#include "DEG_depsgraph.hh"

#include "WM_api.hh"
#include "WM_toolsystem.hh"
#include "WM_types.hh"

#include "GPU_immediate.hh"
#include "GPU_matrix.hh"
#include "GPU_state.hh"

#include "UI_resources.hh"
#include "UI_view2d.hh"

#include "RNA_access.hh"
#include "RNA_define.hh"

namespace blender {

namespace ed::greasepencil {

enum class DeformMode : int8_t {
  TRANSFORM = 0,
  PERSPECTIVE = 1,
  GRID = 2,
};

static const EnumPropertyItem prop_deform_modes[] = {
    {int(DeformMode::TRANSFORM), "TRANSFORM", 0, "Transform", "Transform the selected strokes"},
    {int(DeformMode::PERSPECTIVE),
     "PERSPECTIVE",
     0,
     "Perspective",
     "Deform the selected strokes with a perspective transform"},
    {int(DeformMode::GRID),
     "GRID",
     0,
     "Grid",
     "Deform the selected strokes with a grid of control points"},
    {0, nullptr, 0, nullptr, nullptr},
};

constexpr float gizmo_scale_basis_grid = 0.06f;
constexpr float gizmo_scale_basis_perspective = 0.10f;

constexpr bool transform_matrix_with_points = false;

static bool deform_gizmo_poll(const bContext *C, wmGizmoGroupType *gzgt)
{
  if (!ED_gizmo_poll_or_unlink_delayed_from_tool(C, gzgt)) {
    return false;
  }
  View3D *v3d = CTX_wm_view3d(C);
  if (v3d->gizmo_flag & (V3D_GIZMO_HIDE | V3D_GIZMO_HIDE_TOOL)) {
    return false;
  }
  return true;
}

struct ControlPointData {
  wmGizmo *gizmos;
  float2 control_position;
};

struct DeformGizmoGroup {
  wmGizmo *transform_border;

  struct {
    float2 dims;
    float2 offset;
  } state;

  bool gizmo_visible;
  bool perspective_valid;

  Vector<MutableDrawingInfo> drawings;
  Vector<float4x4> layer_to_worlds;
  Vector<IndexMask> selections;
  Vector<IndexMask> selections_left;
  Vector<IndexMask> selections_right;
  Vector<Array<float3>> src_positions;
  Vector<Array<float3>> src_positions_left;
  Vector<Array<float3>> src_positions_right;
  Vector<Array<float>> src_radii;

  int3 triangle_drawing_indices;
  int3 triangle_point_indices;
  float3x3 deformed_triangle_points;

  GreasePencil *grease_pencil_src;

  IndexMaskMemory memory;

  DeformMode mode;
  int subdivisions;
  int lock_axis;
  bool is_scale_thickness;

  Vector<ControlPointData> control_points;

  struct {
    PointerRNA ptr;
    PropertyRNA *prop;
    PropertyRNA *gzgt_mode_prop;
    PropertyRNA *gzgt_subdivisions_prop;
    bContext *context;
  } update_data;
};

static void gizmo_control_point_position_get(const wmGizmo *gz,
                                             wmGizmoProperty *gz_prop,
                                             void *value_p)
{
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gz->parent_gzgroup->customdata);
  const int index = static_cast<int>(reinterpret_cast<intptr_t>(gz_prop->custom_func.user_data));
  const ControlPointData *control_point_data = &deform_group->control_points[index];

  BLI_assert(gz_prop->type->array_length == 3);
  float *values = static_cast<float *>(value_p);

  values[0] = control_point_data->control_position[0];
  values[1] = control_point_data->control_position[1];
  values[2] = 0.0f;
}

static std::optional<float3x3> compute_homography_matrix(const DeformGizmoGroup *deform_group)
{
  float2 lower_left = deform_group->control_points[0].control_position;
  float2 lower_right = deform_group->control_points[1].control_position;
  float2 upper_right = deform_group->control_points[2].control_position;
  float2 upper_left = deform_group->control_points[3].control_position;

  if (!is_quad_convex_v2(lower_left, lower_right, upper_right, upper_left)) {
    return std::nullopt;
  }

  float3x3 homography_matrix;
  float corners[4][2] = {{lower_left.x, lower_left.y},
                         {lower_right.x, lower_right.y},
                         {upper_right.x, upper_right.y},
                         {upper_left.x, upper_left.y}};
  float identity_corners[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
  for (const int i : IndexRange(4)) {
    identity_corners[i][0] *= deform_group->state.dims.x;
    identity_corners[i][1] *= deform_group->state.dims.y;
  }
  BKE_tracking_homography_between_two_quads(identity_corners, corners, homography_matrix.ptr());
  return homography_matrix;
}

static void update_triangle_data(DeformGizmoGroup *deform_group)
{
  const Vector<MutableDrawingInfo> &drawings = deform_group->drawings;

  for (const int i : IndexRange(3)) {
    const int point_i = deform_group->triangle_point_indices[i];

    if (point_i == -1) {
      deform_group->deformed_triangle_points[i] = float3(0.0f);
      continue;
    }

    const MutableDrawingInfo &info = drawings[deform_group->triangle_drawing_indices[i]];
    deform_group->deformed_triangle_points[i] = info.drawing.strokes().positions()[point_i];
  }
}

static void update_positions_transform(DeformGizmoGroup *deform_group)
{
  const float4x4 matrix_space = float4x4(deform_group->transform_border->matrix_space);
  const float4x4 matrix_offset = float4x4(deform_group->transform_border->matrix_offset);

  const Vector<MutableDrawingInfo> &drawings = deform_group->drawings;
  const Vector<float4x4> &layer_to_worlds = deform_group->layer_to_worlds;
  const Vector<IndexMask> &selections = deform_group->selections;
  const Vector<IndexMask> &selections_left = deform_group->selections_left;
  const Vector<IndexMask> &selections_right = deform_group->selections_right;
  const Vector<Array<float3>> &src_positions = deform_group->src_positions;
  const Vector<Array<float3>> &src_positions_left = deform_group->src_positions_left;
  const Vector<Array<float3>> &src_positions_right = deform_group->src_positions_right;
  const Vector<Array<float>> &src_radii = deform_group->src_radii;

  const float4x4 transform = matrix_space * matrix_offset * math::invert(matrix_space);

  const float scale_fac = math::sqrt(math::abs(math::determinant(float3x3(transform))));

  for (const int drawing_i : drawings.index_range()) {
    const float4x4 &layer_to_world = layer_to_worlds[drawing_i];
    const MutableDrawingInfo &info = drawings[drawing_i];
    const IndexMask &selected_points = selections[drawing_i];
    const IndexMask &selected_points_left = selections_left[drawing_i];
    const IndexMask &selected_points_right = selections_right[drawing_i];
    const Span<float3> src_positions_i = src_positions[drawing_i];
    const Span<float3> src_positions_left_i = src_positions_left[drawing_i];
    const Span<float3> src_positions_right_i = src_positions_right[drawing_i];
    const Span<float> src_radii_i = src_radii[drawing_i];

    bke::CurvesGeometry &strokes = info.drawing.strokes_for_write();
    MutableSpan<float3> positions = strokes.positions_for_write();
    MutableSpan<float3> positions_left = strokes.handle_positions_left_for_write();
    MutableSpan<float3> positions_right = strokes.handle_positions_right_for_write();
    MutableSpan<float> radii = strokes.radius_for_write();

    const float4x4 trans = math::invert(layer_to_world) * transform * layer_to_world;

    selected_points.foreach_index([&](const int point_i) {
      positions[point_i] = math::transform_point(trans, src_positions_i[point_i]);
    });
    selected_points_left.foreach_index([&](const int point_i) {
      positions_left[point_i] = math::transform_point(trans, src_positions_left_i[point_i]);
    });
    selected_points_right.foreach_index([&](const int point_i) {
      positions_right[point_i] = math::transform_point(trans, src_positions_right_i[point_i]);
    });

    if (deform_group->is_scale_thickness) {
      selected_points.foreach_index(
          [&](const int point_i) { radii[point_i] = src_radii_i[point_i] * scale_fac; });
    }
    else {
      selected_points.foreach_index(
          [&](const int point_i) { radii[point_i] = src_radii_i[point_i]; });
    }

    strokes.calculate_bezier_auto_handles();
    strokes.calculate_bezier_aligned_handles();
    info.drawing.tag_positions_changed();
  }

  update_triangle_data(deform_group);

  DEG_id_tag_update(&deform_group->grease_pencil_src->id, ID_RECALC_GEOMETRY);
  WM_event_add_notifier(deform_group->update_data.context,
                        NC_GEOM | ND_DATA | NA_EDITED,
                        deform_group->grease_pencil_src);
}

static void update_positions_prespective(DeformGizmoGroup *deform_group)
{
  const Vector<MutableDrawingInfo> &drawings = deform_group->drawings;
  const Vector<float4x4> &layer_to_worlds = deform_group->layer_to_worlds;
  const Vector<IndexMask> &selections = deform_group->selections;
  const Vector<IndexMask> &selections_left = deform_group->selections_left;
  const Vector<IndexMask> &selections_right = deform_group->selections_right;
  const Vector<Array<float3>> &src_positions = deform_group->src_positions;
  const Vector<Array<float3>> &src_positions_left = deform_group->src_positions_left;
  const Vector<Array<float3>> &src_positions_right = deform_group->src_positions_right;
  const Vector<Array<float>> &src_radii = deform_group->src_radii;

  const float4x4 mat = float4x4(deform_group->transform_border->matrix_space);

  const std::optional<float3x3> homography_mat = compute_homography_matrix(deform_group);

  /* If the matrix can not be created leave the all points at the last valid position. */
  if (!homography_mat) {
    deform_group->perspective_valid = false;
    return;
  }

  deform_group->perspective_valid = true;

  const float scale_fac = math::sqrt(math::abs(math::determinant(float2x2(*homography_mat))));

  for (const int drawing_i : drawings.index_range()) {
    const float4x4 &layer_to_world = layer_to_worlds[drawing_i];
    const MutableDrawingInfo &info = drawings[drawing_i];
    const IndexMask &selected_points = selections[drawing_i];
    const IndexMask &selected_points_left = selections_left[drawing_i];
    const IndexMask &selected_points_right = selections_right[drawing_i];
    const Span<float3> src_positions_i = src_positions[drawing_i];
    const Span<float3> src_positions_left_i = src_positions_left[drawing_i];
    const Span<float3> src_positions_right_i = src_positions_right[drawing_i];
    const Span<float> src_radii_i = src_radii[drawing_i];

    const float4x4 mat2 = math::invert(layer_to_world) * mat;
    const float4x4 mat_inv2 = math::invert(mat2);

    bke::CurvesGeometry &strokes = info.drawing.strokes_for_write();
    MutableSpan<float3> positions = strokes.positions_for_write();
    MutableSpan<float3> positions_left = strokes.handle_positions_left_for_write();
    MutableSpan<float3> positions_right = strokes.handle_positions_right_for_write();
    MutableSpan<float> radii = strokes.radius_for_write();

    selected_points.foreach_index([&](const int point_i) {
      const float2 pos_2d = float2(math::transform_point(mat_inv2, src_positions_i[point_i]));

      const float3 pos_3d_out = (*homography_mat) * float3(pos_2d, 1.0f);
      const float2 pos_2d_out = float2(pos_3d_out.x, pos_3d_out.y) / pos_3d_out.z;

      positions[point_i] = math::transform_point(mat2, float3(pos_2d_out, 0.0f));

      if (deform_group->is_scale_thickness) {
        radii[point_i] = src_radii_i[point_i] * scale_fac / pos_3d_out.z;
      }
      else {
        radii[point_i] = src_radii_i[point_i];
      }
    });

    selected_points_left.foreach_index([&](const int point_i) {
      const float2 pos_2d = float2(math::transform_point(mat_inv2, src_positions_left_i[point_i]));

      const float3 pos_3d_out = (*homography_mat) * float3(pos_2d, 1.0f);
      const float2 pos_2d_out = float2(pos_3d_out.x, pos_3d_out.y) / pos_3d_out.z;

      positions_left[point_i] = math::transform_point(mat2, float3(pos_2d_out, 0.0f));
    });

    selected_points_right.foreach_index([&](const int point_i) {
      const float2 pos_2d = float2(
          math::transform_point(mat_inv2, src_positions_right_i[point_i]));

      const float3 pos_3d_out = (*homography_mat) * float3(pos_2d, 1.0f);
      const float2 pos_2d_out = float2(pos_3d_out.x, pos_3d_out.y) / pos_3d_out.z;

      positions_right[point_i] = math::transform_point(mat2, float3(pos_2d_out, 0.0f));
    });

    strokes.calculate_bezier_auto_handles();
    strokes.calculate_bezier_aligned_handles();
    info.drawing.tag_positions_changed();
  }

  update_triangle_data(deform_group);

  DEG_id_tag_update(&deform_group->grease_pencil_src->id, ID_RECALC_GEOMETRY);
  WM_event_add_notifier(deform_group->update_data.context,
                        NC_GEOM | ND_DATA | NA_EDITED,
                        deform_group->grease_pencil_src);
}

static void update_positions_grid(DeformGizmoGroup *deform_group)
{
  const Vector<MutableDrawingInfo> &drawings = deform_group->drawings;
  const Vector<float4x4> &layer_to_worlds = deform_group->layer_to_worlds;
  const Vector<IndexMask> &selections = deform_group->selections;
  const Vector<IndexMask> &selections_left = deform_group->selections_left;
  const Vector<IndexMask> &selections_right = deform_group->selections_right;
  const Vector<Array<float3>> &src_positions = deform_group->src_positions;
  const Vector<Array<float3>> &src_positions_left = deform_group->src_positions_left;
  const Vector<Array<float3>> &src_positions_right = deform_group->src_positions_right;
  const Vector<Array<float>> &src_radii = deform_group->src_radii;

  const float4x4 mat = float4x4(deform_group->transform_border->matrix_space);

  const int x_num = 2 + deform_group->subdivisions;
  const int y_num = 2 + deform_group->subdivisions;

  auto xy_to_position = [&](const int2 xy) {
    const int2 xy_clamped = math::clamp(xy, int2(0), int2(x_num - 1, y_num - 1));
    const int index = xy_clamped.x + x_num * xy_clamped.y;
    return deform_group->control_points[index].control_position;
  };

  for (const int drawing_i : drawings.index_range()) {
    const float4x4 &layer_to_world = layer_to_worlds[drawing_i];
    const MutableDrawingInfo &info = drawings[drawing_i];
    const IndexMask &selected_points = selections[drawing_i];
    const IndexMask &selected_points_left = selections_left[drawing_i];
    const IndexMask &selected_points_right = selections_right[drawing_i];
    const Span<float3> src_positions_i = src_positions[drawing_i];
    const Span<float3> src_positions_left_i = src_positions_left[drawing_i];
    const Span<float3> src_positions_right_i = src_positions_right[drawing_i];
    const Span<float> src_radii_i = src_radii[drawing_i];

    const float4x4 mat2 = math::invert(layer_to_world) * mat;
    const float4x4 mat_inv2 = math::invert(mat2);

    bke::CurvesGeometry &strokes = info.drawing.strokes_for_write();
    MutableSpan<float3> positions = strokes.positions_for_write();
    MutableSpan<float3> positions_left = strokes.handle_positions_left_for_write();
    MutableSpan<float3> positions_right = strokes.handle_positions_right_for_write();
    MutableSpan<float> radii = strokes.radius_for_write();

    auto deform_position = [&](const float3 pos) {
      const float2 pos_2d = float2(math::transform_point(mat_inv2, pos)) /
                                deform_group->state.dims +
                            float2(0.5f);

      const float2 local_uv = math::fract(pos_2d * (deform_group->subdivisions + 1));
      const int2 grid_xy = int2(math::floor(pos_2d * (deform_group->subdivisions + 1)));

      /* Skip when the position is outside of the grid. */
      if (grid_xy.x < 0 || grid_xy.x > x_num - 2 || grid_xy.y < 0 || grid_xy.y > y_num - 2) {
        return pos;
      }

      float4 data_x;
      float4 data_y;
      key_curve_position_weights(local_uv.x, data_x, KeyInterpolationType::KEY_BSPLINE);
      key_curve_position_weights(local_uv.y, data_y, KeyInterpolationType::KEY_BSPLINE);

      /* Prevent distortion around the edges of the grid. */
      if (grid_xy.x == 0) {
        data_x = float4(0.0f, data_x.x * 2.0f + data_x.y, data_x.z - data_x.x, data_x.w);
      }
      if (grid_xy.y == 0) {
        data_y = float4(0.0f, data_y.x * 2.0f + data_y.y, data_y.z - data_y.x, data_y.w);
      }
      if (grid_xy.x == x_num - 2) {
        data_x = float4(data_x.x, data_x.y - data_x.w, data_x.w * 2.0f + data_x.z, 0.0f);
      }
      if (grid_xy.y == y_num - 2) {
        data_y = float4(data_y.x, data_y.y - data_y.w, data_y.w * 2.0f + data_y.z, 0.0f);
      }

      float2 pos_2d_out = float2(0.0f);

      for (const int x : IndexRange(4)) {
        for (const int y : IndexRange(4)) {
          const int2 xy_offset = int2(x - 1, y - 1);
          const float weight = data_x[x] * data_y[y];
          pos_2d_out += weight * xy_to_position(grid_xy + xy_offset);
        }
      }

      return math::transform_point(mat2, float3(pos_2d_out, 0.0f));
    };

    selected_points.foreach_index([&](const int point_i) {
      positions[point_i] = deform_position(src_positions_i[point_i]);

      if (deform_group->is_scale_thickness) {
        /* TODO. */
        radii[point_i] = src_radii_i[point_i];
      }
      else {
        radii[point_i] = src_radii_i[point_i];
      }
    });

    selected_points_left.foreach_index([&](const int point_i) {
      positions_left[point_i] = deform_position(src_positions_left_i[point_i]);
    });

    selected_points_right.foreach_index([&](const int point_i) {
      positions_right[point_i] = deform_position(src_positions_right_i[point_i]);
    });

    strokes.calculate_bezier_auto_handles();
    strokes.calculate_bezier_aligned_handles();
    info.drawing.tag_positions_changed();
  }

  update_triangle_data(deform_group);

  DEG_id_tag_update(&deform_group->grease_pencil_src->id, ID_RECALC_GEOMETRY);
  WM_event_add_notifier(deform_group->update_data.context,
                        NC_GEOM | ND_DATA | NA_EDITED,
                        deform_group->grease_pencil_src);
}

static void gizmo_control_point_position_set(const wmGizmo *gz,
                                             wmGizmoProperty *gz_prop,
                                             const void *value_p)
{
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gz->parent_gzgroup->customdata);
  const int index = static_cast<int>(reinterpret_cast<intptr_t>(gz_prop->custom_func.user_data));
  ControlPointData *control_point_data = &deform_group->control_points[index];

  BLI_assert(gz_prop->type->array_length == 3);

  const float *values = static_cast<const float *>(value_p);
  const float3 position_value = float3(values);

  control_point_data->control_position = float2(position_value.x, position_value.y);

  if (deform_group->mode == DeformMode::PERSPECTIVE) {
    update_positions_prespective(deform_group);
  }
  else if (deform_group->mode == DeformMode::GRID) {
    update_positions_grid(deform_group);
  }
}

static void gizmo_transform_border_matrix_get(const wmGizmo *gz,
                                              wmGizmoProperty *gz_prop,
                                              void * /*value_p*/)
{
  BLI_assert(gz_prop->type->array_length == 16);
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gz->parent_gzgroup->customdata);

  update_positions_transform(deform_group);
}

static void gizmo_transform_border_matrix_set(const wmGizmo *gz,
                                              wmGizmoProperty *gz_prop,
                                              const void * /*value_p*/)
{
  BLI_assert(gz_prop->type->array_length == 16);
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gz->parent_gzgroup->customdata);

  update_positions_transform(deform_group);
}

static std::optional<Bounds<float2>> compute_plane_space_drawing_bounds(
    const IndexMask selection,
    const bke::greasepencil::Drawing &drawing,
    const float4x4 &layer_to_world,
    const FunctionRef<float2(const float3 &position)> project_to_screen)
{
  using bke::greasepencil::Drawing;
  using bke::greasepencil::Layer;

  std::optional<Bounds<float2>> drawing_bounds = std::nullopt;

  const VArray<float> radii = drawing.radii();
  const bke::CurvesGeometry &strokes = drawing.strokes();
  const Span<float3> positions = strokes.positions();

  selection.foreach_index(
      [&](const int point_i) {
        const float2 screen_co = project_to_screen(
            math::transform_point(layer_to_world, positions[point_i]));
        if (screen_co.x != V2D_IS_CLIPPED) {
          const float pixels = radii[point_i];

          std::optional<Bounds<float2>> point_bounds = Bounds<float2>(screen_co);
          point_bounds->pad(pixels);
          drawing_bounds = bounds::merge(drawing_bounds, point_bounds);
        }
      },
      exec_mode::grain_size(512));

  return drawing_bounds;
}

static void create_and_add_control_point(DeformGizmoGroup *deform_group, wmGizmoGroup *gzgroup)
{
  const wmGizmoType *gzt_move_3d = WM_gizmotype_find("GIZMO_GT_move_3d", false);
  const int i = deform_group->control_points.size();

  deform_group->control_points.append({});
  ControlPointData &control_point_data = deform_group->control_points[i];

  control_point_data.gizmos = WM_gizmo_new_ptr(gzt_move_3d, gzgroup, nullptr);

  wmGizmo *gz = control_point_data.gizmos;

  WM_gizmo_set_flag(gz, WM_GIZMO_DRAW_VALUE, true);

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_control_point_position_get;
  params.value_set_fn = gizmo_control_point_position_set;
  params.range_get_fn = nullptr;
  params.user_data = reinterpret_cast<void *>(static_cast<intptr_t>(i));
  WM_gizmo_target_property_def_func(gz, "offset", &params);
}

static void recompute_gizmo_plane(const bContext *C, wmGizmoGroup *gzgroup)
{
  const Scene &scene = *CTX_data_scene(C);

  ARegion *region = CTX_wm_region(C);
  RegionView3D *rv3d = static_cast<RegionView3D *>(region->regiondata);
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gzgroup->customdata);
  wmGizmo *gz = deform_group->transform_border;

  PointerRNA ptr;
  bToolRef *tref = WM_toolsystem_ref_from_context(const_cast<bContext *>(C));
  WM_toolsystem_ref_properties_ensure_from_gizmo_group(tref, gzgroup->type, &ptr);
  deform_group->mode = DeformMode(
      RNA_property_enum_get(&ptr, deform_group->update_data.gzgt_mode_prop));
  deform_group->subdivisions = RNA_property_int_get(
      &ptr, deform_group->update_data.gzgt_subdivisions_prop);

  unit_m4(gz->matrix_space);
  unit_m4(gz->matrix_offset);

  float4x4 mat = float4x4::identity();

  switch (scene.toolsettings->gp_sculpt.lock_axis) {
    case GP_LOCKAXIS_VIEW:
      mat = float4x4(rv3d->viewinv);

      mat[3] = float4(float3(0.0f), 1.0f);
      break;
    case GP_LOCKAXIS_Y:
      mat = float4x4({1.0f, 0.0f, 0.0f, 0.0f},
                     {0.0f, 0.0f, 1.0f, 0.0f},
                     {0.0f, 1.0f, 0.0f, 0.0f},
                     {0.0f, 0.0f, 0.0f, 1.0f});
      break;
    case GP_LOCKAXIS_X:
      mat = float4x4({0.0f, 1.0f, 0.0f, 0.0f},
                     {0.0f, 0.0f, 1.0f, 0.0f},
                     {1.0f, 0.0f, 0.0f, 0.0f},
                     {0.0f, 0.0f, 0.0f, 1.0f});
      break;
    case GP_LOCKAXIS_Z:
      mat = float4x4::identity();
      break;
    case GP_LOCKAXIS_CURSOR: {
      mat = scene.cursor.matrix<float4x4>();
      break;
    }
  }

  const float4x4 mat_inv = math::invert(mat);

  auto projection_function = [&](const float3 position) {
    return float2(math::transform_point(mat_inv, position));
  };

  std::optional<Bounds<float2>> box;

  const ToolSettings *ts = scene.toolsettings;
  deform_group->is_scale_thickness = ts->gp_sculpt.flag & GP_SCULPT_SETT_FLAG_SCALE_THICKNESS;

  Object *object = CTX_data_active_object(C);
  GreasePencil &grease_pencil = *id_cast<GreasePencil *>(object->data);

  deform_group->grease_pencil_src = &grease_pencil;
  deform_group->lock_axis = scene.toolsettings->gp_sculpt.lock_axis;

  deform_group->selections = Vector<IndexMask>();
  deform_group->selections_left = Vector<IndexMask>();
  deform_group->selections_right = Vector<IndexMask>();
  deform_group->src_positions = Vector<Array<float3>>();
  deform_group->src_positions_left = Vector<Array<float3>>();
  deform_group->src_positions_right = Vector<Array<float3>>();
  deform_group->src_radii = Vector<Array<float>>();
  deform_group->layer_to_worlds = Vector<float4x4>();

  const Vector<MutableDrawingInfo> drawings = retrieve_editable_drawings(scene, grease_pencil);
  for (const MutableDrawingInfo &info : drawings) {
    const bke::CurvesGeometry &curves = info.drawing.strokes();
    const IndexMask editable_points = retrieve_editable_points(
        *object, info.drawing, info.layer_index, deform_group->memory);
    const IndexMask selected_points = retrieve_editable_and_selected_points(
        *object, info.drawing, info.layer_index, deform_group->memory);

    const IndexMask bezier_points = bke::curves::curve_type_point_selection(
        curves, CURVE_TYPE_BEZIER, deform_group->memory);

    const IndexMask selected_points_left = IndexMask::from_intersection(
        editable_points,
        ed::curves::retrieve_selected_points(
            curves, ".selection_handle_left", bezier_points, deform_group->memory),
        deform_group->memory);
    const IndexMask selected_points_right = IndexMask::from_intersection(
        editable_points,
        ed::curves::retrieve_selected_points(
            curves, ".selection_handle_right", bezier_points, deform_group->memory),
        deform_group->memory);

    deform_group->selections.append(selected_points);
    deform_group->selections_left.append(selected_points_left);
    deform_group->selections_right.append(selected_points_right);
    deform_group->src_positions.append(Array<float3>(curves.positions()));
    if (std::optional<Span<float3>> positions_left = curves.handle_positions_left()) {
      deform_group->src_positions_left.append(Array<float3>(*positions_left));
    }
    else {
      deform_group->src_positions_left.append({});
    }
    if (std::optional<Span<float3>> positions_right = curves.handle_positions_right()) {
      deform_group->src_positions_right.append(Array<float3>(*positions_right));
    }
    else {
      deform_group->src_positions_right.append({});
    }

    Array<float> radius(curves.points_num());
    array_utils::copy(curves.radius(), radius.as_mutable_span());
    deform_group->src_radii.append(radius);

    const bke::greasepencil::Layer &layer = *grease_pencil.layers()[info.layer_index];
    const float4x4 layer_to_world = layer.to_world_space(*object);
    deform_group->layer_to_worlds.append(layer_to_world);

    box = bounds::merge(box,
                        compute_plane_space_drawing_bounds(
                            selected_points, info.drawing, layer_to_world, projection_function));
  }

  deform_group->drawings = drawings;

  if (box) {
    deform_group->gizmo_visible = true;
    deform_group->state.dims = box->size();
  }
  else {
    deform_group->gizmo_visible = false;
    deform_group->state.dims = float2(1.0f);
  }

  if (deform_group->mode == DeformMode::GRID) {
    const int x_num = 2 + deform_group->subdivisions;
    const int y_num = 2 + deform_group->subdivisions;

    if (deform_group->control_points.size() < x_num * y_num) {
      for (const int i :
           IndexRange::from_begin_end(deform_group->control_points.size(), x_num * y_num))
      {
        UNUSED_VARS(i);
        create_and_add_control_point(deform_group, gzgroup);
      }
    }

    for (const int y_i : IndexRange(y_num)) {
      for (const int x_i : IndexRange(x_num)) {
        ControlPointData &control_point_data = deform_group->control_points[x_i + y_i * x_num];
        control_point_data.control_position =
            (float2(x_i / float(x_num - 1), y_i / float(y_num - 1)) - float2(0.5f)) *
            deform_group->state.dims;
        wmGizmo *gz = control_point_data.gizmos;

        RNA_enum_set(gz->ptr, "draw_style", ED_GIZMO_MOVE_STYLE_RING_2D);
        gz->scale_basis = gizmo_scale_basis_grid;
      }
    }
  }
  else if (deform_group->mode == DeformMode::PERSPECTIVE) {
    deform_group->perspective_valid = true;

    constexpr std::array<float2, 4> corner_positions(
        {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}});

    for (const int i : IndexRange(4)) {
      ControlPointData &control_point_data = deform_group->control_points[i];
      control_point_data.control_position = corner_positions[i] * deform_group->state.dims;
      wmGizmo *gz = control_point_data.gizmos;

      RNA_enum_set(gz->ptr, "draw_style", ED_GIZMO_MOVE_STYLE_CROSS_2D);
      gz->scale_basis = gizmo_scale_basis_perspective;
    }
  }

  WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, true);
  for (const int i : deform_group->control_points.index_range()) {
    wmGizmo *gz2 = deform_group->control_points[i].gizmos;
    WM_gizmo_set_flag(gz2, WM_GIZMO_HIDDEN, true);
  }

  if (box) {
    mat[3] += mat[0] * box->center().x;
    mat[3] += mat[1] * box->center().y;

    copy_m4_m4(gz->matrix_space, mat.ptr());
    RNA_float_set_array(gz->ptr, "dimensions", box->size());

    for (const int i : deform_group->control_points.index_range()) {
      wmGizmo *gz2 = deform_group->control_points[i].gizmos;
      copy_m4_m4(gz2->matrix_space, mat.ptr());
    }

    if (deform_group->mode == DeformMode::TRANSFORM) {
      WM_gizmo_set_flag(gz, WM_GIZMO_HIDDEN, false);
    }
    else if (deform_group->mode == DeformMode::PERSPECTIVE) {
      for (const int i : IndexRange(4)) {
        wmGizmo *gz2 = deform_group->control_points[i].gizmos;
        WM_gizmo_set_flag(gz2, WM_GIZMO_HIDDEN, false);
      }
    }
    else if (deform_group->mode == DeformMode::GRID) {
      const int x_num = 2 + deform_group->subdivisions;
      const int y_num = 2 + deform_group->subdivisions;

      for (const int i : IndexRange(x_num * y_num)) {
        wmGizmo *gz2 = deform_group->control_points[i].gizmos;
        WM_gizmo_set_flag(gz2, WM_GIZMO_HIDDEN, false);
      }
    }
  }

  deform_group->triangle_point_indices = {-1, -1, -1};

  /* Try to find 3 point. */
  for (const int drawing_i : deform_group->selections.index_range()) {
    const IndexMask selection = deform_group->selections[drawing_i];

    if (selection.size() >= 3) {
      for (const int i : IndexRange(3)) {
        deform_group->triangle_drawing_indices[i] = drawing_i;
        deform_group->triangle_point_indices[i] = int(selection[i]);
      }

      break;
    }
  }

  update_triangle_data(deform_group);

  DEG_id_tag_update(&deform_group->grease_pencil_src->id, ID_RECALC_GEOMETRY);
  WM_event_add_notifier(deform_group->update_data.context,
                        NC_GEOM | ND_DATA | NA_EDITED,
                        deform_group->grease_pencil_src);
}

static void deform_gizmo_setup(const bContext *C, wmGizmoGroup *gzgroup)
{
  DeformGizmoGroup *deform_group = MEM_new<DeformGizmoGroup>(__func__);
  deform_group->transform_border = WM_gizmo_new("GIZMO_GT_cage_2d", gzgroup, nullptr);

  deform_group->update_data.context = const_cast<bContext *>(C);

  RNA_enum_set(deform_group->transform_border->ptr,
               "transform",
               ED_GIZMO_CAGE_XFORM_FLAG_TRANSLATE | ED_GIZMO_CAGE_XFORM_FLAG_ROTATE |
                   ED_GIZMO_CAGE_XFORM_FLAG_SCALE | ED_GIZMO_CAGE_XFORM_FLAG_SCALE_SIGNED);

  RNA_enum_set(deform_group->transform_border->ptr,
               "draw_options",
               ED_GIZMO_CAGE_DRAW_FLAG_XFORM_CENTER_HANDLE |
                   ED_GIZMO_CAGE_DRAW_FLAG_CORNER_HANDLES);

  gzgroup->customdata = deform_group;
  gzgroup->customdata_free = [](void *customdata) {
    MEM_delete(static_cast<DeformGizmoGroup *>(customdata));
  };

  for (const int i : IndexRange(4)) {
    UNUSED_VARS(i);
    create_and_add_control_point(deform_group, gzgroup);
  }

  deform_group->update_data.gzgt_mode_prop = RNA_struct_type_find_property(gzgroup->type->srna,
                                                                           "mode");
  deform_group->update_data.gzgt_subdivisions_prop = RNA_struct_type_find_property(
      gzgroup->type->srna, "subdivisions");

  recompute_gizmo_plane(C, gzgroup);

  wmGizmoPropertyFnParams params{};
  params.value_get_fn = gizmo_transform_border_matrix_get;
  params.value_set_fn = gizmo_transform_border_matrix_set;
  params.range_get_fn = nullptr;
  WM_gizmo_target_property_def_func(deform_group->transform_border, "matrix", &params);
}

static bool should_recompute(const bContext *C, wmGizmoGroup *gzgroup)
{
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gzgroup->customdata);

  const Scene &scene = *CTX_data_scene(C);
  const ToolSettings *ts = scene.toolsettings;

  if (deform_group->is_scale_thickness !=
      bool(ts->gp_sculpt.flag & GP_SCULPT_SETT_FLAG_SCALE_THICKNESS))
  {
    return true;
  }

  if (deform_group->lock_axis != scene.toolsettings->gp_sculpt.lock_axis) {
    return true;
  }

  const Vector<MutableDrawingInfo> &drawings = deform_group->drawings;
  const Vector<IndexMask> &selections = deform_group->selections;

  Object *object = CTX_data_active_object(C);

  for (const int drawing_i : drawings.index_range()) {
    const MutableDrawingInfo &info = drawings[drawing_i];

    const IndexMask selected_points_1 = retrieve_editable_and_selected_points(
        *object, info.drawing, info.layer_index, deform_group->memory);

    const IndexMask selected_points_2 = selections[drawing_i];

    if (selected_points_1 != selected_points_2) {
      return true;
    }
  }

  PointerRNA ptr;
  bToolRef *tref = WM_toolsystem_ref_from_context(const_cast<bContext *>(C));
  WM_toolsystem_ref_properties_ensure_from_gizmo_group(tref, gzgroup->type, &ptr);
  if (deform_group->mode !=
      DeformMode(RNA_property_enum_get(&ptr, deform_group->update_data.gzgt_mode_prop)))
  {
    return true;
  }
  if (deform_group->subdivisions !=
      RNA_property_int_get(&ptr, deform_group->update_data.gzgt_subdivisions_prop))
  {
    return true;
  }

  return false;
}

static void deform_gizmo_refresh(const bContext *C, wmGizmoGroup *gzgroup)
{
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gzgroup->customdata);

  deform_group->update_data.context = const_cast<bContext *>(C);
}

static void deform_gizmo_draw_prepare(const bContext *C, wmGizmoGroup *gzgroup)
{
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gzgroup->customdata);

  const Scene &scene = *CTX_data_scene(C);
  const ToolSettings *ts = scene.toolsettings;

  if (deform_group->is_scale_thickness !=
      bool(ts->gp_sculpt.flag & GP_SCULPT_SETT_FLAG_SCALE_THICKNESS))
  {
    deform_group->is_scale_thickness = ts->gp_sculpt.flag & GP_SCULPT_SETT_FLAG_SCALE_THICKNESS;

    if (deform_group->mode == DeformMode::TRANSFORM) {
      update_positions_transform(deform_group);
    }
    if (deform_group->mode == DeformMode::PERSPECTIVE) {
      update_positions_prespective(deform_group);
    }
    else if (deform_group->mode == DeformMode::GRID) {
      update_positions_grid(deform_group);
    }
  }

  if (should_recompute(C, gzgroup)) {
    recompute_gizmo_plane(C, gzgroup);
  }
  else {
    const Vector<MutableDrawingInfo> &drawings = deform_group->drawings;

    float3x3 triangle_current_positions;

    bool is_moved = false;

    for (const int i : IndexRange(3)) {
      const int point_i = deform_group->triangle_point_indices[i];

      if (point_i == -1) {
        continue;
      }

      const MutableDrawingInfo &info = drawings[deform_group->triangle_drawing_indices[i]];

      const float3 deformed_pos = deform_group->deformed_triangle_points[i];
      const float3 current_pos = info.drawing.strokes().positions()[point_i];

      triangle_current_positions[i] = current_pos;

      /* Check if the point has moved besides from the deform. */
      if (math::distance(deformed_pos, current_pos) > 0.0001f) {
        is_moved = true;
      }
    }

    if (is_moved) {
      if (!transform_matrix_with_points) {
        recompute_gizmo_plane(C, gzgroup);
        return;
      }

      if (deform_group->triangle_point_indices[0] == -1 ||
          deform_group->triangle_point_indices[1] == -1 ||
          deform_group->triangle_point_indices[2] == -1)
      {
        recompute_gizmo_plane(C, gzgroup);
        return;
      }

      const float3x3 &deformed_triangle_points = deform_group->deformed_triangle_points;

      const float4x4 matrix_space = float4x4(deform_group->transform_border->matrix_space);
      const float4x4 matrix_offset = float4x4(deform_group->transform_border->matrix_offset);

      const float3 deform_dir_1 = deformed_triangle_points[1] - deformed_triangle_points[0];
      const float3 deform_dir_2 = deformed_triangle_points[2] - deformed_triangle_points[0];

      const float deform_l_1 = math::length(deform_dir_1);
      const float deform_l_2 = math::length(deform_dir_2);

      const float3 deformed_triangle_point_4 = math::cross(deform_dir_1 / deform_l_1,
                                                           deform_dir_2 / deform_l_2) *
                                                   (deform_l_1 + deform_l_2) * 0.5f +
                                               deformed_triangle_points[0];

      const float3 current_dir_1 = triangle_current_positions[1] - triangle_current_positions[0];
      const float3 current_dir_2 = triangle_current_positions[2] - triangle_current_positions[0];

      const float current_l_1 = math::length(current_dir_1);
      const float current_l_2 = math::length(current_dir_2);

      const float3 triangle_current_position_4 = math::cross(current_dir_1 / current_l_1,
                                                             current_dir_2 / current_l_2) *
                                                     (current_l_1 + current_l_2) * 0.5f +
                                                 triangle_current_positions[0];

      const float4x4 curr_m = float4x4(float4(triangle_current_positions[0], 1.0f),
                                       float4(triangle_current_positions[1], 1.0f),
                                       float4(triangle_current_positions[2], 1.0f),
                                       float4(triangle_current_position_4, 1.0f));

      const float4x4 def_m = float4x4(float4(deformed_triangle_points[0], 1.0f),
                                      float4(deformed_triangle_points[1], 1.0f),
                                      float4(deformed_triangle_points[2], 1.0f),
                                      float4(deformed_triangle_point_4, 1.0f));

      const float4x4 offset_m = curr_m * math::invert(def_m);

      const float4x4 new_offset = (math::invert(matrix_space) * offset_m * matrix_space) *
                                  matrix_offset;

      copy_m4_m4(deform_group->transform_border->matrix_offset, new_offset.ptr());

      update_triangle_data(deform_group);
    }
  }
}

static void deform_gizmo_background(const bContext * /*C*/, wmGizmoGroup *gzgroup)
{
  DeformGizmoGroup *deform_group = static_cast<DeformGizmoGroup *>(gzgroup->customdata);

  if (deform_group->mode == DeformMode::TRANSFORM) {
    return;
  }

  if (!deform_group->gizmo_visible) {
    return;
  }

  float background_color[4];
  ui::theme::get_color_4fv(TH_HEADER, background_color);
  background_color[3] = std::max(background_color[3], 0.3f);

  if (deform_group->mode == DeformMode::PERSPECTIVE && !deform_group->perspective_valid) {
    ui::theme::get_color_4fv(TH_ERROR, background_color);
  }

  const float line_width = 2.0f;

  const float4x4 mat = float4x4(deform_group->transform_border->matrix_space);

  GPUVertFormat *format = immVertexFormat();
  const uint attr_pos = GPU_vertformat_attr_add(format, "pos", gpu::VertAttrType::SFLOAT_32_32_32);
  immBindBuiltinProgram(GPU_SHADER_3D_LINE_DASHED_UNIFORM_COLOR);

  float viewport_size[4];
  GPU_viewport_size_get_f(viewport_size);
  immUniform2f("viewport_size", viewport_size[2], viewport_size[3]);

  GPU_line_width(line_width);

  immUniformColor4fv(background_color);
  immUniform1i("colors_len", 0);
  immUniform1f("dash_width", 30.0f);
  if (deform_group->mode == DeformMode::PERSPECTIVE) {
    immUniform1f("udash_factor", 1.0f);

    Array<float3> positions(4);

    for (const int index : IndexRange(4)) {
      positions[index] = math::transform_point(
          mat, float3(deform_group->control_points[index].control_position, 0.0f));
    }

    immBegin(GPU_PRIM_LINE_STRIP, positions.size() + 1);

    for (const int point_i : positions.index_range()) {
      immVertex3fv(attr_pos, positions[point_i]);
    }
    immVertex3fv(attr_pos, positions.first());

    immEnd();
  }
  else if (deform_group->mode == DeformMode::GRID) {
    immUniform1f("udash_factor", 0.5f);

    const int x_num = 2 + deform_group->subdivisions;
    const int y_num = 2 + deform_group->subdivisions;

    Array<float3> control_positions(x_num * y_num);

    for (const int index : IndexRange(x_num * y_num)) {
      control_positions[index] = math::transform_point(
          mat, float3(deform_group->control_points[index].control_position, 0.0f));
    }

    immBeginAtMost(GPU_PRIM_LINES, 2 * ((x_num - 1) * y_num + (y_num - 1) * x_num));

    for (const int x : IndexRange(x_num)) {
      for (const int y : IndexRange(y_num - 1)) {
        immVertex3fv(attr_pos, control_positions[x + x_num * y]);
        immVertex3fv(attr_pos, control_positions[x + x_num * (y + 1)]);
      }
    }

    for (const int x : IndexRange(x_num - 1)) {
      for (const int y : IndexRange(y_num)) {
        immVertex3fv(attr_pos, control_positions[x + x_num * y]);
        immVertex3fv(attr_pos, control_positions[x + 1 + x_num * y]);
      }
    }

    immEnd();
  }

  immUnbindProgram();
}

void VIEW3D_GGT_grease_pencil_deform(wmGizmoGroupType *gzgt)
{
  gzgt->name = "Deform Gizmo";
  gzgt->idname = "VIEW3D_GGT_grease_pencil_deform";

  gzgt->flag |= WM_GIZMOGROUPTYPE_3D | WM_GIZMOGROUPTYPE_PERSISTENT |
                WM_GIZMOGROUPTYPE_DRAW_MODAL_ALL;

  gzgt->gzmap_params.spaceid = SPACE_VIEW3D;
  gzgt->gzmap_params.regionid = RGN_TYPE_WINDOW;

  gzgt->poll = deform_gizmo_poll;
  gzgt->setup = deform_gizmo_setup;
  gzgt->setup_keymap = WM_gizmogroup_setup_keymap_generic_maybe_drag;
  gzgt->refresh = deform_gizmo_refresh;
  gzgt->draw_prepare = deform_gizmo_draw_prepare;
  gzgt->draw_background = deform_gizmo_background;

  RNA_def_enum(gzgt->srna, "mode", prop_deform_modes, int(DeformMode::TRANSFORM), "Mode", "");

  RNA_def_int(gzgt->srna, "subdivisions", 1, 0, 10, "Subdivisions", "", 0, 5);
}

}  // namespace ed::greasepencil

}  // namespace blender
