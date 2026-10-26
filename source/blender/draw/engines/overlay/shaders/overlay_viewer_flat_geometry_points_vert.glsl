/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * Draw point cloud points with a radius in pixels instead of world space.
 */

#include "infos/overlay_viewer_attribute_infos.hh"

VERTEX_SHADER_CREATE_INFO(overlay_viewer_flat_geometry_points)

#include "draw_model_lib.glsl"
#include "draw_pointcloud_lib.glsl"
#include "draw_view_clipping_lib.glsl"
#include "draw_view_lib.glsl"
#include "overlay_common_lib.glsl"

void main()
{
  const eObjectInfoFlag ob_flag = buffer_get(draw_object_infos, drw_infos)[drw_resource_id()].flag;

  pointcloud::Point ws_pt = pointcloud::point_get(uint(gl_VertexID));
  ws_pt.P = drw_point_object_to_world(ws_pt.P);
  /* Convert the radius from pixels to world space at the point's depth. The object's scale is
   * ignored so that the size on screen stays constant. */
  float pixel_size = mul_project_m4_v3_zfac(uniform_buf.pixel_fac, ws_pt.P) * theme.sizes.pixel;
  ws_pt.radius = pointcloud::get_customdata_float(ws_pt.point_id, radius_tx) * pixel_size;
  const pointcloud::ShapePoint pt = pointcloud::shape_point_get(
      ws_pt, drw_world_incident_vector(ws_pt.P), drw_view_up(), ob_flag);

  gl_Position = drw_point_world_to_homogenous(pt.P);
  final_color = pointcloud::get_customdata_vec4(ws_pt.point_id, attribute_tx);
  view_clipping_distances(pt.P);
}
