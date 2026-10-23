/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 */

#pragma once

#include "BLI_map.hh"

#include "GPU_descriptor_array.hh"
#include "GPU_ray_tracing.hh"

#include "DRW_gpu_wrapper.hh"
#include "draw_manager.hh"

#include "eevee_acceleration_structure_shared.hh"
#include "eevee_defines.hh"

namespace blender::eevee {

class Instance;

/* -------------------------------------------------------------------- */
/** \name AccelerationStructureModule
 * \{ */

class AccelerationStructureModule {
 private:
  class Instance &inst_;

  bool enabled_ = false;
  bool needs_update_ = false;

  gpu::TopLevelASPtr tlas_;
  Map<struct Mesh *, uint32_t> mesh_to_custom_index_;
  gpu::BufferDescriptorArray *normals_ = nullptr;
  gpu::BufferDescriptorArray *indices_ = nullptr;
  draw::StorageArrayBuffer<RayQueryMeshInfo> mesh_infos_ = {"EEVEE.ASMeshInfos"};
  draw::StorageArrayBuffer<uint> instance_id_to_resource_id_ = {"EEVEE.ASInstanceResourceIDs"};

 public:
  AccelerationStructureModule(Instance &inst) : inst_(inst) {};
  ~AccelerationStructureModule();

  void init();

  void begin_sync();
  void sync_object(const struct ObjectHandle &ob_handle);
  void end_sync();

  bool enabled() const
  {
    return enabled_;
  }

  gpu::TopLevelAS *tlas_get()
  {
    return tlas_.get();
  }

  template<typename PassType> void bind_resources(PassType &pass)
  {
    if (enabled_) {
      pass.bind_tlas(SCENE_TLAS_SLOT, tlas_.get());
      pass.bind_descriptor_array(NORMALS_BUFFERS_SLOT, normals_);
      pass.bind_descriptor_array(INDEX_BUFFERS_SLOT, indices_);
      pass.bind_ssbo(AS_MESH_INFO_BUF_SLOT, &mesh_infos_);
      pass.bind_ssbo(AS_INSTANCE_ID_MAP_BUF_SLOT, &instance_id_to_resource_id_);
      /** WORKAROUND: Use DRW_manager_get, since we can't use the Instance reference from here. */
      pass.bind_ssbo(AS_OBJECT_BOUNDS_BUF_SLOT, &DRW_manager_get()->bounds_buf.current());
    }
  }
};

/** \} */

}  // namespace blender::eevee
