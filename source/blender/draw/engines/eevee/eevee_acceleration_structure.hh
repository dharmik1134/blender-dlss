/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 */

#pragma once

#include "GPU_descriptor_array.hh"
#include "GPU_ray_tracing.hh"

#include "draw_pass.hh"

#include "eevee_defines.hh"

namespace blender::eevee {

using namespace draw;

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
  gpu::BufferDescriptorArray *normals = nullptr;

 public:
  AccelerationStructureModule(Instance &inst) : inst_(inst) {};
  ~AccelerationStructureModule();

  void init();

  void begin_sync();
  void sync_object(const ObjectRef &ob_ref);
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
      pass.bind_descriptor_array(NORMALS_BUFFERS_SLOT, normals);
    }
  }
};

/** \} */

}  // namespace blender::eevee
