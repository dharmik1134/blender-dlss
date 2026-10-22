/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 */

#include "GPU_capabilities.hh"

#include "draw_cache.hh"

#include "eevee_acceleration_structure.hh"
#include "eevee_acceleration_structure_shared.hh"
#include "eevee_instance.hh"

namespace blender::eevee {

/* -------------------------------------------------------------------- */
/** \name AccelerationStructureModule
 * \{ */

AccelerationStructureModule::~AccelerationStructureModule()
{
  GPU_buffer_descriptor_array_free(normals);
}

void AccelerationStructureModule::init()
{
  enabled_ = (inst_.scene->eevee.flag & SCE_EEVEE_HARDWARE_RAYTRACING) &&
             GPU_ray_query_support() && !inst_.is_baking();

  if (!enabled_) {
    tlas_ = nullptr;
    GPU_buffer_descriptor_array_free(normals);
  }
}

void AccelerationStructureModule::begin_sync()
{
  if (!enabled_) {
    return;
  }

  if (inst_.is_depsgraph_updated() || inst_.is_image_render) {
    needs_update_ = true;
    tlas_ = gpu::TopLevelASPtr(GPU_ray_tracing_tlas_alloc("EEVEE.SceneTLAS"));
    if (!normals) {
      normals = GPU_buffer_descriptor_array_create("EEVEE.NormalsDescriptorArray", 1024);
    }
    else {
      GPU_buffer_descriptor_array_clear(normals);
    }
  }
}

void AccelerationStructureModule::sync_object(const ObjectHandle &ob_handle)
{
  if (!needs_update_) {
    return;
  }

  Object *ob = ob_handle.object;

  RayQueryVisibilityMask mask = RAY_QUERY_VISIBILITY_NONE;
  SET_FLAG_FROM_TEST(mask, !(ob->visibility_flag & OB_HIDE_RAYCAST), RAY_QUERY_VISIBILITY_RAYCAST);

  if (mask == RAY_QUERY_VISIBILITY_NONE) {
    return;
  }

  if (gpu::BottomLevelAS *blas = DRW_cache_object_surface_blas_get(ob)) {
    for (int i : IndexRange(ob_handle.instances_count())) {
      tlas_->add_instance(*blas, ob_handle.object_to_world(i), next_custom_index, mask);
    }
    // TODO: GPU_buffer_descriptor_array_set(normals, next_custom_index, ?);
    next_custom_index++;
  }
}

void AccelerationStructureModule::end_sync()
{
  if (!needs_update_) {
    return;
  }

  tlas_->build();
  needs_update_ = false;
}

/** \} */

}  // namespace blender::eevee
