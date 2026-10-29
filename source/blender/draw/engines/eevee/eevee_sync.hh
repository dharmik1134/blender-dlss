/* SPDX-FileCopyrightText: 2021 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 *
 * Structures to identify unique data blocks. The keys are unique so we are able to
 * match ids across frame updates.
 */

#pragma once

#include "BKE_duplilist.hh"
#include "BLI_function_ref.hh"
#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_span.hh"
#include "BLI_vector.hh"
#include "DNA_modifier_types.h"
#include "DNA_object_types.h"
#include "DRW_render.hh"

#include "draw_handle.hh"

#include <cstdint>

struct GPUMaterial;
struct Scene;

namespace blender::draw {
class Manager;
}

namespace blender::eevee {

using namespace draw;

class Instance;

struct SurfaceProvider {
  virtual uint64_t content_revision_for_scene(const Scene * /*scene*/) const
  {
    return 0;
  }
  virtual bool prepare_scene_for_draw(Scene * /*scene*/)
  {
    return false;
  }
  virtual void sync_and_draw(draw::Manager &manager, Instance &instance) = 0;
  virtual ~SurfaceProvider() = default;
};

void register_surface_provider(SurfaceProvider *provider);
void unregister_surface_provider(SurfaceProvider *provider);
Vector<SurfaceProvider *> surface_providers_snapshot();

enum eExternalMeshPass : uint32_t {
  EXTERNAL_MESH_PASS_NONE = 0u,
  EXTERNAL_MESH_PASS_DEFERRED_PREPASS = (1u << 0u),
  EXTERNAL_MESH_PASS_DEFERRED_SHADING = (1u << 1u),
  EXTERNAL_MESH_PASS_FORWARD_PREPASS = (1u << 2u),
  EXTERNAL_MESH_PASS_FORWARD_OPAQUE = (1u << 3u),
  EXTERNAL_MESH_PASS_FORWARD_TRANSPARENT = (1u << 4u),
  EXTERNAL_MESH_PASS_SHADOW = (1u << 5u),
};

uint32_t external_mesh_passes_from_material(GPUMaterial *material);

/* -------------------------------------------------------------------- */
/** \name Sync Module
 *
 * \{ */

struct BaseHandle {
  const uint recalc = 0;
};

struct ObjectHandle : ObjectRef, BaseHandle {
  const ResourceHandleRange res_handle;

  ObjectHandle(const ObjectRef &ob_ref,
               const ResourceHandleRange &res_handle,
               uint recalc,
               uint sub_key = 0)
      : ObjectRef(ob_ref, sub_key), BaseHandle{recalc}, res_handle(res_handle) {};
};

struct WorldHandle : public BaseHandle {};

struct Material;
struct MaterialPass;

class SyncModule {
 private:
  Instance &inst_;

 public:
  SyncModule(Instance &inst) : inst_(inst) {};
  ~SyncModule() {};

  ObjectHandle sync_object(const ObjectRef &ob_ref,
                           const ResourceHandleRange &res_handle,
                           uint sub_key = 0);

  void sync_mesh(const ObjectRef &ob_ref);
  bool sync_sculpt(const ObjectRef &ob_ref);
  void sync_pointcloud(const ObjectRef &ob_ref);
  void sync_volume(const ObjectRef &ob_ref);
  void sync_curves(const ObjectRef &ob_ref,
                   struct HairParticleInfo const *hair_particle = nullptr);

 private:
  void sync_common_passes(const Material &material,
                          FunctionRef<void(const MaterialPass &)> sync_cb);
  void sync_volume_passes(const ObjectHandle &ob_handle,
                          const Material &material,
                          FunctionRef<void(const MaterialPass &, int)> sync_cb);
  void sync_alpha_blended_passes(const ObjectHandle &ob_handle,
                                 const Material &material,
                                 FunctionRef<void(const MaterialPass &, int)> sync_cb);

  void sync_common(const ObjectHandle &ob_handle,
                   Span<Material *> materials,
                   Span<GPUMaterial *> gpu_materials);
};

struct HairParticleInfo {
  ModifierData &md;
  ParticleSystem &psys;
  uint recalc_flags;
  uint sub_key;
};

using HairHandleCallback = FunctionRef<void(const HairParticleInfo &)>;
void foreach_hair_particle(Instance &inst, ObjectRef &ob_ref, HairHandleCallback callback);

void external_draw_to_gbuffer_passes(Instance &instance,
                                     GPUMaterial *material,
                                     draw::Batch *batch,
                                     ResourceHandleRange handle_range);
void external_draw_to_mesh_passes(Instance &instance,
                                  GPUMaterial *material,
                                  draw::Batch *batch,
                                  ResourceHandleRange handle_range,
                                  float sorting_value,
                                  uint32_t pass_mask = ~0u,
                                  bool has_motion = false);
bool external_motion_blur_enabled(const Instance &instance);
void external_sync_motion(Instance &instance,
                          ResourceHandle handle,
                          const float4x4 &current_transform,
                          const float4x4 &previous_transform,
                          const float4x4 &next_transform,
                          Span<float3> previous_positions = {},
                          Span<float3> next_positions = {});
float external_sorting_value_from_center(Instance &instance, const float3 &center);
Scene *external_scene_get(Instance &instance);

/** \} */

}  // namespace blender::eevee
