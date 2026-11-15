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

namespace blender::io::fbx {

void export_transforms(FbxExportContext &ctx)
{
  for (const FbxExportNode &record : ctx.nodes) {
    const float4x4 parent_world = record.parent_index >= 0 ?
                                      ctx.nodes[record.parent_index].matrix_world :
                                      float4x4::identity();
    const float4x4 local = math::invert(parent_world) * record.matrix_world;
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
