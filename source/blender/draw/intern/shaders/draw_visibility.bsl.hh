/* SPDX-FileCopyrightText: 2022-2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw
 *
 * Compute visibility of each resource bounds for a given view, and (for resources that draw
 * meshlets) the visibility of each of their meshlets against the meshlet's own bounds.
 */

/* TODO(fclem): This could be augmented by a 2 pass occlusion culling system. */

#pragma once

#include "draw_intersect.bsl.hh"

namespace draw {

struct Visibility {
  [[storage(0, read)]] ObjectBounds (&bounds_buf)[];
  [[storage(1, read_write)]] uint (&visibility_buf)[];
  [[storage(2, read)]] DrawMeshlet (&meshlet_buf)[];
  [[storage(3, read)]] MeshletInstance (&meshlet_instance_buf)[];
  /** Model matrices; bound for a future per-meshlet world transform, unused by the full-span cull.
   */
  [[storage(4, read)]] ObjectMatrices (&matrix_buf)[];
  [[storage(5, read_write)]] uint (&meshlet_visibility_buf)[];

  [[push_constant]] int resource_len;
  [[push_constant]] int view_len;
  [[push_constant]] int visibility_word_per_draw;
  /** Number of registered `MeshletInstance` this frame; the per-instance cull's grid. */
  [[push_constant]] int instance_len;

  void mask_visibility_bit(const uint3 global_id,
                           const uint3 local_id,
                           const uint3 workgroup_id,
                           uint view_id)
  {
    if (view_len > 1) {
      uint index = global_id.x * uint(visibility_word_per_draw) + (view_id / 32u);
      visibility_buf[index] &= ~(1u << (view_id & 31u));
    }
    else {
      atomicAnd(visibility_buf[workgroup_id.x], ~(1u << local_id.x));
    }
  }

  void mask_meshlet_bit(const uint bit_index)
  {
    atomicAnd(meshlet_visibility_buf[bit_index / 32u], ~(1u << (bit_index % 32u)));
  }
};

/**
 * Cull one meshlet for a single view against its own bounds. \a meshlet carries the quantized
 * object-space AABB; \a object's `bounding_corners` are the world-space box those bounds decode
 * against (a full-span meshlet decodes to the resource's world AABB, so its model matrix needs no
 * separate application). Returns true if the meshlet intersects the view.
 */
bool meshlet_visible_in_view(const DrawMeshlet &meshlet,
                             const ObjectBounds &object,
                             const ViewCulling &culling,
                             uint view_id)
{
  if (culling.get(view_id).bound_sphere.w == -1.0f) {
    /* View disabled. */
    return false;
  }

  float3 box_min, box_max;
  drw_meshlet_bounds_unpack(
      meshlet.packed_bounds, object.bounding_min(), object.bounding_max(), box_min, box_max);

  /* World-space bounding sphere; the radius is the half-diagonal of the decoded box. */
  float3 center = (box_min + box_max) * 0.5f;
  float radius = length((box_max - box_min) * 0.5f);
  Sphere world_sphere = shape_sphere(center, radius);
  if (culling.intersect_view(world_sphere, view_id) == false) {
    return false;
  }

  /* World-space oriented box, tested with the same routine as the per-resource box. */
  IsectBox box = isect_box_setup(box_min,
                                 float3(box_max.x - box_min.x, 0.0f, 0.0f),
                                 float3(0.0f, box_max.y - box_min.y, 0.0f),
                                 float3(0.0f, 0.0f, box_max.z - box_min.z));
  if (culling.intersect_view(box, view_id) == false) {
    return false;
  }

  return true;
}

[[compute, local_size(DRW_VISIBILITY_GROUP_SIZE)]]
void visibility([[resource_table]] Visibility &srt,
                [[resource_table]] const ViewCulling &culling,
                [[global_invocation_id]] const uint3 global_id,
                [[local_invocation_id]] const uint3 local_id,
                [[work_group_id]] const uint3 workgroup_id)
{
  /* Per-resource cull: one bit per resource per view. Threads `[0, resource_len)` run it; the
   * command-gen reads these to skip whole resources, and the multi-view path uses them directly.
   */
  if (int(global_id.x) < srt.resource_len) {
    const uint resource_id = global_id.x;
    ObjectBounds bounds = srt.bounds_buf[resource_id];
    bool bounds_valid = drw_bounds_are_valid(bounds);

    IsectBox box;
    Sphere bounding_sphere;
    Sphere inscribed_sphere;
    if (bounds_valid) {
      box = isect_box_setup(bounds.bounding_corners[0].xyz,
                            bounds.bounding_corners[1].xyz,
                            bounds.bounding_corners[2].xyz,
                            bounds.bounding_corners[3].xyz);
      bounding_sphere = shape_sphere(bounds.bounding_sphere.xyz, bounds.bounding_sphere.w);
      inscribed_sphere = shape_sphere(bounds.bounding_sphere.xyz, bounds.inner_sphere_radius());
    }

    for (uint view_id = 0u; view_id < uint(srt.view_len); view_id++) {
      bool cull_resource = false;
      if (culling.get(view_id).bound_sphere.w == -1.0f) {
        /* View disabled. */
        cull_resource = true;
      }
      else if (bounds_valid) {
        if (culling.intersect_view(inscribed_sphere, view_id) == false) {
          if (culling.intersect_view(bounding_sphere, view_id) == false ||
              culling.intersect_view(box, view_id) == false)
          {
            cull_resource = true;
          }
        }
      }

      if (cull_resource) {
        srt.mask_visibility_bit(global_id, local_id, workgroup_id, view_id);
      }
    }
  }

  /* Per-instance cull: each `MeshletInstance` culls its own meshlet against its resource's
   * world-space bounds. For the current full-span meshlets this matches the per-resource verdict
   * above, but the bit is per-instance, so a multi-material object (one resource, several
   * batches) culls its materials independently. Threads `[0, instance_len)` run it. */
  if (int(global_id.x) < srt.instance_len) {
    const uint instance_id = global_id.x;
    MeshletInstance instance = srt.meshlet_instance_buf[instance_id];
    const uint resource_id = instance.resource_id;
    const uint meshlet_id = instance.meshlet_id;

    ObjectBounds bounds = srt.bounds_buf[resource_id];
    if (drw_bounds_are_valid(bounds) == false) {
      /* Invalid bounds: keep the instance visible — a safe cull keeps what it cannot exclude. */
      return;
    }

    DrawMeshlet meshlet = srt.meshlet_buf[meshlet_id];
    if (meshlet.vertex_count == 0) {
      /* Empty meshlet: it draws nothing, keep its bit visible. */
      return;
    }

    for (uint view_id = 0u; view_id < uint(srt.view_len); view_id++) {
      if (meshlet_visible_in_view(meshlet, bounds, culling, view_id) == false) {
        srt.mask_meshlet_bit(instance_id);
      }
    }
  }
}

PipelineCompute visibility_compute(visibility);

}  // namespace draw
