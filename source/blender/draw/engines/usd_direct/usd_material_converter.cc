/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_material_converter.hh"

#include "BKE_image.hh"
#include "BKE_lib_id.hh"
#include "BKE_material.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_runtime.hh"

#include "BLI_assert.hh"
#include "BLI_hash.hh"
#include "BLI_listbase.hh"
#include "BLI_map.hh"
#include "BLI_math_base.hh"
#include "BLI_path_utils.hh"
#include "BLI_set.hh"
#include "BLI_string.hh"
#include "BLI_threads.hh"
#include "BLI_vector.hh"

#include "CLG_log.h"
#include "DNA_image_types.h"
#include "DNA_material_types.h"
#include "DNA_node_types.h"
#include "GPU_context.hh"
#include "GPU_texture.hh"
#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"

#include "eevee_material.hh"
#include "eevee_shader.hh"
#include "usd_stage_eval.hh"
/* `<wingdi.h>`, pulled in by USD on Windows, defines macros that clash with
 * `workbench::ePipelineType`. */
#undef OPAQUE
#undef TRANSPARENT
#include "workbench_private.hh"

#include <pxr/usd/usd/prim.h>

#include <utility>

static CLG_LogRef LOG = {"draw.usd_direct"};

namespace blender::draw::usd_direct {

struct EEVEEMaterialRecord {
  GPUMaterial *gpu_material = nullptr;
  /* The shader compiled or failed; until then each sync asks for it again. */
  bool resolved = false;
};

namespace {

static bNodeSocket *node_input(bNode &node, const char *name)
{
  return bke::node_find_socket(node, SOCK_IN, UString(name));
}

static bNode *find_principled_node(bNodeTree &ntree)
{
  for (bNode *node : ntree.all_nodes()) {
    if (node->type_legacy == SH_NODE_BSDF_PRINCIPLED) {
      return node;
    }
  }
  return nullptr;
}

static float float_input_value(bNode &node, const char *name, const float fallback)
{
  const bNodeSocket *socket = node_input(node, name);
  if (socket == nullptr || socket->default_value == nullptr || socket->type != SOCK_FLOAT) {
    return fallback;
  }
  return static_cast<const bNodeSocketValueFloat *>(socket->default_value)->value;
}

static float3 color_input_value(bNode &node, const char *name, const float3 &fallback)
{
  const bNodeSocket *socket = node_input(node, name);
  if (socket == nullptr || socket->default_value == nullptr || socket->type != SOCK_RGBA) {
    return fallback;
  }
  const float *value = static_cast<const bNodeSocketValueRGBA *>(socket->default_value)->value;
  return float3(value[0], value[1], value[2]);
}

/**
 * First node upstream of \a socket (breadth first through the node inputs) that matches
 * \a predicate, or null.
 */
static bNode *find_upstream_node(bNodeTree &ntree,
                                 const bNodeSocket *socket,
                                 const FunctionRef<bool(const bNode &)> predicate)
{
  Vector<const bNodeSocket *> pending = {socket};
  Set<const bNode *> visited;
  while (!pending.is_empty()) {
    const bNodeSocket *input = pending.pop_last();
    for (bNodeLink &link : ntree.links) {
      if (link.tosock != input) {
        continue;
      }
      bNode *from = link.fromnode;
      if (predicate(*from)) {
        return from;
      }
      if (!visited.add(from)) {
        continue;
      }
      for (const bNodeSocket *from_input : from->input_sockets()) {
        pending.append(from_input);
      }
    }
  }
  return nullptr;
}

static bool socket_is_linked(const bNodeTree &ntree, const bNodeSocket *socket)
{
  for (const bNodeLink &link : ntree.links) {
    if (link.tosock == socket) {
      return true;
    }
  }
  return false;
}

static blender::Image *find_upstream_image(bNodeTree &ntree,
                                           bNode &principled,
                                           const char *principled_input_name)
{
  const bNode *texture = find_upstream_node(
      ntree, node_input(principled, principled_input_name), [](const bNode &node) {
        return node.type_legacy == SH_NODE_TEX_IMAGE && node.id != nullptr;
      });
  return texture == nullptr ? nullptr : reinterpret_cast<blender::Image *>(texture->id);
}

static std::string image_identifier(const blender::Image &image)
{
  return image.filepath[0] != '\0' ? std::string(image.filepath) : std::string(image.id.name + 2);
}

static gpu::Texture *create_texture_from_image(blender::Image *image, const char *texture_name)
{
  void *lock = nullptr;
  ImBuf *ibuf = BKE_image_acquire_ibuf(image, nullptr, &lock);
  if (ibuf == nullptr) {
    return nullptr;
  }

  const bool can_upload = BLI_thread_is_main() && GPU_context_active_get() != nullptr;
  BLI_assert_msg(can_upload, "USD Direct texture GPU upload must run on the main GPU thread");
  gpu::Texture *texture = nullptr;
  if (can_upload) {
    texture = IMB_create_gpu_texture(texture_name,
                                     ibuf,
                                     GPUTextureCreateFlags::EnableMipmaps |
                                         GPUTextureCreateFlags::LimitSize |
                                         GPUTextureCreateFlags::Premultiplied);
  }
  BKE_image_release_ibuf(image, ibuf, lock);
  return texture;
}

static bool material_uses_base_color_texture_alpha_for_opacity(const MaterialData &material_data)
{
  return material_data.has_loaded_base_color_texture() &&
         material_data.uses_base_color_alpha_for_opacity;
}

/** Append the images that \a ntree references to \a r_images. */
static void collect_images(bNodeTree &ntree, Vector<blender::Image *> &r_images)
{
  for (bNode *node : ntree.all_nodes()) {
    if (node->type_legacy == SH_NODE_TEX_IMAGE && node->id != nullptr) {
      blender::Image *image = reinterpret_cast<blender::Image *>(node->id);
      if (!r_images.contains(image)) {
        r_images.append(image);
      }
    }
  }
}

struct MaterialCacheEntry {
  MaterialData data;
  int ref_count = 0;
  int last_used_frame = 0;
};

static Map<MaterialCacheKey, MaterialCacheEntry *> &material_cache_entries()
{
  static Map<MaterialCacheKey, MaterialCacheEntry *> entries;
  return entries;
}

static void discard_material_entry(MaterialCacheEntry *entry)
{
  delete entry;
}

static bool material_cache_entry_is_stale(const MaterialCacheEntry &entry, const int current_frame)
{
  if (current_frame < 0 || entry.last_used_frame < 0) {
    return false;
  }
  if (current_frame < entry.last_used_frame) {
    return false;
  }

  const int64_t frame_age = int64_t(current_frame) - int64_t(entry.last_used_frame);
  return frame_age >= material_cache_stale_frame_threshold;
}

static std::string normalized_material_stage_filepath(const StringRef stage_filepath,
                                                      const StringRef blend_basepath)
{
  char path[FILE_MAX];
  stage_filepath.copy_bytes_truncated(path);

  char basepath[FILE_MAX];
  blend_basepath.copy_bytes_truncated(basepath);

  BLI_path_abs(path, basepath);
  if (path[0] != '\0' && !BLI_path_is_abs_from_cwd(path)) {
    BLI_path_abs_from_cwd(path);
  }

  BLI_assert_msg(path[0] == '\0' || BLI_path_is_abs_from_cwd(path),
                 "MaterialCacheKey stage filepath must be absolute");
  return std::string(path);
}

static void assert_main_thread()
{
  BLI_assert_msg(BLI_thread_is_main(), "USD Direct material cache must mutate on main thread");
}

}  // namespace

MaterialCacheKey::MaterialCacheKey(const StringRef stage_filepath, const StringRef material_path)
    : MaterialCacheKey(stage_filepath, "", material_path)
{
}

MaterialCacheKey::MaterialCacheKey(const StringRef stage_filepath,
                                   const StringRef blend_basepath,
                                   const StringRef material_path)
    : absolute_stage_filepath(normalized_material_stage_filepath(stage_filepath, blend_basepath)),
      material_path(material_path)
{
}

uint64_t MaterialCacheKey::hash() const
{
  return get_default_hash(absolute_stage_filepath, material_path);
}

MaterialData::MaterialData(MaterialData &&other) noexcept
{
  *this = std::move(other);
}

MaterialData &MaterialData::operator=(MaterialData &&other) noexcept
{
  if (this == &other) {
    return *this;
  }

  this->reset_base_color_texture();
  this->reset_normal_texture();
  this->reset_eevee_material();
  this->reset_material();

  has_preview_surface = other.has_preview_surface;
  base_color = other.base_color;
  opacity = other.opacity;
  metallic = other.metallic;
  roughness = other.roughness;
  has_opacity_threshold = other.has_opacity_threshold;
  opacity_threshold = other.opacity_threshold;
  uses_base_color_alpha_for_opacity = other.uses_base_color_alpha_for_opacity;
  has_base_color_texture = other.has_base_color_texture;
  base_color_texture_path = std::move(other.base_color_texture_path);
  base_color_texture = other.base_color_texture;
  other.base_color_texture = nullptr;
  has_normal_texture = other.has_normal_texture;
  normal_texture_path = std::move(other.normal_texture_path);
  normal_texture = other.normal_texture;
  other.normal_texture = nullptr;
  material = other.material;
  other.material = nullptr;
  images = std::move(other.images);
  other.images.clear();
  eevee_record = other.eevee_record;
  other.eevee_record = nullptr;

  return *this;
}

MaterialData::~MaterialData()
{
  this->reset_eevee_material();
  this->reset_material();
  this->reset_normal_texture();
  this->reset_base_color_texture();
}

bool MaterialData::has_loaded_base_color_texture() const
{
  return base_color_texture != nullptr;
}

bool MaterialData::has_loaded_normal_texture() const
{
  return normal_texture != nullptr;
}

gpu::Texture *MaterialData::release_base_color_texture()
{
  gpu::Texture *texture = base_color_texture;
  base_color_texture = nullptr;
  return texture;
}

gpu::Texture *MaterialData::release_normal_texture()
{
  gpu::Texture *texture = normal_texture;
  normal_texture = nullptr;
  return texture;
}

void MaterialData::reset_base_color_texture(gpu::Texture *texture)
{
  if (base_color_texture != nullptr && base_color_texture != texture) {
    GPU_texture_free(base_color_texture);
  }
  base_color_texture = texture;
}

void MaterialData::reset_normal_texture(gpu::Texture *texture)
{
  if (normal_texture != nullptr && normal_texture != texture) {
    GPU_texture_free(normal_texture);
  }
  normal_texture = texture;
}

void MaterialData::reset_eevee_material() const
{
  delete eevee_record;
  eevee_record = nullptr;
}

void MaterialData::reset_material()
{
  if (material != nullptr) {
    BKE_id_free(nullptr, material);
    material = nullptr;
  }
  for (blender::Image *image : images) {
    BKE_id_free(nullptr, image);
  }
  images.clear();
}

bool WorkbenchMaterialData::has_base_color_texture() const
{
  return base_color_texture != nullptr;
}

bool WorkbenchMaterialData::is_transparent() const
{
  workbench::Material material;
  material.base_color = base_color;
  material.packed_data = packed_data;
  return material.is_transparent();
}

MaterialData *material_cache_get_or_create(const MaterialCacheKey &key,
                                           const FunctionRef<MaterialData()> create_fn)
{
  assert_main_thread();

  Map<MaterialCacheKey, MaterialCacheEntry *> &entries = material_cache_entries();
  if (MaterialCacheEntry **entry_ptr = entries.lookup_ptr(key)) {
    MaterialCacheEntry *entry = *entry_ptr;
    BLI_assert(entry != nullptr);
    entry->ref_count++;
    return &entry->data;
  }

  MaterialData data = create_fn ? create_fn() : MaterialData();

  MaterialCacheEntry *entry = new MaterialCacheEntry();
  entry->data = std::move(data);
  entry->ref_count = 1;
  entries.add(key, entry);
  return &entry->data;
}

void material_cache_release(const MaterialCacheKey &key)
{
  assert_main_thread();

  MaterialCacheEntry **entry_ptr = material_cache_entries().lookup_ptr(key);
  if (entry_ptr == nullptr || *entry_ptr == nullptr) {
    CLOG_WARN(&LOG,
              "USD Direct material cache release ignored for unknown stage '%s', material '%s'",
              key.absolute_stage_filepath.c_str(),
              key.material_path.c_str());
    return;
  }

  MaterialCacheEntry *entry = *entry_ptr;
  if (entry->ref_count <= 0) {
    entry->ref_count = 0;
    CLOG_WARN(
        &LOG,
        "USD Direct material cache release ignored for unreferenced stage '%s', material '%s'",
        key.absolute_stage_filepath.c_str(),
        key.material_path.c_str());
    return;
  }

  entry->ref_count--;
}

void material_cache_mark_used(const MaterialCacheKey &key, const int current_frame)
{
  assert_main_thread();
  if (current_frame < 0) {
    return;
  }
  if (MaterialCacheEntry **entry_ptr = material_cache_entries().lookup_ptr(key)) {
    MaterialCacheEntry *entry = *entry_ptr;
    if (entry != nullptr) {
      entry->last_used_frame = current_frame;
    }
  }
}

int material_cache_evict_stale(const int current_frame)
{
  assert_main_thread();

  Vector<MaterialCacheKey> keys_to_remove;
  for (const Map<MaterialCacheKey, MaterialCacheEntry *>::Item item :
       material_cache_entries().items())
  {
    const MaterialCacheEntry *entry = item.value;
    if (entry == nullptr || entry->ref_count > 0) {
      continue;
    }
    if (!material_cache_entry_is_stale(*entry, current_frame)) {
      continue;
    }
    keys_to_remove.append(item.key);
  }

  for (const MaterialCacheKey &key : keys_to_remove) {
    MaterialCacheEntry *entry = material_cache_entries().pop(key);
    CLOG_INFO(&LOG,
              "Evicting stale USD Direct material cache entry for stage '%s', material '%s', "
              "last used frame %d, current frame %d",
              key.absolute_stage_filepath.c_str(),
              key.material_path.c_str(),
              entry != nullptr ? entry->last_used_frame : -1,
              current_frame);
    discard_material_entry(entry);
  }

  return keys_to_remove.size();
}

void material_cache_invalidate_stage(const StringRef absolute_stage_filepath)
{
  assert_main_thread();

  const std::string normalized_stage_path = normalized_material_stage_filepath(
      absolute_stage_filepath, "");
  Vector<MaterialCacheKey> keys_to_remove;
  for (const Map<MaterialCacheKey, MaterialCacheEntry *>::Item item :
       material_cache_entries().items())
  {
    const MaterialCacheEntry *entry = item.value;
    if (StringRef(item.key.absolute_stage_filepath) != normalized_stage_path) {
      continue;
    }
    if (entry != nullptr && entry->ref_count > 0) {
      continue;
    }
    keys_to_remove.append(item.key);
  }

  for (const MaterialCacheKey &key : keys_to_remove) {
    discard_material_entry(material_cache_entries().pop(key));
  }
}

int material_cache_invalidate_material(const StringRef absolute_stage_filepath,
                                       const StringRef material_path)
{
  assert_main_thread();

  if (material_path.is_empty()) {
    return 0;
  }

  const MaterialCacheKey key(absolute_stage_filepath, material_path);
  MaterialCacheEntry **entry_ptr = material_cache_entries().lookup_ptr(key);
  if (entry_ptr == nullptr || *entry_ptr == nullptr) {
    return 0;
  }
  if ((*entry_ptr)->ref_count > 0) {
    /* Still referenced by a live scene draw instance: leave it so unrelated scenes keep their
     * material. The next reschedule releases and rebuilds it. */
    return 0;
  }

  discard_material_entry(material_cache_entries().pop(key));
  return 1;
}

void material_cache_clear()
{
  assert_main_thread();
  for (MutableMapItem<MaterialCacheKey, MaterialCacheEntry *> item :
       material_cache_entries().items())
  {
    discard_material_entry(item.value);
    item.value = nullptr;
  }
  material_cache_entries().clear();
}

void material_cache_clear_for_tests()
{
  material_cache_clear();
}

void USDMaterialConverter::initialize() {}

MaterialData USDMaterialConverter::convert(const pxr::UsdPrim &material_prim)
{
  MaterialData result;

  io::usd::USDImportParams params = {};
  params.import_usd_preview = true;
  blender::Material *material = io::usd::build_preview_material_nomain(material_prim, params);
  if (material == nullptr) {
    return result;
  }

  bNodeTree *ntree = material->nodetree;
  bNode *principled = ntree != nullptr ? find_principled_node(*ntree) : nullptr;
  if (principled == nullptr) {
    BKE_id_free(nullptr, material);
    return result;
  }

  /* The geometry batch holds a single UV set, the mesh's active one, as the default UV
   * attribute. Read that one instead of the primvar the UV reader names. */
  for (bNode &node : ntree->nodes) {
    if (node.type_legacy == SH_NODE_UVMAP) {
      static_cast<NodeShaderUVMap *>(node.storage)->uv_map[0] = '\0';
    }
  }

  result.material = material;
  collect_images(*ntree, result.images);
  result.has_preview_surface = true;
  result.base_color = color_input_value(*principled, "Base Color", result.base_color);
  result.metallic = float_input_value(*principled, "Metallic", result.metallic);
  result.roughness = float_input_value(*principled, "Roughness", result.roughness);
  result.opacity = float_input_value(*principled, "Alpha", 1.0f) *
                   (1.0f - float_input_value(*principled, "Transmission Weight", 0.0f));

  const bNodeSocket *alpha_socket = node_input(*principled, "Alpha");
  const bool alpha_linked = socket_is_linked(*ntree, alpha_socket);
  if (const bNode *less_than = find_upstream_node(*ntree,
                                                  alpha_socket,
                                                  [](const bNode &node) {
                                                    return node.type_legacy == SH_NODE_MATH &&
                                                           node.custom1 == NODE_MATH_LESS_THAN;
                                                  }))
  {
    result.has_opacity_threshold = true;
    result.opacity_threshold = float_input_value(
        const_cast<bNode &>(*less_than), "Value_001", 0.0f);
  }

  blender::Image *base_color_image = find_upstream_image(*ntree, *principled, "Base Color");
  blender::Image *normal_image = find_upstream_image(*ntree, *principled, "Normal");
  blender::Image *alpha_image = alpha_linked ? find_upstream_image(*ntree, *principled, "Alpha") :
                                               nullptr;
  result.uses_base_color_alpha_for_opacity = base_color_image != nullptr &&
                                             base_color_image == alpha_image;

  /* EEVEE draws USD materials opaque: there is no sorted transparent path yet. */
  material->a = 1.0f;
  material->surface_render_method = MA_SURFACE_METHOD_DEFERRED;
  material->blend_flag |= MA_BL_TRANSPARENT_SHADOW;
  if (alpha_linked) {
    material->blend_method = MA_BM_CLIP;
    material->alpha_threshold = result.has_opacity_threshold ? result.opacity_threshold : 0.1f;
  }
  else if (result.has_opacity_threshold) {
    material->alpha_threshold = result.opacity_threshold;
  }

  if (base_color_image != nullptr) {
    result.has_base_color_texture = true;
    result.base_color_texture_path = image_identifier(*base_color_image);
    result.reset_base_color_texture(
        create_texture_from_image(base_color_image, "USD Direct Base Color Texture"));
  }
  if (normal_image != nullptr) {
    result.has_normal_texture = true;
    result.normal_texture_path = image_identifier(*normal_image);
    result.reset_normal_texture(
        create_texture_from_image(normal_image, "USD Direct Normal Map Texture"));
  }

  return result;
}

WorkbenchMaterialData usd_direct_workbench_material_from_data(const MaterialData &material_data)
{
  WorkbenchMaterialData result;
  result.base_color = material_data.base_color;
  result.packed_data = workbench::Material::pack_data(0.0f, 0.4f, 1.0f);
  if (material_data.has_loaded_base_color_texture()) {
    result.base_color_texture = material_data.base_color_texture;
    result.base_color_texture_alpha_cutoff = material_uses_base_color_texture_alpha_for_opacity(
        material_data);
  }
  return result;
}

GPUMaterial *usd_direct_eevee_material_from_data(const MaterialData &material_data)
{
  if (!material_data.has_preview_surface || material_data.material == nullptr) {
    return usd_direct_default_eevee_material();
  }

  if (material_data.eevee_record == nullptr) {
    material_data.eevee_record = new EEVEEMaterialRecord();
  }
  EEVEEMaterialRecord &record = *material_data.eevee_record;
  if (!record.resolved) {
    /* Asynchronous compilation reports QUEUED first: draw the default material meanwhile. */
    GPUMaterial *gpu_material = eevee::ShaderModule::module_get()->material_shader_get(
        material_data.material,
        material_data.material->nodetree,
        eevee::MAT_PIPE_DEFERRED,
        eevee::MAT_GEOM_MESH,
        false,
        nullptr);
    const GPUMaterialStatus status = gpu_material != nullptr ? GPU_material_status(gpu_material) :
                                                               GPU_MAT_FAILED;
    if (status != GPU_MAT_QUEUED) {
      record.resolved = true;
      record.gpu_material = status == GPU_MAT_SUCCESS ? gpu_material : nullptr;
    }
  }

  if (material_data.eevee_record->gpu_material != nullptr) {
    return material_data.eevee_record->gpu_material;
  }
  return usd_direct_default_eevee_material();
}

bool usd_direct_eevee_material_is_compiling(const MaterialData &material_data)
{
  return material_data.eevee_record != nullptr && !material_data.eevee_record->resolved;
}

GPUMaterial *usd_direct_default_eevee_material()
{
  blender::Material *default_surface = BKE_material_default_surface();
  if (default_surface == nullptr) {
    return nullptr;
  }

  return eevee::ShaderModule::module_get()->material_shader_get(default_surface,
                                                                default_surface->nodetree,
                                                                eevee::MAT_PIPE_DEFERRED,
                                                                eevee::MAT_GEOM_MESH,
                                                                false,
                                                                nullptr);
}

void usd_direct_eevee_material_cache_clear_for_tests()
{
  /* Cache entries are owned by MaterialData. */
}

}  // namespace blender::draw::usd_direct
