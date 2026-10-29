/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_function_ref.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include <pxr/pxr.h>

#include <cstdint>
#include <string>

namespace blender {
struct GPUMaterial;
}

namespace blender::gpu {
class Texture;
}

PXR_NAMESPACE_OPEN_SCOPE
class UsdPrim;
PXR_NAMESPACE_CLOSE_SCOPE

namespace blender {
struct Image;
struct Material;
}  // namespace blender

namespace blender::draw::usd_direct {

struct EEVEEMaterialRecord;

/**
 * A USD material as built by io/usd: the Principled node tree EEVEE shades with, the images the
 * tree references, and the values and textures Workbench and the caches read from it.
 */
struct MaterialData {
  bool has_preview_surface = false;
  float3 base_color = float3(0.8f);
  float opacity = 1.0f;
  float metallic = 0.0f;
  float roughness = 0.5f;
  bool has_opacity_threshold = false;
  float opacity_threshold = 0.0f;
  /** The alpha of the base color texture drives the opacity. */
  bool uses_base_color_alpha_for_opacity = false;

  bool has_base_color_texture = false;
  /** Identifier of the base color image: its file path, or its name for packaged images. */
  std::string base_color_texture_path;
  gpu::Texture *base_color_texture = nullptr;
  bool has_normal_texture = false;
  std::string normal_texture_path;
  gpu::Texture *normal_texture = nullptr;

  /** Material built by io/usd, not in any Main. Null when there is no preview surface. */
  blender::Material *material = nullptr;
  /** Images referenced by #material, which this owns. */
  Vector<blender::Image *> images;
  mutable EEVEEMaterialRecord *eevee_record = nullptr;

  MaterialData() = default;
  MaterialData(const MaterialData &other) = delete;
  MaterialData &operator=(const MaterialData &other) = delete;
  MaterialData(MaterialData &&other) noexcept;
  MaterialData &operator=(MaterialData &&other) noexcept;
  ~MaterialData();

  bool has_loaded_base_color_texture() const;
  bool has_loaded_normal_texture() const;
  gpu::Texture *release_base_color_texture();
  gpu::Texture *release_normal_texture();
  void reset_base_color_texture(gpu::Texture *texture = nullptr);
  void reset_normal_texture(gpu::Texture *texture = nullptr);
  void reset_eevee_material() const;
  /** Free #material and #images. */
  void reset_material();
};

struct WorkbenchMaterialData {
  float3 base_color = float3(0.8f);
  uint32_t packed_data = 0;
  gpu::Texture *base_color_texture = nullptr;
  bool base_color_texture_alpha_cutoff = false;

  bool has_base_color_texture() const;
  bool is_transparent() const;
};

struct MaterialCacheKey {
  std::string absolute_stage_filepath;
  std::string material_path;

  MaterialCacheKey() = default;
  MaterialCacheKey(StringRef stage_filepath, StringRef material_path);
  MaterialCacheKey(StringRef stage_filepath, StringRef blend_basepath, StringRef material_path);

  uint64_t hash() const;

  friend bool operator==(const MaterialCacheKey &a, const MaterialCacheKey &b)
  {
    return a.absolute_stage_filepath == b.absolute_stage_filepath &&
           a.material_path == b.material_path;
  }

  friend bool operator!=(const MaterialCacheKey &a, const MaterialCacheKey &b)
  {
    return !(a == b);
  }
};

class USDMaterialConverter {
 public:
  USDMaterialConverter() = default;
  ~USDMaterialConverter() = default;

  void initialize();
  /**
   * Build the material for the Material prim \a material_prim with io/usd and read its values
   * from the node tree. Creates the Workbench textures, so it needs the main thread with an
   * active GPU context to load them. Returns data without a preview surface when the prim has
   * none.
   */
  MaterialData convert(const pxr::UsdPrim &material_prim);
};

WorkbenchMaterialData usd_direct_workbench_material_from_data(const MaterialData &material_data);
/**
 * The EEVEE material of \a material_data, or the default material while its shader is still
 * compiling or when it failed. A compiling shader is asked for again on the next call.
 */
GPUMaterial *usd_direct_eevee_material_from_data(const MaterialData &material_data);
/** Whether the EEVEE shader of \a material_data was requested and is still compiling. */
bool usd_direct_eevee_material_is_compiling(const MaterialData &material_data);
GPUMaterial *usd_direct_default_eevee_material();
void usd_direct_eevee_material_cache_clear_for_tests();

static constexpr int material_cache_stale_frame_threshold = 60;

MaterialData *material_cache_get_or_create(const MaterialCacheKey &key,
                                           FunctionRef<MaterialData()> create_fn);
void material_cache_release(const MaterialCacheKey &key);
void material_cache_mark_used(const MaterialCacheKey &key, int current_frame);
int material_cache_evict_stale(int current_frame);
void material_cache_invalidate_stage(StringRef absolute_stage_filepath);
/**
 * Invalidate a single unreferenced material cache entry keyed by stage path and material prim
 * path.
 *
 * Leaves referenced entries and entries for other materials/stages intact. Returns the number of
 * entries removed (0 or 1). No-op when the material path is empty.
 */
int material_cache_invalidate_material(StringRef absolute_stage_filepath, StringRef material_path);

/**
 * Free every material-cache entry. Called at process shutdown and by tests for isolation; the
 * caller must be on the main thread.
 */
void material_cache_clear();
void material_cache_clear_for_tests();

}  // namespace blender::draw::usd_direct
