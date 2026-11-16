/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_transform.hh"

#include "BLI_math_matrix.hh"
#include "BLI_math_matrix_c.hh"
#include "BLI_math_rotation_c.hh"
#include "DNA_object_types.h"

namespace blender::io::fbx {

float4x4 export_node_matrix(const FbxExportNode &record)
{
  float4x4 matrix = record.matrix_world;
  if (record.export_data) {
    /* Blender cameras and lights face -Z; FBX cameras face +X and lights face -Y. */
    if (record.object->type == OB_CAMERA) {
      rotate_m4(matrix.ptr(), 'Y', M_PI_2);
    }
    else if (record.object->type == OB_LAMP) {
      rotate_m4(matrix.ptr(), 'X', M_PI_2);
    }
  }
  return matrix;
}

void export_transforms(FbxExportContext &ctx)
{
  for (const FbxExportNode &record : ctx.nodes) {
    const float4x4 parent_world = record.parent_index >= 0 ?
                                      export_node_matrix(ctx.nodes[record.parent_index]) :
                                      float4x4::identity();
    const float4x4 local = math::invert(parent_world) * export_node_matrix(record);
    float3 location, scale, euler;
    float3x3 rotation;
    mat4_to_loc_rot_size(location, rotation.ptr(), scale, local.ptr());
    mat3_to_eul(euler, rotation.ptr());
    ufbxw_node_set_translation(ctx.fbx, record.fnode, {location.x, location.y, location.z});
    ufbxw_node_set_rotation(
        ctx.fbx, record.fnode, {RAD2DEGF(euler.x), RAD2DEGF(euler.y), RAD2DEGF(euler.z)});
    ufbxw_node_set_scaling(ctx.fbx, record.fnode, {scale.x, scale.y, scale.z});
  }
}

}  // namespace blender::io::fbx
