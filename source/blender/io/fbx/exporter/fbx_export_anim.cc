/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_anim.hh"

#include <algorithm>
#include <cmath>

#include "BKE_scene.hh"
#include "BLI_math_constants.hh"
#include "BLI_math_vector.hh"
#include "BLI_memory_utils.hh"
#include "DEG_depsgraph.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"

#include "fbx_export_scene.hh"
#include "fbx_export_transform.hh"

namespace blender::io::fbx {

struct TransformTrack {
  int64_t object_index;
  ufbxw_node node;
  const Bone *bone;
  FbxNodeTransform initial;
  Vector<FbxNodeTransform> samples;
};

static void write_channel(ufbxw_scene *fbx,
                          ufbxw_node node,
                          ufbxw_anim_layer layer,
                          const TransformTrack &track,
                          Span<ufbxw_ktime> times,
                          float3 FbxNodeTransform::*channel,
                          ufbxw_anim_prop (*animate)(ufbxw_scene *, ufbxw_node, ufbxw_anim_layer),
                          double value_scale = 1.0)
{
  const float3 &initial = track.initial.*channel;
  if (std::ranges::none_of(track.samples,
                           [&](const FbxNodeTransform &sample) {
                             return !math::is_equal(sample.*channel, initial, 1e-6f);
                           }))
  {
    return;
  }

  const ufbxw_anim_prop property = animate(fbx, node, layer);
  for (const int i : times.index_range()) {
    const float3 &value = track.samples[i].*channel;
    ufbxw_anim_add_keyframe_vec3(
        fbx,
        property,
        times[i],
        {value.x * value_scale, value.y * value_scale, value.z * value_scale},
        UFBXW_KEYFRAME_LINEAR);
  }
  ufbxw_anim_finish_keyframes(fbx, property);
}

void export_animation(FbxExportContext &ctx, FbxHierarchyIterator &iterator)
{
  Scene &scene = *DEG_get_input_scene(ctx.depsgraph);
  const int start = scene.r.sfra;
  const int end = scene.r.efra;
  const double fps = scene.frames_per_second();
  if (start > end || fps <= 0.0) {
    return;
  }

  Vector<TransformTrack> tracks;
  Vector<float4x4> initial_matrices;
  for (const int64_t i : ctx.nodes.index_range()) {
    const FbxExportNode &record = ctx.nodes[i];
    initial_matrices.append(record.matrix_world);
    /* Skip object transform curves on skinned meshes (matches Python exporter). */
    if (!record.skin_armatures.is_empty()) {
      continue;
    }
    if (const auto *bones = ctx.armature_bones.lookup_ptr(i)) {
      const bPose *pose = ctx.get_evaluated_object(i)->pose;
      for (const FbxExportBone &bone : bones->values()) {
        const float4x4 bone_local = export_bone_local_matrix(*bone.bone, pose);
        tracks.append({i, bone.node, bone.bone, decompose_transform(bone_local), {}});
      }
    }
    ufbxw_node parent;
    const float4x4 local = export_local_matrix(ctx, record, &parent);
    /* Bone-parented objects follow the baked bone curves with their static local transform. */
    if (parent.id && record.parent_index >= 0 &&
        parent.id != ctx.nodes[record.parent_index].fnode.id)
    {
      continue;
    }
    tracks.append({i, record.fnode, nullptr, decompose_transform(local), {}});
  }
  if (tracks.is_empty()) {
    return;
  }

  const int original_frame = scene.r.cfra;
  const float original_subframe = scene.r.subframe;
  BLI_SCOPED_DEFER([&]() {
    /* Object data and bind geometry are written at the original scene frame. */
    scene.r.cfra = original_frame;
    scene.r.subframe = original_subframe;
    DEG_evaluate_on_framechange(ctx.depsgraph, BKE_scene_frame_get(&scene));
    for (const int64_t i : ctx.nodes.index_range()) {
      ctx.nodes[i].matrix_world = initial_matrices[i];
    }
  });

  const double ticks_per_frame = UFBXW_KTIME_SECOND / fps;
  Vector<ufbxw_ktime> times;
  times.reserve(int64_t(end) - start + 1);
  /* Depsgraph evaluation reads the subframe from the input scene. */
  scene.r.subframe = 0.0f;
  for (int frame = start; frame <= end; frame++) {
    times.append(std::llround(frame * ticks_per_frame));
    scene.r.cfra = frame;
    DEG_evaluate_on_framechange(ctx.depsgraph, float(frame));
    iterator.collect(true);
    for (TransformTrack &track : tracks) {
      const float4x4 local = track.bone ? export_bone_local_matrix(
                                              *track.bone,
                                              ctx.get_evaluated_object(track.object_index)->pose) :
                                          export_local_matrix(ctx, ctx.nodes[track.object_index]);
      const float3 &previous_rotation = track.samples.is_empty() ? track.initial.rotation :
                                                                   track.samples.last().rotation;
      track.samples.append(decompose_transform(local, &previous_rotation));
    }
  }

  ufbxw_scene_set_time_mode(ctx.fbx, UFBXW_TIME_MODE_CUSTOM);
  ufbxw_scene_set_custom_frame_rate(ctx.fbx, fps);
  const ufbxw_anim_stack stack = ufbxw_get_default_anim_stack(ctx.fbx);
  ufbxw_set_name(ctx.fbx, stack.id, scene.id.name + 2);
  ufbxw_anim_stack_set_time_range(ctx.fbx, stack, times.first(), times.last());
  ufbxw_anim_stack_set_reference_time_range(ctx.fbx, stack, times.first(), times.last());
  const ufbxw_anim_layer layer = ufbxw_get_default_anim_layer(ctx.fbx);
  for (const TransformTrack &track : tracks) {
    const ufbxw_node node = track.node;
    write_channel(ctx.fbx,
                  node,
                  layer,
                  track,
                  times,
                  &FbxNodeTransform::translation,
                  ufbxw_node_animate_translation);
    write_channel(ctx.fbx,
                  node,
                  layer,
                  track,
                  times,
                  &FbxNodeTransform::rotation,
                  ufbxw_node_animate_rotation,
                  RAD2DEG(1.0));
    write_channel(
        ctx.fbx, node, layer, track, times, &FbxNodeTransform::scale, ufbxw_node_animate_scaling);
  }
}

}  // namespace blender::io::fbx
