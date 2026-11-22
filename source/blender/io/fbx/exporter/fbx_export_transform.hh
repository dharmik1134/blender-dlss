/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include "fbx_export_context.hh"

namespace blender {
struct bPose;
}

namespace blender::io::fbx {

float4x4 export_node_matrix(const FbxExportNode &record);

struct FbxNodeTransform {
  float3 translation;
  float3 rotation;
  float3 scale;
};

float4x4 export_local_matrix(const FbxExportContext &ctx,
                             const FbxExportNode &record,
                             ufbxw_node *r_parent = nullptr);
float4x4 export_bone_local_matrix(const Bone &bone, const bPose *pose);
FbxNodeTransform decompose_transform(const float4x4 &local,
                                     const float3 *previous_rotation = nullptr);

void export_transforms(FbxExportContext &ctx);

}  // namespace blender::io::fbx
