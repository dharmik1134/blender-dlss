/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_transform.hh"

#include "BLI_listbase.hh"
#include "BLI_math_matrix.hh"
#include "BLI_math_matrix_c.hh"
#include "BLI_math_rotation_c.hh"
#include "BLI_string_ref.hh"
#include "DNA_armature_types.h"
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

static void set_local_transform(ufbxw_scene *fbx, ufbxw_node node, const float4x4 &local)
{
  float3 location, scale, euler;
  float3x3 rotation;
  mat4_to_loc_rot_size(location, rotation.ptr(), scale, local.ptr());
  mat3_to_eul(euler, rotation.ptr());
  ufbxw_node_set_translation(fbx, node, {location.x, location.y, location.z});
  ufbxw_node_set_rotation(fbx, node, {RAD2DEGF(euler.x), RAD2DEGF(euler.y), RAD2DEGF(euler.z)});
  ufbxw_node_set_scaling(fbx, node, {scale.x, scale.y, scale.z});
}

struct FbxExportBone {
  ufbxw_node node;
  float4x4 armature_matrix;
};

static void export_bones(ufbxw_scene *fbx,
                         const ListBaseT<Bone> &bones,
                         const FbxExportBone &parent,
                         Map<StringRef, FbxExportBone> &bone_nodes)
{
  const float4x4 parent_inverse = math::invert(parent.armature_matrix);
  for (const Bone &bone : bones) {
    const FbxExportBone record{ufbxw_create_node(fbx), float4x4(bone.arm_mat)};
    ufbxw_set_name(fbx, record.node.id, bone.name);
    ufbxw_node_set_parent(fbx, record.node, parent.node);
    ufbxw_node_set_inherit_type(fbx, record.node, UFBXW_INHERIT_TYPE_NORMAL);
    const ufbxw_bone attribute = ufbxw_create_bone(fbx, UFBXW_BONE_LIMB_NODE, record.node);
    ufbxw_set_name(fbx, attribute.id, bone.name);

    set_local_transform(fbx, record.node, parent_inverse * record.armature_matrix);
    bone_nodes.add_new(bone.name, record);
    export_bones(fbx, bone.childbase, record, bone_nodes);
  }
}

void export_transforms(FbxExportContext &ctx)
{
  Map<int64_t, Map<StringRef, FbxExportBone>> armature_bones;
  for (const int64_t i : ctx.nodes.index_range()) {
    const FbxExportNode &record = ctx.nodes[i];
    if (record.export_data && record.object->type == OB_ARMATURE) {
      const bArmature *armature = id_cast<const bArmature *>(record.object->data);
      export_bones(ctx.fbx,
                   armature->bonebase,
                   {record.fnode, float4x4::identity()},
                   armature_bones.lookup_or_add_default(i));
    }
  }

  for (const FbxExportNode &record : ctx.nodes) {
    ufbxw_node parent = ufbxw_null_node;
    float4x4 parent_world = float4x4::identity();
    if (record.parent_index >= 0) {
      const FbxExportNode &parent_record = ctx.nodes[record.parent_index];
      parent = parent_record.fnode;
      parent_world = export_node_matrix(parent_record);
      if ((record.object->partype & PARTYPE) == PARBONE &&
          record.object->parent == parent_record.object)
      {
        if (const auto *bones = armature_bones.lookup_ptr(record.parent_index)) {
          if (const FbxExportBone *bone = bones->lookup_ptr(record.object->parsubstr)) {
            parent = bone->node;
            /* FBX children are relative to the bone head. */
            parent_world = parent_world * bone->armature_matrix;
          }
        }
      }
    }
    ufbxw_node_set_parent(ctx.fbx, record.fnode, parent);
    set_local_transform(
        ctx.fbx, record.fnode, math::invert(parent_world) * export_node_matrix(record));
  }
}

}  // namespace blender::io::fbx
