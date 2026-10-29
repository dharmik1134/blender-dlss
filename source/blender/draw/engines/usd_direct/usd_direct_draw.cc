/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_direct_draw.hh"

#include "usd_direct_source.hh"

#include "BLI_listbase.hh"
#include "BLI_math_matrix.hh"
#include "BLI_path_utils.hh"
#include "BLI_set.hh"
#include "BLI_string.hh"

#include "BKE_collection.hh"
#include "BKE_global.hh"
#include "BKE_idprop.hh"
#include "BKE_lib_id.hh"
#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_tree_update.hh"
#include "BKE_object.hh"
#include "BKE_object_types.hh"
#include "BKE_scene.hh"

#include "CLG_log.h"

#include "DNA_cachefile_types.h"
#include "DNA_collection_types.h"
#include "DNA_layer_types.h"
#include "DNA_material_types.h"
#include "DNA_node_types.h"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"
#include "DNA_windowmanager_types.h"

#include "DEG_depsgraph_query.hh"

#include "WM_api.hh"

#include "DRW_render.hh"
#include "draw_manager.hh"

#include "usd_direct_system.hh"
#include "usd_material_converter.hh"
#include "usd_resource_cache.hh"
#include "usd_time_mapping.hh"

#include "eevee_sync.hh"

#include "GPU_material.hh"

#include "MEM_guardedalloc.h"

#include <limits>
#include <utility>

#ifdef WITH_USD
#  include <pxr/usd/sdf/path.h>
#  include <pxr/usd/usd/stage.h>
#  include <pxr/usd/usdShade/material.h>

#  include "usd.hh"
#endif

namespace blender::draw::usd_direct {

static CLG_LogRef LOG = {"draw.usd_direct"};

static int current_frame_for_scene(const Scene *scene)
{
  return scene ? scene->r.cfra : 0;
}

static double current_scene_frame_for_scene(const Scene *scene)
{
  return scene ? double(BKE_scene_ctime_get(scene)) : 0.0;
}

static pxr::UsdTimeCode usd_time_code_for_stage_record(const StageRecord &record,
                                                       const Scene *scene)
{
  return usd_time_code_for_frame(
      record.stage_time_metadata, record.time_mapping, current_scene_frame_for_scene(scene));
}

static GeometryCacheKey usd_stage_record_key(const StringRef stage_filepath,
                                             const StringRef blend_basepath,
                                             const StringRef prim_path_filter)
{
  return GeometryCacheKey(
      stage_filepath, blend_basepath, prim_path_filter, pxr::UsdTimeCode::Default(), "");
}

static bool stage_record_key_matches(const StageRecord &record,
                                     const StringRef absolute_stage_filepath,
                                     const StringRef prim_path_filter)
{
  return StringRef(record.stage_key.absolute_stage_filepath) == absolute_stage_filepath &&
         StringRef(record.stage_key.prim_path_filter) == prim_path_filter;
}

static MotionShutter motion_shutter_for_scene(const Scene *scene)
{
  if (scene == nullptr || (scene->r.mode & R_MBLUR) == 0 || scene->r.motion_blur_shutter <= 0.0f) {
    return {0.0, 0.0};
  }

  const double shutter = double(scene->r.motion_blur_shutter);
  switch (scene->r.motion_blur_position) {
    case SCE_MB_START:
      return {0.0, shutter};
    case SCE_MB_END:
      return {-shutter, 0.0};
    case SCE_MB_CENTER:
    default:
      return {-shutter * 0.5, shutter * 0.5};
  }
}

const char *blend_basepath_for_scene(const Scene *scene)
{
  if (scene == nullptr) {
    return "";
  }
  if (scene->id.lib != nullptr) {
    return BKE_main_blendfile_path_from_library(*scene->id.lib);
  }
  if (G_MAIN != nullptr) {
    return BKE_main_blendfile_path_from_global();
  }
  return "";
}

static float4x4 collection_instance_transform_for_object(const Object *object)
{
  if (object == nullptr || object->instance_collection == nullptr) {
    return float4x4::identity();
  }

  float3 instance_offset(object->instance_collection->instance_offset);
  instance_offset = -instance_offset;
  float4x4 offset = math::from_location<float4x4>(instance_offset);
  return object->object_to_world() * offset;
}

static bool ensure_stage_time_metadata_for_record(StageRecord &record)
{
  if (record.stage_time_metadata_valid) {
    return true;
  }
#ifdef WITH_USD
  if (record.stage_key.absolute_stage_filepath.empty()) {
    record.stage_time_metadata = {};
    record.stage_time_metadata_valid = true;
    return false;
  }
  const UsdStageLease lease(record.stage_key.absolute_stage_filepath);
  if (!lease.stage()) {
    record.stage_time_metadata = {};
    record.stage_time_metadata_valid = true;
    return false;
  }
  record.stage_time_metadata = io::usd::read_stage_metadata(lease.stage());
  record.stage_time_metadata_valid = true;
  return true;
#else
  record.stage_time_metadata = {};
  record.stage_time_metadata_valid = true;
  return false;
#endif
}

static void add_main_notifier(const uint type, void *reference)
{
  if (G_MAIN == nullptr) {
    return;
  }
  WM_main_add_notifier(type, reference);
}

static Scene *original_scene_for_key(Scene *scene)
{
  if (scene == nullptr) {
    return nullptr;
  }
  return DEG_get_original(scene);
}

static const Scene *original_scene_for_key(const Scene *scene)
{
  if (scene == nullptr) {
    return nullptr;
  }
  return DEG_get_original(scene);
}

static int prim_count_to_int(const size_t count)
{
  const size_t max_count = size_t(std::numeric_limits<int>::max());
  return count > max_count ? std::numeric_limits<int>::max() : int(count);
}

static size_t unique_prim_count(const Span<MeshData> meshes, const Span<BoundsData> bounds)
{
  Set<std::string> prim_paths;
  size_t anonymous_prims = 0;
  auto count_prim_path = [&](const std::string &prim_path) {
    if (prim_path.empty()) {
      anonymous_prims++;
    }
    else {
      prim_paths.add(prim_path);
    }
  };

  for (const MeshData &mesh : meshes) {
    count_prim_path(mesh.prim_path);
  }
  for (const BoundsData &bound : bounds) {
    count_prim_path(bound.prim_path);
  }

  return prim_paths.size() + anonymous_prims;
}

USDPerFrameDispatchRoute usd_per_frame_dispatch_route_for_flags(const uint32_t animation_flags)
{
  if (animation_flags == USD_PRIM_ANIMATION_STATIC) {
    return USDPerFrameDispatchRoute::None;
  }
  if ((animation_flags & USD_PRIM_ANIMATION_TOPOLOGY) != 0) {
    return USDPerFrameDispatchRoute::Async;
  }
  if ((animation_flags & (USD_PRIM_ANIMATION_XFORM | USD_PRIM_ANIMATION_POINTS |
                          USD_PRIM_ANIMATION_INSTANCER | USD_PRIM_ANIMATION_SKEL_DEFORMED)) != 0)
  {
    return USDPerFrameDispatchRoute::Sync;
  }
  return USDPerFrameDispatchRoute::None;
}

pxr::UsdTimeCode usd_geometry_cache_time_code_for_animation(const uint32_t animation_flags,
                                                            const pxr::UsdTimeCode time_code)
{
  if (animation_flags == USD_PRIM_ANIMATION_STATIC) {
    return pxr::UsdTimeCode::Default();
  }
  return time_code;
}

GeometryCacheKey usd_geometry_cache_key_for_mesh(const StringRef stage_filepath,
                                                 const StringRef blend_basepath,
                                                 const StringRef prim_path_filter,
                                                 const pxr::UsdTimeCode time_code,
                                                 const MeshData &mesh)
{
  return GeometryCacheKey(
      stage_filepath,
      blend_basepath,
      prim_path_filter,
      usd_geometry_cache_time_code_for_animation(mesh.animation_flags, time_code),
      mesh.prim_path);
}

/** Status of a Collection instance record belongs to its source's importer, not the scene. */
static bke::CollectionImportRuntime *record_importer_runtime(const StageRecord &record)
{
  const Collection *collection = record.placement.source.collection;
  if (!record.is_collection_instance || collection == nullptr || collection->importer == nullptr) {
    return nullptr;
  }
  return collection->importer->runtime;
}

static void set_record_error_state(Scene *scene, const StageRecord &record, const int error_state)
{
  bke::CollectionImportRuntime *runtime = record_importer_runtime(record);
  if (runtime != nullptr && runtime->error_state != error_state) {
    runtime->error_state = short(error_state);
    add_main_notifier(NC_SCENE, scene);
    add_main_notifier(NC_SPACE | ND_SPACE_VIEW3D, nullptr);
  }
}

static void set_record_load_status(Scene *scene,
                                   const StageRecord &record,
                                   const int load_state,
                                   const size_t loaded_prims,
                                   const size_t total_prims)
{
  bke::CollectionImportRuntime *runtime = record_importer_runtime(record);
  const int loaded = prim_count_to_int(loaded_prims);
  const int total = prim_count_to_int(total_prims);
  if (runtime != nullptr && (runtime->load_state != load_state ||
                             runtime->loaded_prims != loaded || runtime->total_prims != total))
  {
    runtime->load_state = load_state;
    runtime->loaded_prims = loaded;
    runtime->total_prims = total;
    add_main_notifier(NC_SCENE, scene);
    add_main_notifier(NC_SPACE | ND_SPACE_VIEW3D, nullptr);
  }
}

struct DrawCallbackData {
  draw::Batch *batch = nullptr;
  ResourceHandleRange handle_range;
  const workbench::MaterialTexture *texture = nullptr;
  int material_index = 0;
};

static void draw_mesh_pass_callback(workbench::MeshPass &mesh_pass, void *user_data)
{
  DrawCallbackData &data = *static_cast<DrawCallbackData *>(user_data);
  mesh_pass.get_subpass(workbench::eGeometryType::MESH, data.texture)
      .draw(data.batch, data.handle_range, data.material_index);
}

static Span<float4x4> transforms_for_bounds(const BoundsData &bounds)
{
  if (!bounds.instance_transforms.is_empty()) {
    return bounds.instance_transforms.as_span();
  }
  return Span<float4x4>(&bounds.transform, 1);
}

static Span<float4x4> stage_transforms_for_mesh(const StageRecord &record,
                                                const MeshData &mesh,
                                                Vector<float4x4> &r_transforms)
{
  const Span<float4x4> source = transforms_for_mesh(mesh);
  if (!record.is_collection_instance || source.is_empty()) {
    return source;
  }

  r_transforms.clear();
  r_transforms.reserve(source.size());
  for (const float4x4 &transform : source) {
    r_transforms.append(record.collection_instance_transform * transform);
  }
  return r_transforms.as_span();
}

static Span<float4x4> stage_transforms_for_bounds(const StageRecord &record,
                                                  const BoundsData &bounds,
                                                  Vector<float4x4> &r_transforms)
{
  const Span<float4x4> source = transforms_for_bounds(bounds);
  if (!record.is_collection_instance || source.is_empty()) {
    return source;
  }

  r_transforms.clear();
  r_transforms.reserve(source.size());
  for (const float4x4 &transform : source) {
    r_transforms.append(record.collection_instance_transform * transform);
  }
  return r_transforms.as_span();
}

static Span<float4x4> transforms_for_bounds_instance(const BoundsDrawInstance &bounds)
{
  if (!bounds.instance_transforms.is_empty()) {
    return bounds.instance_transforms.as_span();
  }
  return Span<float4x4>(&bounds.transform, 1);
}

static float4x4 bounds_box_matrix(const float4x4 &transform,
                                  const float3 &center,
                                  const float3 &half_extent)
{
  float4x4 bounds_transform = math::from_scale<float4x4>(half_extent);
  bounds_transform.location() = center;
  return transform * bounds_transform;
}

static float4 usd_direct_bounds_color()
{
  return float4(0.12f, 0.78f, 1.0f, 1.0f);
}

static MaterialData &material_data_for_draw_instance(DrawInstance &draw_inst)
{
  if (draw_inst.has_material_cache_reference && draw_inst.cached_material_data != nullptr) {
    return *draw_inst.cached_material_data;
  }
  return draw_inst.material_data;
}

static void copy_scalar_material_data(const MaterialData &source,
                                      const bool geometry_has_uv,
                                      MaterialData &r_material_data)
{
  r_material_data.has_preview_surface = source.has_preview_surface;
  r_material_data.base_color = source.base_color;
  r_material_data.opacity = source.opacity;
  r_material_data.metallic = source.metallic;
  r_material_data.roughness = source.roughness;
  r_material_data.has_opacity_threshold = source.has_opacity_threshold;
  r_material_data.opacity_threshold = source.opacity_threshold;
  r_material_data.uses_base_color_alpha_for_opacity = source.uses_base_color_alpha_for_opacity;

  /* Geometry without UVs cannot sample the textures, so it is shaded with a copy of the material
   * without its texture lookups: the inputs they fed fall back to their socket values. */
  if (geometry_has_uv || source.material == nullptr || source.material->nodetree == nullptr ||
      (!source.has_base_color_texture && !source.has_normal_texture))
  {
    return;
  }
  Material *material = reinterpret_cast<Material *>(BKE_id_copy_ex(
      nullptr,
      &source.material->id,
      nullptr,
      LIB_ID_CREATE_NO_MAIN | LIB_ID_CREATE_NO_USER_REFCOUNT | LIB_ID_COPY_NO_ANIMDATA));
  if (material == nullptr) {
    return;
  }
  bNodeTree &ntree = *material->nodetree;
  Vector<bNode *> texture_nodes;
  for (bNode &node : ntree.nodes) {
    if (ELEM(node.type_legacy,
             SH_NODE_TEX_IMAGE,
             SH_NODE_NORMAL_MAP,
             SH_NODE_UVMAP,
             SH_NODE_ATTRIBUTE))
    {
      texture_nodes.append(&node);
    }
  }
  for (bNode *node : texture_nodes) {
    bke::node_remove_node(nullptr, ntree, *node, false);
  }
  BKE_ntree_update_without_main(ntree);
  /* Without a texture behind the alpha there is nothing to clip. */
  bool alpha_linked = false;
  for (const bNodeLink &link : ntree.links) {
    if (link.tonode->type_legacy == SH_NODE_BSDF_PRINCIPLED &&
        STREQ(link.tosock->identifier, "Alpha"))
    {
      alpha_linked = true;
    }
  }
  if (material->blend_method == MA_BM_CLIP && !alpha_linked) {
    material->blend_method = MA_BM_SOLID;
  }
  /* The images stay owned by the source material data. */
  r_material_data.material = material;
}

static MaterialData &material_data_for_geometry(DrawInstance &draw_inst)
{
  MaterialData &material_data = material_data_for_draw_instance(draw_inst);
  if (draw_inst.geometry == nullptr || draw_inst.geometry->has_uv ||
      (!material_data.has_loaded_base_color_texture() &&
       !material_data.has_loaded_normal_texture()))
  {
    return material_data;
  }

  if (draw_inst.has_material_cache_reference) {
    return draw_inst.material_data;
  }

  return material_data;
}

static const char *motion_diagnostic_message(const GeometryMotionDiagnostic diagnostic)
{
  switch (diagnostic) {
    case GeometryMotionDiagnostic::None:
      return "";
    case GeometryMotionDiagnostic::AuthoredVelocityMissing:
      return "has no authored velocities; using derived vertex motion when position samples allow";
    case GeometryMotionDiagnostic::AuthoredVelocitySizeMismatch:
      return "has authored velocities with a mismatched element count; vertex motion disabled";
    case GeometryMotionDiagnostic::AuthoredAccelerationSizeMismatch:
      return "has authored accelerations with a mismatched element count; acceleration ignored";
    case GeometryMotionDiagnostic::SparsePositionSamples:
      return "has insufficient position samples for derived vertex motion";
    case GeometryMotionDiagnostic::TopologyMismatch:
      return "changes topology across motion samples; vertex motion disabled";
  }
  return "";
}

static void log_motion_diagnostic(DrawInstance &draw_inst)
{
  if (draw_inst.geometry == nullptr || draw_inst.geometry->motion_diagnostic_logged ||
      draw_inst.geometry->motion_diagnostic == GeometryMotionDiagnostic::None)
  {
    return;
  }
  const char *message = motion_diagnostic_message(draw_inst.geometry->motion_diagnostic);
  if (message[0] == '\0') {
    return;
  }
  const std::string &prim_path = draw_inst.geometry_key.prim_path;
  CLOG_WARN(&LOG,
            "USD Direct Viewport: prim '%s' %s",
            prim_path.empty() ? "<unknown>" : prim_path.c_str(),
            message);
  draw_inst.geometry->motion_diagnostic_logged = true;
}

static bool draw_instance_has_vertex_motion(const DrawInstance &draw_inst)
{
  if (draw_inst.geometry == nullptr) {
    return false;
  }
  return !draw_inst.geometry->previous_positions.is_empty() &&
         draw_inst.geometry->previous_positions.size() ==
             draw_inst.geometry->next_positions.size() &&
         draw_inst.geometry->previous_positions.size() == draw_inst.geometry->vertex_count;
}

static bool draw_instance_has_transform_motion(const DrawInstance &draw_inst)
{
  if (!draw_inst.has_transform_motion) {
    return false;
  }
  if (draw_inst.instance_transforms.is_empty()) {
    return true;
  }
  return draw_inst.previous_instance_transforms.size() == draw_inst.instance_transforms.size() &&
         draw_inst.next_instance_transforms.size() == draw_inst.instance_transforms.size();
}

static bool draw_instance_has_eevee_motion(const DrawInstance &draw_inst)
{
  return draw_instance_has_transform_motion(draw_inst) ||
         draw_instance_has_vertex_motion(draw_inst);
}

static workbench::Material workbench_material_from_data(const WorkbenchMaterialData &material_data)
{
  workbench::Material material(material_data.base_color);
  material.packed_data = material_data.packed_data;
  return material;
}

static workbench::MaterialTexture workbench_texture_from_data(
    MaterialData &material_data, const WorkbenchMaterialData &workbench_material_data)
{
  workbench::MaterialTexture texture;
  texture.name = "USD Direct Base Color Texture";
  texture.gpu.texture = material_data.base_color_texture;
  texture.gpu.tile_mapping = nullptr;
  texture.alpha_cutoff = workbench_material_data.base_color_texture_alpha_cutoff;
  return texture;
}

static Span<float4x4> transforms_for_draw_instance(const DrawInstance &draw_inst)
{
  if (!draw_inst.instance_transforms.is_empty()) {
    return Span<float4x4>(draw_inst.instance_transforms.data(),
                          draw_inst.instance_transforms.size());
  }
  return Span<float4x4>(&draw_inst.transform, 1);
}

static int transform_count_for_draw_instance(const DrawInstance &draw_inst)
{
  return int(transforms_for_draw_instance(draw_inst).size());
}

static int transform_count_for_mesh(const MeshData &mesh)
{
  return int(transforms_for_mesh(mesh).size());
}

static std::string async_owner_path_for_draw_instance(const DrawInstance &draw_inst)
{
  return draw_inst.async_update_prim_path.empty() ? draw_inst.geometry_key.prim_path :
                                                    draw_inst.async_update_prim_path;
}

static std::string async_owner_path_for_mesh(const MeshData &mesh)
{
  return mesh.async_update_prim_path.empty() ? mesh.prim_path : mesh.async_update_prim_path;
}

static void set_instance_transforms(DrawInstance &draw_inst, const Span<float4x4> transforms)
{
  if (transforms.is_empty()) {
    draw_inst.transform = float4x4::identity();
    draw_inst.instance_transforms.clear();
    return;
  }

  draw_inst.transform = transforms.first();
  draw_inst.instance_transforms.clear();
  if (transforms.size() > 1) {
    draw_inst.instance_transforms.extend(transforms.data(), transforms.size());
  }
}

static bool draw_instance_was_sampled_at_time(const DrawInstance &draw_inst,
                                              const pxr::UsdTimeCode time_code)
{
  return draw_inst.last_sampled_time_code_valid && draw_inst.last_sampled_time_code == time_code;
}

static void mark_draw_instance_sampled_time(DrawInstance &draw_inst,
                                            const pxr::UsdTimeCode time_code)
{
  draw_inst.last_sampled_time_code = time_code;
  draw_inst.last_sampled_time_code_valid = true;
}

static bool draw_instance_transforms_match(const DrawInstance &draw_inst,
                                           const Span<float4x4> transforms)
{
  const Span<float4x4> current = transforms_for_draw_instance(draw_inst);
  if (current.size() != transforms.size()) {
    return false;
  }
  for (const int i : current.index_range()) {
    if (current[i] != transforms[i]) {
      return false;
    }
  }
  return true;
}

static void set_transform_motion(DrawInstance &draw_inst, const MeshData &mesh)
{
  draw_inst.animation_flags = mesh.animation_flags;
  draw_inst.async_update_prim_path = mesh.async_update_prim_path.empty() ?
                                         mesh.prim_path :
                                         mesh.async_update_prim_path;
  draw_inst.has_transform_motion = mesh.has_transform_motion;
  draw_inst.previous_transform = mesh.previous_transform;
  draw_inst.next_transform = mesh.next_transform;
  draw_inst.previous_instance_transforms.clear();
  draw_inst.next_instance_transforms.clear();
  if (mesh.has_transform_motion && !mesh.instance_transforms.is_empty()) {
    draw_inst.previous_instance_transforms.extend(mesh.previous_instance_transforms.data(),
                                                  mesh.previous_instance_transforms.size());
    draw_inst.next_instance_transforms.extend(mesh.next_instance_transforms.data(),
                                              mesh.next_instance_transforms.size());
  }
}

static void set_transform_motion(DrawInstance &draw_inst,
                                 const MeshData &mesh,
                                 const StageRecord &record)
{
  set_transform_motion(draw_inst, mesh);
  if (!record.is_collection_instance) {
    return;
  }

  draw_inst.previous_transform = record.collection_instance_transform *
                                 draw_inst.previous_transform;
  draw_inst.next_transform = record.collection_instance_transform * draw_inst.next_transform;
  for (float4x4 &transform : draw_inst.previous_instance_transforms) {
    transform = record.collection_instance_transform * transform;
  }
  for (float4x4 &transform : draw_inst.next_instance_transforms) {
    transform = record.collection_instance_transform * transform;
  }
}

static void set_mesh_transforms_and_motion(DrawInstance &draw_inst,
                                           const StageRecord &record,
                                           const MeshData &mesh)
{
  Vector<float4x4> transformed_transforms;
  set_instance_transforms(draw_inst,
                          stage_transforms_for_mesh(record, mesh, transformed_transforms));
  set_transform_motion(draw_inst, mesh, record);
}

static void apply_transform_delta_to_stage_record(StageRecord &record,
                                                  const float4x4 &transform_delta)
{
  for (DrawInstance &draw_inst : record.draw_instances) {
    draw_inst.transform = transform_delta * draw_inst.transform;
    for (float4x4 &transform : draw_inst.instance_transforms) {
      transform = transform_delta * transform;
    }
    draw_inst.previous_transform = transform_delta * draw_inst.previous_transform;
    draw_inst.next_transform = transform_delta * draw_inst.next_transform;
    for (float4x4 &transform : draw_inst.previous_instance_transforms) {
      transform = transform_delta * transform;
    }
    for (float4x4 &transform : draw_inst.next_instance_transforms) {
      transform = transform_delta * transform;
    }
  }

  for (BoundsDrawInstance &bounds_inst : record.bounds_instances) {
    bounds_inst.transform = transform_delta * bounds_inst.transform;
    for (float4x4 &transform : bounds_inst.instance_transforms) {
      transform = transform_delta * transform;
    }
  }
}

static bool resource_handles_are_contiguous(const ResourceHandle previous,
                                            const ResourceHandle next)
{
  return previous.has_inverted_handedness() == next.has_inverted_handedness() &&
         next.index() == previous.index() + 1;
}

static void append_resource_handle_range(draw::Manager &manager,
                                         Vector<ResourceHandleRange> &ranges,
                                         ResourceHandle &range_start,
                                         uint &range_len)
{
  if (range_len == 0) {
    return;
  }
  ranges.append(manager.resource_handle_range(range_start, range_len));
  range_start = ResourceHandle();
  range_len = 0;
}

static Vector<ResourceHandleRange> group_resource_handles(draw::Manager &manager,
                                                          const Span<ResourceHandle> handles)
{
  Vector<ResourceHandleRange> ranges;
  ResourceHandle range_start;
  ResourceHandle previous;
  uint range_len = 0;

  for (const ResourceHandle handle : handles) {
    if (!handle.is_valid()) {
      append_resource_handle_range(manager, ranges, range_start, range_len);
      previous = ResourceHandle();
      continue;
    }

    if (range_len == 0) {
      range_start = handle;
      previous = handle;
      range_len = 1;
      continue;
    }

    if (resource_handles_are_contiguous(previous, handle)) {
      previous = handle;
      range_len++;
      continue;
    }

    append_resource_handle_range(manager, ranges, range_start, range_len);
    range_start = handle;
    previous = handle;
    range_len = 1;
  }

  append_resource_handle_range(manager, ranges, range_start, range_len);
  return ranges;
}

static Vector<ResourceHandle> resource_handles_for_draw_instance(draw::Manager &manager,
                                                                 DrawInstance &draw_inst,
                                                                 const bool use_bounds)
{
  Vector<ResourceHandle> handles;
  if (use_bounds && draw_inst.geometry->bounds_valid) {
    for (const float4x4 &transform : transforms_for_draw_instance(draw_inst)) {
      handles.append(manager.resource_handle(
          transform, draw_inst.geometry->bounds_center, draw_inst.geometry->bounds_half_extent));
    }
    return handles;
  }

  if (use_bounds && !draw_inst.geometry->missing_bounds_warning_logged) {
    const std::string &prim_path = draw_inst.geometry_key.prim_path;
    CLOG_WARN(&LOG,
              "USD Direct Viewport: prim '%s' has no valid bounds; drawing without frustum "
              "culling",
              prim_path.empty() ? "<unknown>" : prim_path.c_str());
    draw_inst.geometry->missing_bounds_warning_logged = true;
  }
  for (const float4x4 &transform : transforms_for_draw_instance(draw_inst)) {
    handles.append(manager.resource_handle(transform));
  }
  return handles;
}

static Vector<ResourceHandleRange> resource_handle_ranges_for_draw_instance(
    draw::Manager &manager, DrawInstance &draw_inst, const bool use_bounds)
{
  const Vector<ResourceHandle> handles = resource_handles_for_draw_instance(
      manager, draw_inst, use_bounds);
  return group_resource_handles(manager, Span<ResourceHandle>(handles.data(), handles.size()));
}

static void submit_resource_handle_ranges_for_draw_instance(
    draw::Manager &manager,
    DrawInstance &draw_inst,
    const bool use_bounds,
    const FunctionRef<void(ResourceHandleRange)> fn)
{
  for (const ResourceHandleRange range :
       resource_handle_ranges_for_draw_instance(manager, draw_inst, use_bounds))
  {
    fn(range);
  }
}

static const float4x4 &previous_transform_for_draw_instance(const DrawInstance &draw_inst,
                                                            const int index)
{
  if (draw_instance_has_transform_motion(draw_inst) && !draw_inst.instance_transforms.is_empty()) {
    return draw_inst.previous_instance_transforms[index];
  }
  if (draw_instance_has_transform_motion(draw_inst)) {
    return draw_inst.previous_transform;
  }
  return transforms_for_draw_instance(draw_inst)[index];
}

static const float4x4 &next_transform_for_draw_instance(const DrawInstance &draw_inst,
                                                        const int index)
{
  if (draw_instance_has_transform_motion(draw_inst) && !draw_inst.instance_transforms.is_empty()) {
    return draw_inst.next_instance_transforms[index];
  }
  if (draw_instance_has_transform_motion(draw_inst)) {
    return draw_inst.next_transform;
  }
  return transforms_for_draw_instance(draw_inst)[index];
}

static void submit_eevee_motion_for_handles(eevee::Instance &instance,
                                            DrawInstance &draw_inst,
                                            const Span<ResourceHandle> handles)
{
  if (!draw_instance_has_eevee_motion(draw_inst) || handles.is_empty()) {
    return;
  }

  const Span<float4x4> transforms = transforms_for_draw_instance(draw_inst);
  const Span<float3> previous_positions = draw_instance_has_vertex_motion(draw_inst) ?
                                              draw_inst.geometry->previous_positions.as_span() :
                                              Span<float3>();
  const Span<float3> next_positions = draw_instance_has_vertex_motion(draw_inst) ?
                                          draw_inst.geometry->next_positions.as_span() :
                                          Span<float3>();
  const int count = math::min(int(handles.size()), int(transforms.size()));
  for (const int i : IndexRange(count)) {
    eevee::external_sync_motion(instance,
                                handles[i],
                                transforms[i],
                                previous_transform_for_draw_instance(draw_inst, i),
                                next_transform_for_draw_instance(draw_inst, i),
                                previous_positions,
                                next_positions);
  }
}

static void release_draw_instance_resources(DrawInstance &draw_inst)
{
  if (draw_inst.geometry != nullptr) {
    geometry_cache_release(draw_inst.geometry_key);
    draw_inst.geometry = nullptr;
  }
  if (draw_inst.has_material_cache_reference) {
    material_cache_release(draw_inst.material_key);
    draw_inst.cached_material_data = nullptr;
    draw_inst.has_material_cache_reference = false;
  }
}

USDDirectDraw::~USDDirectDraw()
{
  clear();
}

StageRecord *USDDirectDraw::collection_instance_stage_record_for_placement(
    Scene *scene, SceneCache &cache, const USDPlacementKey &placement)
{
  const Object *object = placement.owner;
  const Collection *collection = placement.source.collection;
  if (scene == nullptr || collection == nullptr || collection->importer == nullptr) {
    return nullptr;
  }
  if (object != nullptr &&
      (object->type != OB_EMPTY || (object->transflag & OB_DUPLICOLLECTION) == 0 ||
       object->instance_collection != collection))
  {
    return nullptr;
  }

  const CollectionImport *importer = collection->importer;
  char abs_stage_path[FILE_MAX];
  if (!usd_collection_importer_stage_filepath(scene, importer, abs_stage_path)) {
    return nullptr;
  }

  const StringRefNull stage_path_ref(abs_stage_path);
  const StringRefNull prim_path_ref(usd_collection_importer_prim_path(importer));
  /* No prim selected (e.g. the user cleared the Stage Prim field with X): nothing should draw.
   * Returning nullptr leaves this Empty out of the live-owner set, so any existing record is
   * released by the cleanup pass rather than reloaded with an empty filter (which would fall back
   * to the stage's default prim and keep drawing). */
  if (prim_path_ref.is_empty()) {
    return nullptr;
  }
  const GeometryCacheKey stage_key = usd_stage_record_key(stage_path_ref, "", prim_path_ref);
  const USDTimeMappingConfig time_mapping = object != nullptr ?
                                                usd_time_mapping_config_for_collection_instance(
                                                    importer, object, scene->frames_per_second()) :
                                                usd_time_mapping_config_for_importer(
                                                    importer, scene->frames_per_second());
  const int purpose_bits = usd_import_purpose_bits_from_properties(importer);
  const int draw_mode = importer->draw_mode;
  const float4x4 placement_transform = collection_instance_transform_for_object(object);
  /* The importer's Scale and unit conversion apply on top of the placement. Until the stage
   * metadata arrives the unit scale reads as 1; the later change is applied as a delta like any
   * other placement move. */
  auto root_transform = [&](const StageRecord *record) {
    const double meters_per_unit = record != nullptr && record->stage_time_metadata_valid ?
                                       record->stage_time_metadata.meters_per_unit :
                                       1.0;
    return placement_transform *
           math::from_scale<float4x4>(
               float3(usd_collection_importer_root_scale(importer, meters_per_unit)));
  };

  /* Find this Empty's record by owner alone (not by prim filter): an Empty instances exactly
   * one stage, so when its importer's prim/file changes we must update the same record rather
   * than spawn a second one keyed on the new prim (which would leave the old one drawing). */
  StageRecord *record = nullptr;
  for (StageRecord &existing : cache.stage_records) {
    if (existing.is_collection_instance && existing.placement == placement) {
      record = &existing;
      break;
    }
  }
  if (record == nullptr) {
    StageRecord new_record;
    new_record.stage_key = stage_key;
    new_record.time_mapping = time_mapping;
    new_record.placement = placement;
    new_record.collection_instance_transform = root_transform(nullptr);
    new_record.is_collection_instance = true;
    new_record.purpose_bits = purpose_bits;
    new_record.draw_mode = draw_mode;
    new_record.dirty = true;
    cache.stage_records.append(std::move(new_record));
    return &cache.stage_records.last();
  }

  const bool reload_required = !stage_record_key_matches(*record,
                                                         stage_key.absolute_stage_filepath,
                                                         stage_key.prim_path_filter) ||
                               record->purpose_bits != purpose_bits ||
                               record->draw_mode != draw_mode;
  if (reload_required) {
    release_stage_record(*record);
    record->stage_key = stage_key;
    record->purpose_bits = purpose_bits;
    record->draw_mode = draw_mode;
    record->stage_time_metadata = {};
    record->stage_time_metadata_valid = false;
    record->dirty = true;
    record->logged_failure = false;
  }
  /* Publish the stage units for the importer panel. */
  if (bke::CollectionImportRuntime *runtime = importer->runtime) {
    const double meters_per_unit = record->stage_time_metadata_valid ?
                                       record->stage_time_metadata.meters_per_unit :
                                   reload_required ? 0.0 :
                                                     runtime->meters_per_unit;
    if (runtime->meters_per_unit != meters_per_unit) {
      runtime->meters_per_unit = meters_per_unit;
      add_main_notifier(NC_SPACE | ND_SPACE_PROPERTIES, nullptr);
    }
  }

  const float4x4 instance_transform = root_transform(record);
  if (reload_required) {
    record->collection_instance_transform = instance_transform;
  }
  else if (record->collection_instance_transform != instance_transform) {
    if (!record->dirty) {
      bool invert_success = false;
      const float4x4 previous_transform_inv = math::invert(record->collection_instance_transform,
                                                           invert_success);
      if (invert_success) {
        const float4x4 transform_delta = instance_transform * previous_transform_inv;
        apply_transform_delta_to_stage_record(*record, transform_delta);
        tag_scene_content_changed(scene);
      }
      else {
        record->dirty = true;
      }
    }
    record->collection_instance_transform = instance_transform;
  }

  record->time_mapping = time_mapping;
  record->placement = placement;
  record->is_collection_instance = true;
  return record;
}

void USDDirectDraw::sync_collection_instance_records_for_scene(Scene *scene)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }

  /* Visibility is a depsgraph/view-layer concept, but we iterate original objects (to reach the
   * original importer the UI edits). Map each Empty to its evaluated copy to honour viewport
   * hiding (eye icon / H / collection exclusion). */
  const DRWContext *draw_ctx = DRW_context_get();
  Depsgraph *depsgraph = draw_ctx != nullptr ? draw_ctx->depsgraph : nullptr;

  SceneCache *existing_cache = scene_caches_.lookup_ptr(scene);
  Set<USDPlacementKey> live_placements;
  bool saw_collection_instance = false;
  for (const USDPlacementKey &placement : usd_scene_placements(*scene, depsgraph)) {
    const CollectionImport *importer = placement.source.collection->importer;
    char abs_stage_path[FILE_MAX];
    if (!usd_collection_importer_stage_filepath(scene, importer, abs_stage_path)) {
      continue;
    }

    saw_collection_instance = true;
    SceneCache &cache = scene_caches_.lookup_or_add_default(scene);
    StageRecord *record = collection_instance_stage_record_for_placement(scene, cache, placement);
    if (record == nullptr) {
      continue;
    }
    live_placements.add(record->placement);
    if (record->dirty) {
      record->dirty = false;
      if (!USDDirectSystem::is_initialized()) {
        reload_stage_data(scene, *record);
      }
      else if (!populate_record_from_sibling(scene, cache, *record)) {
        /* The source's job streams its chunks into this record; draw nothing until they arrive. */
        USDDirectSystem &system = USDDirectSystem::get_instance();
        if (!system.has_pending_job_request(scene, record->placement.source)) {
          system.request_job_for_scene(
              scene, record->placement.source, false, "draw sync", USDJobRequestSource::Manual);
        }
      }
    }
  }

  SceneCache *cache = existing_cache != nullptr ? existing_cache : scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return;
  }

  /* Remove collection-instance records whose Empty is gone, and collapse any duplicates so each
   * live owner keeps exactly one record (the first/refreshed one). Stale duplicates arise when an
   * importer's prim filter changes between syncs. */
  bool removed = false;
  Set<USDPlacementKey> kept_placements;
  for (int i = 0; i < cache->stage_records.size();) {
    StageRecord &record = cache->stage_records[i];
    if (!record.is_collection_instance) {
      i++;
      continue;
    }
    const bool owner_live = live_placements.contains(record.placement);
    const bool duplicate = kept_placements.contains(record.placement);
    if (!owner_live || duplicate) {
      release_stage_record(record);
      cache->stage_records.remove_and_reorder(i);
      removed = true;
      continue;
    }
    kept_placements.add(record.placement);
    i++;
  }
  if (removed) {
    tag_scene_content_changed(scene);
  }
  if (!saw_collection_instance && cache->stage_records.is_empty()) {
    scene_caches_.remove(scene);
  }
}

void USDDirectDraw::release_draw_instances_for_prim_path(StageRecord &record,
                                                         const StringRef prim_path)
{
  const std::string prim_path_key(prim_path.data(), prim_path.size());
  for (int i = record.draw_instances.size() - 1; i >= 0; i--) {
    DrawInstance &draw_inst = record.draw_instances[i];
    if (draw_inst.geometry_key.prim_path != prim_path_key) {
      continue;
    }
    release_draw_instance_resources(draw_inst);
    record.draw_instances.remove_and_reorder(i);
  }
}

bool USDDirectDraw::remove_stale_async_geometry_for_scene(Scene *scene,
                                                          const StringRef async_update_prim_path,
                                                          const Span<std::string> live_prim_paths,
                                                          const USDSourceKey &source,
                                                          const pxr::UsdTimeCode time_code)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr || async_update_prim_path.is_empty()) {
    return false;
  }

  SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return false;
  }

  const std::string async_update_prim_path_key(async_update_prim_path.data(),
                                               async_update_prim_path.size());
  Set<std::string> live_paths;
  for (const std::string &prim_path : live_prim_paths) {
    live_paths.add(prim_path);
  }

  bool changed = false;
  for (StageRecord &record : cache->stage_records) {
    if (record.placement.source != source ||
        usd_time_code_for_stage_record(record, scene) != time_code)
    {
      continue;
    }
    for (int i = record.draw_instances.size() - 1; i >= 0; i--) {
      DrawInstance &draw_inst = record.draw_instances[i];
      if (draw_inst.async_update_prim_path != async_update_prim_path_key) {
        continue;
      }
      if (live_paths.contains(draw_inst.geometry_key.prim_path)) {
        continue;
      }
      release_draw_instance_resources(draw_inst);
      record.draw_instances.remove_and_reorder(i);
      changed = true;
    }
  }

  if (changed) {
    tag_scene_content_changed(scene);
  }
  return changed;
}

/**
 * Evaluated copy of a collection-instance record's owning Empty, which carries the view-layer
 * base flags (selected / selectable). Falls back to the original object without a depsgraph.
 */
static const Object *collection_instance_owner_eval(const StageRecord &record,
                                                    const Depsgraph *depsgraph)
{
  if (!record.is_collection_instance || record.placement.owner == nullptr) {
    return nullptr;
  }
  const Object *owner = record.placement.owner;
  if (depsgraph != nullptr) {
    return DEG_get_evaluated(depsgraph, owner);
  }
  return owner;
}

Vector<SelectionDraw> USDDirectDraw::selection_draws_for_scene(const Scene *scene,
                                                               const Depsgraph *depsgraph) const
{
  Vector<SelectionDraw> draws;
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return draws;
  }
  const SceneCache *cache = scene_caches_.lookup_ptr(const_cast<Scene *>(scene));
  if (cache == nullptr) {
    return draws;
  }

  for (const StageRecord &record : cache->stage_records) {
    const Object *owner_eval = collection_instance_owner_eval(record, depsgraph);
    if (owner_eval == nullptr || (owner_eval->base_flag & BASE_SELECTABLE) == 0) {
      continue;
    }
    /* Picking compares hits against the original object's select id. */
    const Object *owner = record.placement.owner;
    if (owner->runtime == nullptr || owner->runtime->select_id < 0) {
      continue;
    }
    const uint32_t select_id = uint32_t(owner->runtime->select_id);
    for (const DrawInstance &draw_inst : record.draw_instances) {
      if (draw_inst.geometry == nullptr || draw_inst.geometry->batch == nullptr) {
        continue;
      }
      for (const float4x4 &transform : transforms_for_draw_instance(draw_inst)) {
        draws.append({draw_inst.geometry->batch, transform, select_id});
      }
    }
  }
  return draws;
}

Vector<HighlightDraw> USDDirectDraw::collection_instance_highlights_for_scene(
    const Scene *scene, const Depsgraph *depsgraph, const Object *active_object) const
{
  Vector<HighlightDraw> draws;
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return draws;
  }
  const SceneCache *cache = scene_caches_.lookup_ptr(const_cast<Scene *>(scene));
  if (cache == nullptr) {
    return draws;
  }

  for (const StageRecord &record : cache->stage_records) {
    const Object *owner_eval = collection_instance_owner_eval(record, depsgraph);
    if (owner_eval == nullptr || (owner_eval->base_flag & BASE_SELECTED) == 0) {
      continue;
    }
    const bool is_active = active_object != nullptr &&
                           ELEM(active_object, owner_eval, record.placement.owner);
    for (const DrawInstance &draw_inst : record.draw_instances) {
      if (draw_inst.geometry == nullptr || draw_inst.geometry->batch == nullptr) {
        continue;
      }
      for (const float4x4 &transform : transforms_for_draw_instance(draw_inst)) {
        draws.append({draw_inst.geometry->batch, transform, is_active});
      }
    }
  }
  return draws;
}

bool USDDirectDraw::add_geometry_reference(StageRecord &record,
                                           const GeometryCacheKey &key,
                                           const FunctionRef<GeometryData *()> create_fn,
                                           const float4x4 &transform,
                                           MaterialData material_data,
                                           const int current_frame)
{
  return add_geometry_reference(record,
                                key,
                                create_fn,
                                Span<float4x4>(&transform, 1),
                                std::move(material_data),
                                current_frame);
}

bool USDDirectDraw::add_geometry_reference(StageRecord &record,
                                           const GeometryCacheKey &key,
                                           const FunctionRef<GeometryData *()> create_fn,
                                           const Span<float4x4> instance_transforms,
                                           MaterialData material_data,
                                           const int current_frame)
{
  GeometryData *geom = geometry_cache_acquire(key, create_fn);
  if (geom == nullptr) {
    return false;
  }
  geometry_cache_mark_used(key, current_frame);

  DrawInstance inst;
  inst.geometry = geom;
  inst.geometry_key = key;
  mark_draw_instance_sampled_time(inst, key.time_code);
  set_instance_transforms(inst, instance_transforms);
  inst.base_color = material_data.base_color;
  inst.alpha = material_data.opacity;
  inst.material_data = std::move(material_data);
  record.draw_instances.append(std::move(inst));
  return true;
}

bool USDDirectDraw::set_bounds_references(StageRecord &record, const Span<BoundsData> bounds)
{
  const bool changed = record.bounds_instances.size() != bounds.size();
  record.bounds_instances.clear();
  record.bounds_instances.reserve(bounds.size());

  for (const BoundsData &bounds_data : bounds) {
    Vector<float4x4> transformed_transforms;
    const Span<float4x4> transforms = stage_transforms_for_bounds(
        record, bounds_data, transformed_transforms);
    BoundsDrawInstance inst;
    inst.center = bounds_data.center;
    inst.half_extent = bounds_data.half_extent;
    if (!transforms.is_empty()) {
      inst.transform = transforms.first();
      inst.instance_transforms.extend(transforms.data(), transforms.size());
    }
    inst.prim_path = bounds_data.prim_path;
    record.bounds_instances.append(std::move(inst));
  }

  return changed || !bounds.is_empty();
}

bool USDDirectDraw::add_geometry_reference(StageRecord &record,
                                           const GeometryCacheKey &key,
                                           const FunctionRef<GeometryData *()> create_fn,
                                           const float4x4 &transform,
                                           const MaterialCacheKey &material_key,
                                           const FunctionRef<MaterialData()> create_material_fn,
                                           const int current_frame)
{
  return add_geometry_reference(record,
                                key,
                                create_fn,
                                Span<float4x4>(&transform, 1),
                                material_key,
                                create_material_fn,
                                current_frame);
}

bool USDDirectDraw::add_geometry_reference(StageRecord &record,
                                           const GeometryCacheKey &key,
                                           const FunctionRef<GeometryData *()> create_fn,
                                           const Span<float4x4> instance_transforms,
                                           const MaterialCacheKey &material_key,
                                           const FunctionRef<MaterialData()> create_material_fn,
                                           const int current_frame)
{
  GeometryData *geom = geometry_cache_acquire(key, create_fn);
  if (geom == nullptr) {
    return false;
  }
  geometry_cache_mark_used(key, current_frame);

  MaterialData *material_data = material_cache_get_or_create(material_key, create_material_fn);
  if (material_data == nullptr) {
    geometry_cache_release(key);
    return false;
  }
  material_cache_mark_used(material_key, current_frame);

  DrawInstance inst;
  inst.geometry = geom;
  inst.geometry_key = key;
  mark_draw_instance_sampled_time(inst, key.time_code);
  set_instance_transforms(inst, instance_transforms);
  inst.base_color = material_data->base_color;
  inst.alpha = material_data->opacity;
  copy_scalar_material_data(*material_data, geom->has_uv, inst.material_data);
  inst.cached_material_data = material_data;
  inst.material_key = material_key;
  inst.has_material_cache_reference = true;
  record.draw_instances.append(std::move(inst));
  return true;
}

void USDDirectDraw::release_stage_record(StageRecord &record)
{
  for (DrawInstance &draw_inst : record.draw_instances) {
    release_draw_instance_resources(draw_inst);
  }
  record.draw_instances.clear();
  record.bounds_instances.clear();
  record.last_time_code_valid = false;
  record.last_dispatch_stats = USDPerFrameDispatchStats();
}

void USDDirectDraw::release_scene_cache(SceneCache &cache)
{
  for (StageRecord &record : cache.stage_records) {
    release_stage_record(record);
  }
  cache.stage_records.clear();
}

void USDDirectDraw::clear_scene(Scene *scene)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }
  SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return;
  }
  release_scene_cache(*cache);
  scene_caches_.remove(scene);
  tag_scene_content_changed(scene);
}

Vector<StageRecord *> USDDirectDraw::ensure_source_records(Scene *scene,
                                                           const USDSourceKey &source)
{
  Vector<StageRecord *> records;
  if (source.collection == nullptr) {
    return records;
  }
  for (const USDPlacementKey &placement : usd_scene_placements(*scene, nullptr)) {
    if (placement.source == source) {
      collection_instance_stage_record_for_placement(
          scene, scene_caches_.lookup_or_add_default(scene), placement);
    }
  }
  if (SceneCache *cache = scene_caches_.lookup_ptr(scene)) {
    for (StageRecord &record : cache->stage_records) {
      if (record.is_collection_instance && record.placement.source == source) {
        records.append(&record);
      }
    }
  }
  return records;
}

bool USDDirectDraw::adopt_mesh_for_source(Scene *scene,
                                          const USDSourceKey &source,
                                          const GeometryCacheKey &key,
                                          const MeshData &mesh,
                                          const FunctionRef<GeometryData *()> create_fn,
                                          const MaterialCacheKey *material_key,
                                          const FunctionRef<MaterialData()> create_material_fn,
                                          const int current_frame,
                                          const pxr::UsdTimeCode time_code,
                                          const bool replace)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return false;
  }

  bool added = false;
  for (StageRecord *record : ensure_source_records(scene, source)) {
    if (replace) {
      /* A targeted result is sampled at the mapped time of the placements that asked for it;
       * placements mapped to another time keep theirs and resample on their own. */
      if (usd_time_code_for_stage_record(*record, scene) != time_code) {
        continue;
      }
      bool current = false;
      for (const DrawInstance &draw_inst : record->draw_instances) {
        current |= draw_inst.geometry_key.prim_path == key.prim_path &&
                   draw_inst.geometry_key.time_code == key.time_code;
      }
      if (current) {
        continue;
      }
      release_draw_instances_for_prim_path(*record, key.prim_path);
    }
    Vector<float4x4> transformed_transforms;
    const Span<float4x4> instance_transforms = stage_transforms_for_mesh(
        *record, mesh, transformed_transforms);
    record->last_frame = current_frame;
    record->last_time_code = time_code;
    record->last_time_code_valid = true;
    record->dirty = false;
    record->logged_failure = false;
    bool record_added;
    if (material_key != nullptr) {
      record_added = add_geometry_reference(*record,
                                            key,
                                            create_fn,
                                            instance_transforms,
                                            *material_key,
                                            create_material_fn,
                                            current_frame);
    }
    else {
      MaterialData material_data;
      material_data.base_color = mesh.base_color;
      record_added = add_geometry_reference(
          *record, key, create_fn, instance_transforms, std::move(material_data), current_frame);
    }
    if (record_added) {
      set_mesh_transforms_and_motion(record->draw_instances.last(), *record, mesh);
      mark_draw_instance_sampled_time(record->draw_instances.last(), time_code);
      added = true;
    }
  }
  if (added) {
    tag_scene_content_changed(scene);
  }
  return added;
}

bool USDDirectDraw::set_bounds_for_source(Scene *scene,
                                          const USDSourceKey &source,
                                          const Span<BoundsData> bounds,
                                          const int current_frame)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return false;
  }

  bool changed = false;
  for (StageRecord *record : ensure_source_records(scene, source)) {
    record->last_frame = current_frame;
    record->dirty = false;
    record->logged_failure = false;
    changed |= set_bounds_references(*record, bounds);
  }
  if (changed) {
    tag_scene_content_changed(scene);
  }
  return changed;
}

void USDDirectDraw::set_stage_time_metadata_for_source(Scene *scene,
                                                       const USDSourceKey &source,
                                                       const USDStageTimeMetadata &metadata)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }
  for (StageRecord *record : ensure_source_records(scene, source)) {
    record->stage_time_metadata = metadata;
    record->stage_time_metadata_valid = true;
  }
}

void USDDirectDraw::set_prim_index_for_source(const USDSourceKey &source,
                                              const StringRef stage_filepath)
{
#ifdef WITH_USD
  if (source.collection != nullptr && source.collection->importer != nullptr) {
    const std::string abs_filepath(stage_filepath);
    io::usd::USD_collection_importer_stage_populate(const_cast<ID *>(&source.collection->id),
                                                    source.collection->importer,
                                                    abs_filepath.c_str());
  }
#else
  UNUSED_VARS(source, stage_filepath);
#endif
}

bool USDDirectDraw::populate_record_from_sibling(Scene *scene,
                                                 SceneCache &cache,
                                                 StageRecord &record)
{
  const StageRecord *sibling = nullptr;
  for (const StageRecord &other : cache.stage_records) {
    if (&other != &record && other.is_collection_instance &&
        other.placement.source == record.placement.source &&
        stage_record_key_matches(
            other, record.stage_key.absolute_stage_filepath, record.stage_key.prim_path_filter) &&
        other.purpose_bits == record.purpose_bits && other.draw_mode == record.draw_mode &&
        (!other.draw_instances.is_empty() || !other.bounds_instances.is_empty()))
    {
      sibling = &other;
      break;
    }
  }
  if (sibling == nullptr) {
    return false;
  }
  bool invert_success = false;
  const float4x4 sibling_inv = math::invert(sibling->collection_instance_transform,
                                            invert_success);
  if (!invert_success) {
    return false;
  }

  release_stage_record(record);
  const int current_frame = current_frame_for_scene(scene);
  for (const DrawInstance &source : sibling->draw_instances) {
    GeometryData *geometry = geometry_cache_acquire(source.geometry_key, {});
    if (geometry == nullptr) {
      continue;
    }
    geometry_cache_mark_used(source.geometry_key, current_frame);
    DrawInstance inst;
    inst.geometry = geometry;
    inst.geometry_key = source.geometry_key;
    inst.async_update_prim_path = source.async_update_prim_path;
    inst.last_sampled_time_code_valid = source.last_sampled_time_code_valid;
    inst.last_sampled_time_code = source.last_sampled_time_code;
    inst.transform = source.transform;
    inst.instance_transforms = source.instance_transforms;
    inst.has_transform_motion = source.has_transform_motion;
    inst.previous_transform = source.previous_transform;
    inst.next_transform = source.next_transform;
    inst.previous_instance_transforms = source.previous_instance_transforms;
    inst.next_instance_transforms = source.next_instance_transforms;
    inst.animation_flags = source.animation_flags;
    inst.base_color = source.base_color;
    inst.alpha = source.alpha;
    inst.material_index = source.material_index;
    if (source.has_material_cache_reference) {
      MaterialData *material_data = material_cache_get_or_create(source.material_key, {});
      material_cache_mark_used(source.material_key, current_frame);
      copy_scalar_material_data(*material_data, geometry->has_uv, inst.material_data);
      inst.cached_material_data = material_data;
      inst.material_key = source.material_key;
      inst.has_material_cache_reference = true;
    }
    else {
      inst.material_data.base_color = source.material_data.base_color;
      inst.material_data.opacity = source.material_data.opacity;
    }
    record.draw_instances.append(std::move(inst));
  }
  record.bounds_instances = sibling->bounds_instances;
  apply_transform_delta_to_stage_record(record,
                                        record.collection_instance_transform * sibling_inv);

  record.stage_time_metadata = sibling->stage_time_metadata;
  record.stage_time_metadata_valid = sibling->stage_time_metadata_valid;
  record.last_frame = sibling->last_frame;
  record.last_time_code = sibling->last_time_code;
  record.last_time_code_valid = sibling->last_time_code_valid;
  record.dirty = false;
  tag_scene_content_changed(scene);
  return true;
}

void USDDirectDraw::clear_source(Scene *scene, const USDSourceKey &source)
{
  scene = original_scene_for_key(scene);
  SceneCache *cache = scene != nullptr ? scene_caches_.lookup_ptr(scene) : nullptr;
  if (cache == nullptr) {
    return;
  }
  bool removed = false;
  for (int i = 0; i < cache->stage_records.size();) {
    if (cache->stage_records[i].placement.source != source) {
      i++;
      continue;
    }
    release_stage_record(cache->stage_records[i]);
    cache->stage_records.remove(i);
    removed = true;
  }
  if (cache->stage_records.is_empty()) {
    scene_caches_.remove(scene);
  }
  if (removed) {
    tag_scene_content_changed(scene);
  }
}

void USDDirectDraw::clear()
{
  for (MutableMapItem<Scene *, SceneCache> item : scene_caches_.items()) {
    release_scene_cache(item.value);
    tag_scene_content_changed(item.key);
  }
  scene_caches_.clear();
}

uint64_t USDDirectDraw::content_revision_for_scene(const Scene *scene) const
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return 0;
  }
  if (const uint64_t *revision = scene_revisions_.lookup_ptr(const_cast<Scene *>(scene))) {
    return *revision;
  }
  return 0;
}

void USDDirectDraw::tag_scene_content_changed(Scene *scene)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }
  uint64_t &revision = scene_revisions_.lookup_or_add_default(scene);
  revision++;
  if (revision == 0) {
    revision = 1;
  }
}

bool USDDirectDraw::prepare_scene_for_draw(Scene *scene)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return false;
  }

  const uint64_t revision_before = content_revision_for_scene(scene);
  process_pending_jobs();
  sync_collection_instance_records_for_scene(scene);
  update_for_frame(scene, current_frame_for_scene(scene));
  process_pending_jobs();
  return content_revision_for_scene(scene) != revision_before;
}

bool USDDirectDraw::prefer_single_sample_for_scene(const Scene *scene) const
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return false;
  }

  Scene *scene_mut = const_cast<Scene *>(scene);
  for (const USDPlacementKey &placement : usd_scene_placements(*scene_mut, nullptr)) {
    const USDConversionSettings settings = conversion_settings_for_source(scene_mut,
                                                                          placement.source);
    if (settings.enabled && !settings.stage_filepath.empty()) {
      return true;
    }
  }
  return false;
}

bool USDDirectDraw::has_scene_cache(Scene *scene) const
{
  scene = original_scene_for_key(scene);
  return scene != nullptr && scene_caches_.contains(scene);
}

void USDDirectDraw::process_pending_jobs()
{
  /* Process any pending job requests before drawing. Jobs may have been requested
   * from RNA callbacks, which have no context to schedule them with. */
  if (USDDirectSystem::is_initialized()) {
    Main *bmain = G_MAIN;
    if (bmain != nullptr) {
      wmWindowManager *wm = bmain->wm.first();
      if (wm != nullptr) {
        USDDirectSystem::get_instance().process_pending_jobs(wm);
      }
    }
  }
}

void USDDirectDraw::sync_and_draw(draw::Manager &manager,
                                  draw::View & /*view*/,
                                  workbench::SceneState &scene_state,
                                  workbench::SceneResources &scene_resources,
                                  workbench::Instance &instance)
{
  /* Draw cached geometry; frame changes route through the per-frame dispatch skeleton. */
  Scene *scene = scene_state.scene;
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }
  const uint64_t revision_before = content_revision_for_scene(scene);

  const int current_frame = current_frame_for_scene(scene);
  sync_collection_instance_records_for_scene(scene);
  update_for_frame(scene, current_frame);
  process_pending_jobs();
  if (content_revision_for_scene(scene) != revision_before) {
    workbench::external_provider_content_changed(instance);
  }
  if (SceneCache *cache = scene_caches_.lookup_ptr(scene)) {
    for (StageRecord &record : cache->stage_records) {
      if (!record.draw_instances.is_empty()) {
        draw_instances(record.draw_instances.as_mutable_span(),
                       manager,
                       scene_resources,
                       instance,
                       current_frame);
      }
    }
  }
  geometry_cache_evict_stale(current_frame);
  material_cache_evict_stale(current_frame);
}

void USDDirectDraw::sync_and_draw(draw::Manager &manager, eevee::Instance &instance)
{
  Scene *scene = eevee::external_scene_get(instance);
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }
  process_pending_jobs();

  const int current_frame = current_frame_for_scene(scene);
  sync_collection_instance_records_for_scene(scene);
  update_for_frame(scene, current_frame);
  process_pending_jobs();
  if (SceneCache *cache = scene_caches_.lookup_ptr(scene)) {
    for (StageRecord &record : cache->stage_records) {
      if (!record.draw_instances.is_empty()) {
        draw_instances_eevee(
            record.draw_instances.as_mutable_span(), manager, instance, current_frame);
      }
    }
  }
  geometry_cache_evict_stale(current_frame);
  material_cache_evict_stale(current_frame);
}

void USDDirectDraw::sync_depth_prepass(draw::Manager &manager,
                                       const Scene *scene,
                                       draw::PassMain::Sub &depth_ps)
{
  Scene *original = original_scene_for_key(const_cast<Scene *>(scene));
  if (original == nullptr) {
    return;
  }
  SceneCache *cache = scene_caches_.lookup_ptr(original);
  if (cache == nullptr) {
    return;
  }

  /* Overlay pre-pass needs USD depth; use unculled handles until imported bounds are
   * culling-safe. */
  for (StageRecord &record : cache->stage_records) {
    for (DrawInstance &draw_inst : record.draw_instances) {
      if (draw_inst.geometry == nullptr || draw_inst.geometry->batch == nullptr) {
        continue;
      }
      submit_resource_handle_ranges_for_draw_instance(
          manager, draw_inst, false, [&](const ResourceHandleRange handle_range) {
            depth_ps.draw(draw_inst.geometry->batch, handle_range);
          });
    }
  }
}

void USDDirectDraw::sync_selection_prepass(draw::Manager &manager,
                                           const Scene *scene,
                                           overlay::SurfaceSelectionContext &selection_context)
{
  const DRWContext *draw_ctx = DRW_context_get();
  for (const SelectionDraw &draw :
       selection_draws_for_scene(scene, draw_ctx != nullptr ? draw_ctx->depsgraph : nullptr))
  {
    const ResourceHandleRange handle = manager.resource_handle(draw.transform);
    selection_context.draw(draw.batch, handle, draw.select_id);
  }
}

void USDDirectDraw::sync_selection_highlight(draw::Manager & /*manager*/,
                                             const Scene *scene,
                                             overlay::SurfaceHighlightContext &highlight_context)
{
  const DRWContext *draw_ctx = DRW_context_get();
  const Depsgraph *depsgraph = draw_ctx != nullptr ? draw_ctx->depsgraph : nullptr;
  const Object *active_object = draw_ctx != nullptr ? draw_ctx->obact : nullptr;
  for (const HighlightDraw &draw :
       collection_instance_highlights_for_scene(scene, depsgraph, active_object))
  {
    highlight_context.draw(draw.batch, draw.transform, draw.is_active);
  }
}

void USDDirectDraw::sync_bounds(draw::Manager & /*manager*/,
                                const Scene *scene,
                                overlay::ExternalBoundsContext &bounds_context)
{
  Scene *original = original_scene_for_key(const_cast<Scene *>(scene));
  if (original == nullptr) {
    return;
  }

  SceneCache *cache = scene_caches_.lookup_ptr(original);
  if (cache == nullptr) {
    return;
  }

  const float4 color = usd_direct_bounds_color();
  for (const StageRecord &record : cache->stage_records) {
    for (const BoundsDrawInstance &bounds_inst : record.bounds_instances) {
      for (const float4x4 &transform : transforms_for_bounds_instance(bounds_inst)) {
        bounds_context.add_box(
            bounds_box_matrix(transform, bounds_inst.center, bounds_inst.half_extent), color);
      }
    }
  }
}

Span<DrawInstance> USDDirectDraw::debug_cached_stage_instances_for_scene(Scene *scene)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return {};
  }
  SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr || cache->stage_records.is_empty()) {
    return {};
  }
  return cache->stage_records.first().draw_instances.as_span();
}

Span<DrawInstance> USDDirectDraw::debug_cached_instances_for_owner(Scene *scene,
                                                                   const Object *owner)
{
  scene = original_scene_for_key(scene);
  SceneCache *cache = scene != nullptr ? scene_caches_.lookup_ptr(scene) : nullptr;
  if (cache != nullptr) {
    for (const StageRecord &record : cache->stage_records) {
      if (record.placement.owner == owner) {
        return record.draw_instances.as_span();
      }
    }
  }
  return {};
}

bool USDDirectDraw::reload_stage_data(Scene *scene, StageRecord &record)
{
  release_stage_record(record);
  tag_scene_content_changed(scene);

  const StringRefNull stage_path_ref(record.stage_key.absolute_stage_filepath.c_str());
  const StringRefNull prim_path_ref(record.stage_key.prim_path_filter.c_str());
  const int current_frame = current_frame_for_scene(scene);
  ensure_stage_time_metadata_for_record(record);
  const pxr::UsdTimeCode time_code = usd_time_code_for_stage_record(record, scene);
  const MotionShutter shutter = motion_shutter_for_scene(scene);
  const MotionTimeNeighborhood motion_neighborhood =
      shutter.is_still() ? MotionTimeNeighborhood() :
                           stage_reader_.resolve_time_neighborhood_for_stage(
                               stage_path_ref, time_code, shutter, prim_path_ref);

  if (!stage_reader_.load_stage(
          stage_path_ref, prim_path_ref, time_code, record.purpose_bits, motion_neighborhood))
  {
    set_record_error_state(scene, record, stage_reader_.last_error_state());
    set_record_load_status(scene, record, USD_DIRECT_LOAD_IDLE, 0, 0);
    if (!record.logged_failure) {
      CLOG_WARN(&LOG,
                "USD Direct Viewport: failed to load stage '%s' (scene '%s')",
                record.stage_key.absolute_stage_filepath.c_str(),
                scene->id.name + 2);
      record.logged_failure = true;
    }
    return false;
  }

  record.logged_failure = false;
  record.stage_time_metadata = stage_reader_.stage_time_metadata();
  record.stage_time_metadata_valid = true;
  set_prim_index_for_source(record.placement.source, record.stage_key.absolute_stage_filepath);
  set_record_error_state(scene, record, USD_DIRECT_ERROR_NONE);

  const Vector<MeshData> &meshes = stage_reader_.get_meshes();
  const Vector<BoundsData> &bounds = stage_reader_.get_bounds();
  set_bounds_references(record, bounds.as_span());
#ifdef WITH_USD
  UsdStageLease material_stage;
  if (record.draw_mode == USD_DIRECT_DRAW_MATERIAL) {
    for (const MeshData &mesh : meshes) {
      if (!mesh.material_path.empty()) {
        material_stage = UsdStageLease(record.stage_key.absolute_stage_filepath);
        break;
      }
    }
  }
#endif
  for (const MeshData &mesh : meshes) {
    Vector<float4x4> transformed_transforms;
    const Span<float4x4> instance_transforms = stage_transforms_for_mesh(
        record, mesh, transformed_transforms);
    const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
        stage_path_ref, blend_basepath_for_scene(scene), prim_path_ref, time_code, mesh);
    auto create_geometry = [&]() { return geometry_processor_.process_mesh(mesh); };
#ifdef WITH_USD
    pxr::UsdPrim material;
    if (record.draw_mode == USD_DIRECT_DRAW_MATERIAL &&
        get_material_for_mesh(mesh, material_stage.stage(), material))
    {
      const MaterialCacheKey material_key(
          stage_path_ref, blend_basepath_for_scene(scene), mesh.material_path);
      if (add_geometry_reference(
              record,
              key,
              create_geometry,
              instance_transforms,
              material_key,
              [&, material]() {
                USDMaterialConverter converter;
                return converter.convert(material);
              },
              current_frame))
      {
        set_mesh_transforms_and_motion(record.draw_instances.last(), record, mesh);
      }
      continue;
    }
#endif
    MaterialData material_data;
    material_data.base_color = mesh.base_color;
    if (add_geometry_reference(record,
                               key,
                               create_geometry,
                               instance_transforms,
                               std::move(material_data),
                               current_frame))
    {
      set_mesh_transforms_and_motion(record.draw_instances.last(), record, mesh);
    }
  }
  record.last_frame = current_frame;
  record.last_time_code = time_code;
  record.last_time_code_valid = true;
  tag_scene_content_changed(scene);
  const size_t loaded_prims = unique_prim_count(meshes.as_span(), bounds.as_span());
  set_record_load_status(scene, record, USD_DIRECT_LOAD_LOADED, loaded_prims, loaded_prims);

  if (record.draw_instances.is_empty() && record.bounds_instances.is_empty()) {
    CLOG_INFO(&LOG,
              "USD Direct Viewport: stage '%s' contains no supported meshes or point bounds",
              record.stage_key.absolute_stage_filepath.c_str());
  }

  return true;
}

bool USDDirectDraw::update_draw_instance_geometry_fast_path_cache(DrawInstance &draw_inst,
                                                                  const GeometryCacheKey &new_key,
                                                                  const MeshData &mesh,
                                                                  const int current_frame)
{
  auto create_geometry = [&]() { return geometry_processor_.process_mesh(mesh); };

  bool moved_old_geometry = false;
  auto copy_old_geometry = [&](const GeometryData &geometry) {
    return geometry_processor_.copy_mesh(geometry);
  };
  GeometryData *geometry = geometry_cache_rekey_reference_and_stash_old(
      draw_inst.geometry_key, new_key, copy_old_geometry, moved_old_geometry);

  const GeometryCacheKey old_key = draw_inst.geometry_key;
  if (geometry == nullptr) {
    geometry = geometry_cache_acquire(new_key, create_geometry);
    if (geometry == nullptr) {
      return false;
    }
    if (draw_inst.geometry != nullptr && old_key != new_key) {
      geometry_cache_release(old_key);
    }
  }

  draw_inst.geometry = geometry;
  draw_inst.geometry_key = new_key;
  geometry_cache_mark_used(new_key, current_frame);

  if (moved_old_geometry) {
    if (!geometry_processor_.update_mesh(*geometry,
                                         mesh.positions.as_span(),
                                         mesh.normals.as_span(),
                                         mesh.uvs.as_span(),
                                         mesh.indices.as_span(),
                                         mesh.normal_domain,
                                         mesh.uv_domain,
                                         mesh.velocities.as_span(),
                                         mesh.accelerations.as_span(),
                                         mesh.motion_source,
                                         mesh.motion_diagnostic,
                                         mesh.face_counts.as_span(),
                                         mesh.face_indices.as_span()))
    {
      GeometryData *replacement = geometry_cache_replace(new_key, create_geometry);
      if (replacement == nullptr) {
        return false;
      }
      draw_inst.geometry = replacement;
    }
  }

  set_instance_transforms(draw_inst, transforms_for_mesh(mesh));
  set_transform_motion(draw_inst, mesh);
  if (!draw_inst.has_material_cache_reference) {
    draw_inst.base_color = mesh.base_color;
    draw_inst.alpha = 1.0f;
    draw_inst.material_data.base_color = mesh.base_color;
    draw_inst.material_data.opacity = 1.0f;
  }
  mark_draw_instance_sampled_time(draw_inst, new_key.time_code);
  return true;
}

bool USDDirectDraw::load_stage_reader_for_frame(Scene *scene,
                                                StageRecord &record,
                                                const pxr::UsdTimeCode time_code,
                                                const int frame,
                                                const char *operation)
{
  const StringRefNull stage_path_ref(record.stage_key.absolute_stage_filepath.c_str());
  const StringRefNull prim_path_ref(record.stage_key.prim_path_filter.c_str());
  const MotionShutter shutter = motion_shutter_for_scene(scene);
  const MotionTimeNeighborhood motion_neighborhood =
      shutter.is_still() ? MotionTimeNeighborhood() :
                           stage_reader_.resolve_time_neighborhood_for_stage(
                               stage_path_ref, time_code, shutter, prim_path_ref);

  if (!stage_reader_.load_stage(
          stage_path_ref, prim_path_ref, time_code, record.purpose_bits, motion_neighborhood))
  {
    set_record_error_state(scene, record, stage_reader_.last_error_state());
    if (!record.logged_failure) {
      CLOG_WARN(&LOG,
                "USD Direct Viewport: failed to %s stage '%s' at frame %d",
                operation,
                record.stage_key.absolute_stage_filepath.c_str(),
                frame);
      record.logged_failure = true;
    }
    return false;
  }

  record.logged_failure = false;
  record.stage_time_metadata = stage_reader_.stage_time_metadata();
  record.stage_time_metadata_valid = true;
  set_prim_index_for_source(record.placement.source, record.stage_key.absolute_stage_filepath);
  set_record_error_state(scene, record, USD_DIRECT_ERROR_NONE);
  return true;
}

void USDDirectDraw::update_for_frame(Scene *scene, const int frame)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }
  SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return;
  }

  for (StageRecord &record : cache->stage_records) {
    if (record.stage_key.absolute_stage_filepath.empty() || record.dirty) {
      continue;
    }
    ensure_stage_time_metadata_for_record(record);
    const pxr::UsdTimeCode time_code = usd_time_code_for_stage_record(record, scene);
    resample_animated_for_frame(scene, record, time_code, frame);
  }
}

USDPerFrameDispatchStats USDDirectDraw::resample_animated_for_frame(
    Scene *scene, StageRecord &record, const pxr::UsdTimeCode time_code, const int frame)
{
  USDPerFrameDispatchStats stats;
  Vector<DrawInstance *> sync_draw_instances;
  bool had_work = false;

  for (DrawInstance &draw_inst : record.draw_instances) {
    if (draw_instance_was_sampled_at_time(draw_inst, time_code)) {
      continue;
    }
    had_work = true;
    switch (usd_per_frame_dispatch_route_for_flags(draw_inst.animation_flags)) {
      case USDPerFrameDispatchRoute::None:
        stats.static_skipped++;
        mark_draw_instance_sampled_time(draw_inst, time_code);
        break;
      case USDPerFrameDispatchRoute::Sync:
        stats.sync_count++;
        sync_draw_instances.append(&draw_inst);
        break;
      case USDPerFrameDispatchRoute::Async:
        stats.async_count++;
        stats.content_changed |= request_async_animated_prim_for_frame(
            scene, record, draw_inst, time_code, frame);
        mark_draw_instance_sampled_time(draw_inst, time_code);
        break;
    }
  }

  if (!sync_draw_instances.is_empty()) {
    stats.content_changed |= resample_sync_animated_prims_for_frame(
        scene, record, sync_draw_instances.as_span(), time_code, frame);
  }

  /* Bounds (the "Bounds" purpose) are extracted from the stage at a specific time; the
   * per-instance mesh resampling above never touches them, and a Bounds-only stage has no draw
   * instances at all. Re-extract them when the time advances so the boxes animate with xformable
   * prims and grow/shrink with deforming points. Guard on the time actually changing so the stage
   * is not re-read on every (e.g. mouse-move) redraw at a static frame. */
  if (!record.bounds_instances.is_empty()) {
    const bool bounds_time_changed = !record.last_time_code_valid ||
                                     record.last_time_code != time_code;
    if (bounds_time_changed &&
        load_stage_reader_for_frame(scene, record, time_code, frame, "resample bounds"))
    {
      had_work = true;
      if (set_bounds_references(record, stage_reader_.get_bounds().as_span())) {
        stats.content_changed = true;
      }
    }
  }

  if (!had_work) {
    stats.skipped_unchanged_time = true;
  }

  record.last_frame = frame;
  record.last_time_code = time_code;
  record.last_time_code_valid = true;
  record.last_dispatch_stats = stats;

  if (stats.content_changed) {
    tag_scene_content_changed(scene);
  }
  return stats;
}

static bool request_async_animated_prim_path_for_frame(Scene *scene,
                                                       const StringRef target_prim_path,
                                                       const USDSourceKey &source,
                                                       const pxr::UsdTimeCode time_code)
{
  if (scene == nullptr || !USDDirectSystem::is_initialized() || target_prim_path.is_empty()) {
    return false;
  }

  USDDirectSystem::get_instance().request_job_for_prim(scene,
                                                       source,
                                                       target_prim_path,
                                                       time_code.GetValue(),
                                                       false,
                                                       "per-frame structural animation",
                                                       USDJobRequestSource::Manual);
  return false;
}

bool USDDirectDraw::resample_sync_animated_prims_for_frame(
    Scene *scene,
    StageRecord &record,
    const Span<DrawInstance *> draw_instances,
    const pxr::UsdTimeCode time_code,
    const int frame)
{
  if (!load_stage_reader_for_frame(scene, record, time_code, frame, "sync animated")) {
    return false;
  }

  Map<StringRef, const MeshData *> sampled_meshes_by_prim_path;
  for (const MeshData &mesh : stage_reader_.get_meshes()) {
    sampled_meshes_by_prim_path.add(mesh.prim_path, &mesh);
  }

  Map<std::string, DrawInstance *> instancer_draws_by_prim_path;
  Set<std::string> instancer_owner_paths;
  for (DrawInstance *draw_inst : draw_instances) {
    if (draw_inst == nullptr || (draw_inst->animation_flags & USD_PRIM_ANIMATION_INSTANCER) == 0) {
      continue;
    }
    const std::string owner_path = async_owner_path_for_draw_instance(*draw_inst);
    if (owner_path.empty()) {
      continue;
    }
    instancer_owner_paths.add(owner_path);
    instancer_draws_by_prim_path.add_overwrite(draw_inst->geometry_key.prim_path, draw_inst);
  }

  Set<std::string> async_instancer_owner_paths;
  if (!instancer_owner_paths.is_empty()) {
    for (const MeshData &mesh : stage_reader_.get_meshes()) {
      if ((mesh.animation_flags & USD_PRIM_ANIMATION_INSTANCER) == 0) {
        continue;
      }
      const std::string owner_path = async_owner_path_for_mesh(mesh);
      if (!instancer_owner_paths.contains(owner_path)) {
        continue;
      }
      DrawInstance **existing = instancer_draws_by_prim_path.lookup_ptr(mesh.prim_path);
      if (existing == nullptr || *existing == nullptr ||
          transform_count_for_mesh(mesh) > transform_count_for_draw_instance(**existing))
      {
        async_instancer_owner_paths.add(owner_path);
      }
    }

    for (DrawInstance *draw_inst : draw_instances) {
      if (draw_inst == nullptr || (draw_inst->animation_flags & USD_PRIM_ANIMATION_INSTANCER) == 0)
      {
        continue;
      }
      const std::string owner_path = async_owner_path_for_draw_instance(*draw_inst);
      if (!instancer_owner_paths.contains(owner_path) ||
          sampled_meshes_by_prim_path.lookup_ptr(draw_inst->geometry_key.prim_path) != nullptr)
      {
        continue;
      }
      async_instancer_owner_paths.add(owner_path);
    }

    for (const std::string &owner_path : async_instancer_owner_paths) {
      request_async_animated_prim_path_for_frame(
          scene, owner_path, record.placement.source, time_code);
    }
  }

  bool content_changed = false;
  for (DrawInstance *draw_inst : draw_instances) {
    if (draw_inst == nullptr) {
      continue;
    }
    const std::string owner_path = async_owner_path_for_draw_instance(*draw_inst);
    if (!owner_path.empty() && async_instancer_owner_paths.contains(owner_path)) {
      mark_draw_instance_sampled_time(*draw_inst, time_code);
      continue;
    }
    const MeshData **mesh = sampled_meshes_by_prim_path.lookup_ptr(
        draw_inst->geometry_key.prim_path);
    if (mesh == nullptr || *mesh == nullptr) {
      continue;
    }
    const USDPerFrameSyncResult result = resample_sync_animated_prim_for_frame(
        scene, record, *draw_inst, **mesh, time_code, frame);
    if (result.sampled) {
      mark_draw_instance_sampled_time(*draw_inst, time_code);
    }
    content_changed |= result.content_changed;
  }
  return content_changed;
}

USDPerFrameSyncResult USDDirectDraw::resample_sync_animated_prim_for_frame(
    Scene *scene,
    StageRecord &record,
    DrawInstance &draw_inst,
    const MeshData &mesh,
    const pxr::UsdTimeCode time_code,
    const int frame)
{
  USDPerFrameSyncResult result;
  bool sampled_all_requested_classes = true;
  bool requested_class = false;
  const uint32_t animation_flags = draw_inst.animation_flags;

  if ((animation_flags & USD_PRIM_ANIMATION_INSTANCER) != 0) {
    requested_class = true;
    const USDPerFrameSyncResult class_result = resample_instancer_animated_prim_for_frame(
        draw_inst, record, mesh);
    sampled_all_requested_classes &= class_result.sampled;
    result.content_changed |= class_result.content_changed;
  }

  if ((animation_flags & USD_PRIM_ANIMATION_XFORM) != 0 &&
      (animation_flags & USD_PRIM_ANIMATION_INSTANCER) == 0)
  {
    requested_class = true;
    const USDPerFrameSyncResult class_result = resample_xform_animated_prim_for_frame(
        draw_inst, record, mesh);
    sampled_all_requested_classes &= class_result.sampled;
    result.content_changed |= class_result.content_changed;
  }

  if ((animation_flags & USD_PRIM_ANIMATION_POINTS) != 0) {
    requested_class = true;
    const StringRefNull stage_path_ref(record.stage_key.absolute_stage_filepath.c_str());
    const StringRefNull prim_path_ref(record.stage_key.prim_path_filter.c_str());
    const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
        stage_path_ref, "", prim_path_ref, time_code, mesh);
    const USDPerFrameSyncResult class_result = resample_points_animated_prim_for_frame(
        scene, record, draw_inst, key, mesh, time_code, frame);
    sampled_all_requested_classes &= class_result.sampled;
    result.content_changed |= class_result.content_changed;
  }

  if ((animation_flags & USD_PRIM_ANIMATION_SKEL_DEFORMED) != 0) {
    requested_class = true;
    const USDPerFrameSyncResult class_result = resample_skel_animated_prim_for_frame(
        scene, record, draw_inst, mesh, time_code, frame);
    sampled_all_requested_classes &= class_result.sampled;
    result.content_changed |= class_result.content_changed;
  }

  result.sampled = requested_class && sampled_all_requested_classes;
  return result;
}

USDPerFrameSyncResult USDDirectDraw::resample_xform_animated_prim_for_frame(
    DrawInstance &draw_inst, const StageRecord &record, const MeshData &mesh)
{
  USDPerFrameSyncResult result;
  result.sampled = true;

  Vector<float4x4> transformed_transforms;
  const Span<float4x4> transforms = stage_transforms_for_mesh(
      record, mesh, transformed_transforms);
  const bool content_changed = !draw_instance_transforms_match(draw_inst, transforms);
  set_mesh_transforms_and_motion(draw_inst, record, mesh);
  result.content_changed = content_changed;
  return result;
}

USDPerFrameSyncResult USDDirectDraw::resample_instancer_animated_prim_for_frame(
    DrawInstance &draw_inst, const StageRecord &record, const MeshData &mesh)
{
  USDPerFrameSyncResult result;
  result.sampled = true;

  Vector<float4x4> transformed_transforms;
  const Span<float4x4> transforms = stage_transforms_for_mesh(
      record, mesh, transformed_transforms);
  const bool content_changed = !draw_instance_transforms_match(draw_inst, transforms);
  set_mesh_transforms_and_motion(draw_inst, record, mesh);
  result.content_changed = content_changed;
  return result;
}

USDPerFrameSyncResult USDDirectDraw::resample_points_animated_prim_for_frame(
    Scene *scene,
    StageRecord &record,
    DrawInstance &draw_inst,
    const GeometryCacheKey &key,
    const MeshData &mesh,
    const pxr::UsdTimeCode time_code,
    const int frame)
{
  USDPerFrameSyncResult result;
  if (draw_inst.geometry != nullptr &&
      !geometry_processor_.topology_matches(*draw_inst.geometry,
                                            mesh.positions.as_span(),
                                            mesh.indices.as_span(),
                                            mesh.face_counts.as_span(),
                                            mesh.face_indices.as_span()))
  {
    result.sampled = true;
    result.content_changed = request_async_animated_prim_for_frame(
        scene, record, draw_inst, time_code, frame);
    return result;
  }
  result.sampled = update_draw_instance_geometry_fast_path_cache(draw_inst, key, mesh, frame);
  if (result.sampled) {
    set_mesh_transforms_and_motion(draw_inst, record, mesh);
  }
  result.content_changed = result.sampled;
  return result;
}

USDPerFrameSyncResult USDDirectDraw::resample_skel_animated_prim_for_frame(
    Scene *scene,
    StageRecord &record,
    DrawInstance &draw_inst,
    const MeshData &mesh,
    const pxr::UsdTimeCode time_code,
    const int frame)
{
  USDPerFrameSyncResult result;
  if (draw_inst.geometry != nullptr &&
      !geometry_processor_.topology_matches(*draw_inst.geometry,
                                            mesh.positions.as_span(),
                                            mesh.indices.as_span(),
                                            mesh.face_counts.as_span(),
                                            mesh.face_indices.as_span()))
  {
    result.sampled = true;
    result.content_changed = request_async_animated_prim_for_frame(
        scene, record, draw_inst, time_code, frame);
    return result;
  }

  const StringRefNull stage_path_ref(record.stage_key.absolute_stage_filepath.c_str());
  const StringRefNull prim_path_ref(record.stage_key.prim_path_filter.c_str());
  const GeometryCacheKey key = usd_geometry_cache_key_for_mesh(
      stage_path_ref, "", prim_path_ref, time_code, mesh);
  result.sampled = update_draw_instance_geometry_fast_path_cache(draw_inst, key, mesh, frame);
  if (result.sampled) {
    set_mesh_transforms_and_motion(draw_inst, record, mesh);
  }
  result.content_changed = result.sampled;
  return result;
}

bool USDDirectDraw::request_async_animated_prim_for_frame(Scene *scene,
                                                          StageRecord &record,
                                                          DrawInstance &draw_inst,
                                                          const pxr::UsdTimeCode time_code,
                                                          const int /*frame*/)
{
  return request_async_animated_prim_path_for_frame(
      scene, async_owner_path_for_draw_instance(draw_inst), record.placement.source, time_code);
}

void USDDirectDraw::draw_instances(MutableSpan<DrawInstance> draw_instances,
                                   draw::Manager &manager,
                                   workbench::SceneResources &scene_resources,
                                   workbench::Instance &instance,
                                   const int current_frame)
{
  for (DrawInstance &draw_inst : draw_instances) {
    if (!draw_inst.geometry || !draw_inst.geometry->batch) {
      continue;
    }
    geometry_cache_mark_used(draw_inst.geometry_key, current_frame);
    if (draw_inst.has_material_cache_reference) {
      material_cache_mark_used(draw_inst.material_key, current_frame);
    }

    MaterialData &material_data = material_data_for_geometry(draw_inst);
    const WorkbenchMaterialData workbench_material_data = usd_direct_workbench_material_from_data(
        material_data);
    workbench::Material material = workbench_material_from_data(workbench_material_data);

    scene_resources.material_buf.append(material);
    const int material_index = scene_resources.material_buf.size() - 1;

    const bool in_front = false;

    DrawCallbackData callback_data;
    callback_data.batch = draw_inst.geometry->batch;
    callback_data.material_index = material_index;

    workbench::MaterialTexture texture;
    if (workbench_material_data.has_base_color_texture()) {
      texture = workbench_texture_from_data(material_data, workbench_material_data);
      callback_data.texture = &texture;
    }

    submit_resource_handle_ranges_for_draw_instance(
        manager, draw_inst, false, [&](const ResourceHandleRange handle_range) {
          callback_data.handle_range = handle_range;
          /* Keep the USD background opaque in Workbench until a sorted transparent/X-Ray path
           * exists; otherwise overlays can bleed through freshly submitted stages. */
          workbench::external_draw_to_mesh_pass(
              instance, in_front, false, false, draw_mesh_pass_callback, &callback_data);
        });
  }
}

void USDDirectDraw::draw_instances_eevee(MutableSpan<DrawInstance> draw_instances,
                                         draw::Manager &manager,
                                         eevee::Instance &instance,
                                         const int current_frame)
{
  for (DrawInstance &draw_inst : draw_instances) {
    if (!draw_inst.geometry || !draw_inst.geometry->batch) {
      continue;
    }
    geometry_cache_mark_used(draw_inst.geometry_key, current_frame);
    if (draw_inst.has_material_cache_reference) {
      material_cache_mark_used(draw_inst.material_key, current_frame);
    }

    MaterialData &material_data = material_data_for_geometry(draw_inst);
    GPUMaterial *material = usd_direct_eevee_material_from_data(material_data);
    if (usd_direct_eevee_material_is_compiling(material_data)) {
      /* Draw again so the compiled shader replaces the default material. */
      DRW_viewport_request_redraw();
    }
    if (material == nullptr || GPU_material_status(material) != GPU_MAT_SUCCESS) {
      continue;
    }

    const float3 center = math::transform_point(transforms_for_draw_instance(draw_inst).first(),
                                                draw_inst.geometry->bounds_center);
    const float sorting_value = eevee::external_sorting_value_from_center(instance, center);
    const uint32_t passes = eevee::external_mesh_passes_from_material(material);

    /* EEVEE shadow tiles still rely on stable resource bounds. */
    const uint32_t surface_passes = passes & ~eevee::EXTERNAL_MESH_PASS_SHADOW;
    const bool motion_blur_enabled = eevee::external_motion_blur_enabled(instance);
    if (motion_blur_enabled) {
      log_motion_diagnostic(draw_inst);
    }
    const bool has_motion = motion_blur_enabled && draw_instance_has_eevee_motion(draw_inst);
    Vector<ResourceHandle> handles = resource_handles_for_draw_instance(manager, draw_inst, false);
    if (has_motion) {
      submit_eevee_motion_for_handles(instance, draw_inst, handles.as_span());
    }
    for (const ResourceHandleRange handle_range :
         group_resource_handles(manager, Span<ResourceHandle>(handles.data(), handles.size())))
    {
      eevee::external_draw_to_mesh_passes(instance,
                                          material,
                                          draw_inst.geometry->batch,
                                          handle_range,
                                          sorting_value,
                                          surface_passes,
                                          has_motion);
    }
  }
}

void USDDirectDraw::debug_submit_scene_resource_handles(Scene *scene,
                                                        draw::Manager &manager,
                                                        const int current_frame)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return;
  }
  SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return;
  }

  for (StageRecord &record : cache->stage_records) {
    for (DrawInstance &draw_inst : record.draw_instances) {
      if (draw_inst.geometry == nullptr) {
        continue;
      }
      geometry_cache_mark_used(draw_inst.geometry_key, current_frame);
      if (draw_inst.has_material_cache_reference) {
        material_cache_mark_used(draw_inst.material_key, current_frame);
      }
      resource_handle_ranges_for_draw_instance(manager, draw_inst, true);
    }
  }
}

USDPerFrameDispatchStats USDDirectDraw::debug_resample_animated_for_frame(Scene *scene,
                                                                          const int frame)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return {};
  }
  SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return {};
  }

  USDPerFrameDispatchStats aggregate_stats;
  bool saw_record = false;
  bool all_records_skipped = true;
  for (StageRecord &record : cache->stage_records) {
    if (record.stage_key.absolute_stage_filepath.empty() || record.dirty) {
      continue;
    }
    ensure_stage_time_metadata_for_record(record);
    const pxr::UsdTimeCode time_code = usd_time_code_for_stage_record(record, scene);
    const USDPerFrameDispatchStats stats = resample_animated_for_frame(
        scene, record, time_code, frame);
    saw_record = true;
    all_records_skipped &= stats.skipped_unchanged_time;
    aggregate_stats.static_skipped += stats.static_skipped;
    aggregate_stats.sync_count += stats.sync_count;
    aggregate_stats.async_count += stats.async_count;
    aggregate_stats.content_changed |= stats.content_changed;
  }
  aggregate_stats.skipped_unchanged_time = saw_record && all_records_skipped;
  return aggregate_stats;
}

int USDDirectDraw::debug_stage_record_count_for_scene(Scene *scene) const
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return 0;
  }
  const SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return 0;
  }
  return int(cache->stage_records.size());
}

int USDDirectDraw::debug_stage_record_count_for_source(Scene *scene,
                                                       const USDSourceKey &source) const
{
  return source_record_count(scene, source);
}

Span<DrawInstance> USDDirectDraw::debug_reload_source(Scene *scene, const USDSourceKey &source)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return {};
  }
  Span<DrawInstance> instances;
  for (StageRecord *record : ensure_source_records(scene, source)) {
    record->dirty = false;
    reload_stage_data(scene, *record);
    if (instances.is_empty()) {
      instances = record->draw_instances.as_span();
    }
  }
  return instances;
}

int USDDirectDraw::source_record_count(Scene *scene, const USDSourceKey &source) const
{
  scene = original_scene_for_key(scene);
  const SceneCache *cache = scene != nullptr ? scene_caches_.lookup_ptr(scene) : nullptr;
  int count = 0;
  if (cache != nullptr) {
    for (const StageRecord &record : cache->stage_records) {
      count += record.placement.source == source;
    }
  }
  return count;
}

void USDDirectDraw::debug_sync_collection_instance_records(Scene *scene)
{
  sync_collection_instance_records_for_scene(scene);
}

void USDDirectDraw::debug_set_collection_instance_owner(Scene *scene, const Object *owner)
{
  scene = original_scene_for_key(scene);
  SceneCache *cache = scene != nullptr ? scene_caches_.lookup_ptr(scene) : nullptr;
  if (cache == nullptr) {
    return;
  }
  for (StageRecord &record : cache->stage_records) {
    record.placement.owner = owner;
    record.is_collection_instance = true;
  }
}

bool USDDirectDraw::debug_first_scene_material_uses_loaded_normal_texture(Scene *scene)
{
  scene = original_scene_for_key(scene);
  if (scene == nullptr) {
    return false;
  }

  SceneCache *cache = scene_caches_.lookup_ptr(scene);
  if (cache == nullptr) {
    return false;
  }

  for (StageRecord &record : cache->stage_records) {
    if (!record.draw_instances.is_empty()) {
      return material_data_for_geometry(record.draw_instances.first()).has_loaded_normal_texture();
    }
  }
  return false;
}

Vector<ResourceHandleRange> USDDirectDraw::debug_group_resource_handles(
    draw::Manager &manager, const Span<ResourceHandle> handles)
{
  return group_resource_handles(manager, handles);
}

bool USDDirectDraw::debug_draw_instance_has_eevee_motion(const DrawInstance &draw_inst)
{
  return draw_instance_has_eevee_motion(draw_inst);
}

MotionShutter USDDirectDraw::debug_motion_shutter_for_scene(const Scene *scene)
{
  return motion_shutter_for_scene(scene);
}

}  // namespace blender::draw::usd_direct
