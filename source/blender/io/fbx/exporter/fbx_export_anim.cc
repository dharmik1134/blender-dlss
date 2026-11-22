/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_anim.hh"

#include <algorithm>
#include <cmath>

#include "BKE_camera.h"
#include "BKE_key.hh"
#include "BKE_lib_id.hh"
#include "BKE_scene.hh"
#include "BLI_listbase.hh"
#include "BLI_math_constants.hh"
#include "BLI_math_vector.hh"
#include "BLI_memory_utils.hh"
#include "DEG_depsgraph.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_camera_types.h"
#include "DNA_key_types.h"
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

struct CameraTrack {
  int64_t object_index;
  ufbxw_camera camera;
  Vector<float> focal_lengths;
  Vector<float> focus_distances;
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

static void write_camera_channel(ufbxw_scene *fbx,
                                 ufbxw_camera camera,
                                 ufbxw_anim_layer layer,
                                 const char *name,
                                 Span<ufbxw_ktime> times,
                                 Span<float> samples,
                                 double value_scale = 1.0)
{
  const double initial = ufbxw_get_real(fbx, camera.id, name);
  if (std::ranges::none_of(samples,
                           [initial](float value) { return std::abs(value - initial) > 1e-6; }))
  {
    return;
  }
  const ufbxw_anim_prop property = ufbxw_animate_prop(fbx, camera.id, name, layer);
  ufbxw_anim_set_default_value(fbx, property, 0, initial * value_scale);
  for (const int64_t i : times.index_range()) {
    ufbxw_anim_add_keyframe_real(
        fbx, property, times[i], samples[i] * value_scale, UFBXW_KEYFRAME_LINEAR);
  }
  ufbxw_anim_finish_keyframes(fbx, property);
}

static void sample_shape_channels(const Key &key,
                                  MutableSpan<FbxExportShape> channels,
                                  Vector<float> &weights)
{
  weights.resize(key.block.count());
  if (key.type == KEY_RELATIVE) {
    for (const auto [index, block] : key.block.enumerate()) {
      weights[index] = (block.flag & KEYBLOCK_MUTE) ? 0.0f : block.curval;
    }
  }
  else {
    BKE_key_evaluate_absolute_weights(key, weights);
  }
  for (FbxExportShape &shape : channels) {
    shape.samples.append(weights[shape.key_index]);
  }
}

static void write_shape_channels(ufbxw_scene *fbx,
                                 ufbxw_anim_layer layer,
                                 Span<ufbxw_ktime> times,
                                 Span<FbxExportShape> channels)
{
  for (const FbxExportShape &shape : channels) {
    const double initial = ufbxw_blend_channel_get_weight(fbx, shape.channel);
    if (std::ranges::none_of(
            shape.samples,
            [initial](float weight) { return std::abs(weight * 100.0 - initial) > 1e-4; }))
    {
      continue;
    }
    const auto write_weight = [&](ufbxw_anim_prop property) {
      for (const int64_t i : times.index_range()) {
        ufbxw_anim_add_keyframe_real(
            fbx, property, times[i], shape.samples[i] * 100.0, UFBXW_KEYFRAME_LINEAR);
      }
      ufbxw_anim_finish_keyframes(fbx, property);
    };
    write_weight(ufbxw_animate_prop(fbx, shape.channel.id, "DeformPercent", layer));
    if (shape.mesh_property.id) {
      /* Match the Python exporter by also keying the mesh property named after the shape. */
      const ufbxw_string name = ufbxw_get_name(fbx, shape.channel.id);
      write_weight(
          ufbxw_animate_prop_len(fbx, shape.mesh_property.id, name.data, name.length, layer));
    }
  }
}

void export_animation(FbxExportContext &ctx, FbxHierarchyIterator &iterator)
{
  Scene &scene = *DEG_get_input_scene(ctx.depsgraph);
  const int start = scene.r.sfra;
  const int end = scene.r.efra;
  const double fps = scene.frames_per_second();
  const double frame_step = ctx.params.animation_frame_step;
  if (start > end || fps <= 0.0 || frame_step <= 0.0 || !std::isfinite(frame_step)) {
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
    const float4x4 local = export_local_matrix(ctx, record);
    tracks.append({i, record.fnode, nullptr, decompose_transform(local), {}});
  }
  Vector<CameraTrack> camera_tracks;
  for (const auto item : ctx.cameras.items()) {
    camera_tracks.append({item.key, item.value, {}, {}});
  }
  if (tracks.is_empty() && camera_tracks.is_empty() && ctx.shape_channels.is_empty()) {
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
  const int64_t sample_count = int64_t((double(end) - start) / frame_step) + 1;
  Vector<ufbxw_ktime> times;
  times.reserve(sample_count);
  Vector<float> shape_weights;
  for (int64_t sample = 0; sample < sample_count; sample++) {
    const double frame = start + double(sample) * frame_step;
    times.append(std::llround(frame * ticks_per_frame));
    BKE_scene_frame_set(&scene, float(frame));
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
    for (CameraTrack &track : camera_tracks) {
      const Object &object = *ctx.get_evaluated_object(track.object_index);
      const Camera &camera = *id_cast<const Camera *>(object.data);
      track.focal_lengths.append(camera.lens);
      track.focus_distances.append(BKE_camera_object_dof_distance(&object));
    }
    for (auto item : ctx.shape_channels.items()) {
      const Key &key = *DEG_get_evaluated(ctx.depsgraph, item.key);
      sample_shape_channels(key, item.value, shape_weights);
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
  for (const Vector<FbxExportShape> &channels : ctx.shape_channels.values()) {
    write_shape_channels(ctx.fbx, layer, times, channels);
  }
  for (const CameraTrack &track : camera_tracks) {
    write_camera_channel(ctx.fbx, track.camera, layer, "FocalLength", times, track.focal_lengths);
    /* Match the Python exporter by multiplying animated focus distances by 1000. */
    write_camera_channel(
        ctx.fbx, track.camera, layer, "FocusDistance", times, track.focus_distances, 1000.0);
  }
  ctx.shape_channels.clear();
}

}  // namespace blender::io::fbx
