/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "infos/overlay_edit_mode_infos.hh"

VERTEX_SHADER_CREATE_INFO(overlay_edit_pointcloud)

#include "draw_model_lib.glsl"
#include "draw_view_clipping_lib.glsl"
#include "draw_view_lib.glsl"

void main()
{
  final_color = theme.colors.vert_select;

  float radius = abs(pos_rad.w);
  float3 world_pos = drw_point_object_to_world(pos_rad.xyz);
  float3 V = drw_world_incident_vector(world_pos);

  /* Offset the position so the selection point is always
   * drawn in front of the point, regardless of the radius.
   * Clamp the offset so a large radius never pushes the vertex
   * past the near plane (which would clip the whole point away). */
  float vs_depth = dot(drw_view_position() - world_pos, V);
  float near_plane_distance = abs(drw_view_near()) / dot(V, drw_view_forward());
  float max_offset = max(0.0f, vs_depth - (near_plane_distance * 1.01f));
  world_pos += V * min(radius, max_offset);
  gl_Position = drw_point_world_to_homogenous(world_pos);

  /* Small offset in Z for depth precision. */
  gl_Position.z -= 3e-4f;

  gl_PointSize = theme.sizes.vert * 2.0f;
  view_clipping_distances(world_pos);
}
