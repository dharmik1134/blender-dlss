/* SPDX-FileCopyrightText: 2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw
 */

#include "DNA_userdef_types.h"

#include "BKE_image.hh"
#include "BKE_image_gpu.hh"
#include "BKE_paint.hh"
#include "BKE_paint_bvh.hh"

#include "BLI_math_base_c.hh"
#include "BLI_task.hh"
#include "BLI_time.hh"

#include "GPU_compute.hh"
#include "GPU_shader.hh"
#include "GPU_texture.hh"

#include "draw_common.hh"
#include "draw_context_private.hh"
#include "draw_debug.hh"
#include "draw_defines.hh"
#include "draw_manager.hh"
#include "draw_meshlet.hh"
#include "draw_pass.hh"
#include "draw_shader.hh"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <string>

namespace blender::draw {

std::atomic<uint32_t> Manager::global_sync_counter_ = 1;

Manager::~Manager()
{
  for (gpu::Texture *texture : acquired_textures) {
    /* Decrease refcount and free if 0. */
    GPU_texture_free(texture);
  }
}

void Manager::begin_sync(Object *object_active)
{
  /* Add 2 to always have a non-null number even in case of overflow. */
  sync_counter_ = (global_sync_counter_ += 2);

  matrix_buf.swap();
  bounds_buf.swap();
  infos_buf.swap();
  meshlet_buf.swap();
  meshlet_instance_buf.swap();

  matrix_buf.current().trim_to_next_power_of_2(resource_len_);
  bounds_buf.current().trim_to_next_power_of_2(resource_len_);
  infos_buf.current().trim_to_next_power_of_2(resource_len_);
  meshlet_buf.current().trim_to_next_power_of_2(meshlet_len_);
  meshlet_instance_buf.current().trim_to_next_power_of_2(meshlet_instance_len_);
  attributes_buf.trim_to_next_power_of_2(attribute_len_);

  /* TODO: This means the reference is kept until further redraw or manager tear-down. Instead,
   * they should be released after each draw loop. But for now, mimics old DRW behavior. */
  for (gpu::Texture *texture : acquired_textures) {
    /* Decrease refcount and free if 0. */
    GPU_texture_free(texture);
  }

  acquired_textures.clear();
  deferred_textures_.clear();
  layer_attributes.clear();

/* For some reason, if this uninitialized data pattern was enabled (ie release asserts enabled),
 * The viewport just gives up rendering objects on ARM64 devices. Possibly Mesa GLOn12-related. */
#if !defined(NDEBUG) && !defined(_M_ARM64)
  /* Detect uninitialized data. */
  memset(matrix_buf.current().data(),
         0xF0,
         matrix_buf.current().size() * sizeof(*matrix_buf.current().data()));
  memset(bounds_buf.current().data(),
         0xF0,
         matrix_buf.current().size() * sizeof(*bounds_buf.current().data()));
  memset(infos_buf.current().data(),
         0xF0,
         matrix_buf.current().size() * sizeof(*infos_buf.current().data()));
  memset(meshlet_buf.current().data(),
         0xF0,
         meshlet_buf.current().size() * sizeof(*meshlet_buf.current().data()));
  memset(meshlet_instance_buf.current().data(),
         0xF0,
         meshlet_instance_buf.current().size() * sizeof(*meshlet_instance_buf.current().data()));
#endif
  resource_len_ = 0;
  resource_objects_.clear();
  attribute_len_ = 0;
  meshlet_len_ = 0;
  meshlet_count_max_ = 0;
  meshlet_instance_len_ = 0;
  /* TODO(fclem): Resize buffers if too big, but with an hysteresis threshold. */

  this->object_active = object_active;

  /* Init the 0 resource. */
  resource_handle(float4x4::identity());
}

void Manager::sync_layer_attributes()
{
  /* Sort the attribute IDs - the shaders use binary search. */
  Vector<uint32_t> id_list;

  id_list.reserve(layer_attributes.size());

  for (uint32_t id : layer_attributes.keys()) {
    id_list.append(id);
  }

  std::ranges::sort(id_list);

  /* Look up the attributes. */
  int count = 0, size = layer_attributes_buf.end() - layer_attributes_buf.begin();

  for (uint32_t id : id_list) {
    if (layer_attributes_buf[count].sync(
            drw_get().scene, drw_get().view_layer, layer_attributes.lookup(id)))
    {
      /* Check if the buffer is full. */
      if (++count == size) {
        break;
      }
    }
  }

  layer_attributes_buf[0].buffer_length = count;
}

void Manager::load_deferred_textures()
{
  if (deferred_textures_.is_empty()) {
    return;
  }

  GPU_debug_group_begin("Texture Loading");

  /* Load files from disk in a multithreaded manner. Allow better parallelism. */
  threading::parallel_for(deferred_textures_.index_range(), 1, [&](const IndexRange range) {
    for (const int i : range) {
      DeferredTexture &deferred = *deferred_textures_[i];
      BKE_image_get_tile(deferred.image, 0);
      threading::isolate_task([&]() {
        ImBuf *imbuf = BKE_image_acquire_ibuf(deferred.image, deferred.image_user, nullptr);
        BKE_image_release_ibuf(deferred.image, imbuf, nullptr);
      });
    }
  });

  /* Avoid any leftover bind before GPU texture creation which could cause assert
   * about missing specialization constants. */
  GPU_shader_unbind();

  /* Upload to the GPU (create gpu::Texture). This part still requires a valid GPU context and
   * is not easily parallelized. */
  for (std::unique_ptr<DeferredTexture> &deferred : deferred_textures_) {
    const ImageGPUTextures textures = BKE_image_acquire_gpu_material_texture(
        deferred->image, deferred->image_user, deferred->use_tile_mapping, false);
    deferred->texture = textures.texture;
    deferred->tile_mapping = textures.tile_mapping;
    hold_texture(textures.texture);
    hold_texture(textures.tile_mapping);
  }

  GPU_debug_group_end();
}

void Manager::end_sync()
{
  GPU_debug_group_begin("Manager.end_sync");

  load_deferred_textures();

  sync_layer_attributes();

  matrix_buf.current().push_update();
  bounds_buf.current().push_update();
  infos_buf.current().push_update();
  /* The instance buffer is filled by `meshlet_register` at submit time; pushing the trimmed buffer
   * here keeps the GPU copy valid for the `instance_len == 0` (no meshlets) case, where
   * the visibility pass reads none of it. */
  meshlet_instance_buf.current().push_update();
  attributes_buf.push_update();
  layer_attributes_buf.push_update();

  /* Useful for debugging the following resource finalize. But will trigger the drawing of the GPU
   * debug draw/print buffers for every frame. Not nice for performance. */
  // debug_bind();

  DRW_submission_start();

  /* Dispatch compute to finalize the resources on GPU. Save a bit of CPU time. */
  uint thread_groups = divide_ceil_u(resource_len_, DRW_FINALIZE_GROUP_SIZE);
  gpu::Shader *shader = DRW_shader_draw_resource_finalize_get();
  GPU_shader_bind(shader);
  GPU_shader_uniform_1i(shader, "resource_len", resource_len_);
  GPU_storagebuf_bind(matrix_buf.current(), GPU_shader_get_ssbo_binding(shader, "matrix_buf"));
  GPU_storagebuf_bind(bounds_buf.current(), GPU_shader_get_ssbo_binding(shader, "bounds_buf"));
  GPU_storagebuf_bind(infos_buf.current(), GPU_shader_get_ssbo_binding(shader, "infos_buf"));
  GPU_compute_dispatch(shader, thread_groups, 1, 1);
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);

  DRW_submission_end();

  GPU_debug_group_end();
}

void Manager::debug_bind()
{
  gpu::StorageBuf *gpu_buf = DebugDraw::get().gpu_draw_buf_get();
  if (gpu_buf == nullptr) {
    return;
  }
  GPU_storagebuf_bind(gpu_buf, DRW_DEBUG_DRAW_SLOT);
#ifndef DISABLE_DEBUG_SHADER_PRINT_BARRIER
  /* Add a barrier to allow multiple shader writing to the same buffer. */
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
#endif
}

void Manager::resource_bind()
{
  GPU_storagebuf_bind(matrix_buf.current(), DRW_OBJ_MAT_SLOT);
  GPU_storagebuf_bind(infos_buf.current(), DRW_OBJ_INFOS_SLOT);
  GPU_storagebuf_bind(attributes_buf, DRW_OBJ_ATTR_SLOT);
  GPU_uniformbuf_bind(layer_attributes_buf, DRW_LAYER_ATTR_UBO_SLOT);
}

uint64_t Manager::fingerprint_get()
{
  /* Covers a new sync cycle, added/removed resources, the max meshlet count — the latter is the
   * visibility pass's bit stride, so a split mesh registered after the pass ran must invalidate
   * the view — and the registered instance count, which grows within a frame as each pass
   * registers its own instances; a view must redispatch once instances were added after it last
   * ran, or its per-instance bits stay stale and out of range.
   *
   * Exact bit-packing (no hash): 16 bits per field (65535 each). The counter is `+2` per sync
   * (init 1), so its low bit is constant; the field stores the dense event index
   * `(sync_counter_ + 1) / 2` (off-by-one so a fresh, unsynced manager still yields a non-zero
   * fingerprint the pass can distinguish from its zeroed one). The counter only needs to differ
   * between two checks of the same view, a few sync events apart; aliasing (65536 events with
   * unchanged counts, or a count above the field range) costs one stale frame, corrected by the
   * next change. */
  return uint64_t(((sync_counter_ + 1u) / 2u) & 0xFFFFu) |
         (uint64_t(resource_len_ & 0xFFFFu) << 16) |
         (uint64_t(meshlet_count_max_ & 0xFFFFu) << 32) |
         (uint64_t(meshlet_instance_len_ & 0xFFFFu) << 48);
}

ResourceHandleRange Manager::unique_handle_for_sculpt(const ObjectRef &ref)
{
  if (ref.sculpt_handle_.is_valid()) {
    return ref.sculpt_handle_;
  }
  const bke::pbvh::Tree &pbvh = *bke::object::pbvh_get(*ref.object);
  const Bounds<float3> bounds = bke::pbvh::bounds_get(pbvh);
  const float3 center = math::midpoint(bounds.min, bounds.max);
  const float3 half_extent = bounds.max - center;
  /* WORKAROUND: Instead of breaking const correctness everywhere, we only break it for this. */
  const_cast<ObjectRef &>(ref).sculpt_handle_ = resource_handle(
      ref, nullptr, &center, &half_extent);
  return ref.sculpt_handle_;
}

void Manager::compute_visibility(View &view)
{
  bool freeze_culling = (USER_DEVELOPER_TOOL_TEST(&U, use_viewport_debug) && drw_get().v3d &&
                         (drw_get().v3d->debug_flag & V3D_DEBUG_FREEZE_CULLING) != 0);

  BLI_assert_msg(view.manager_fingerprint_ != this->fingerprint_get(),
                 "Resources did not changed, no need to update");

  view.manager_fingerprint_ = this->fingerprint_get();

  view.bind();
  view.compute_visibility(bounds_buf.current(),
                          infos_buf.current(),
                          resource_len_,
                          freeze_culling,
                          matrix_buf.current(),
                          meshlet_buf.current(),
                          meshlet_instance_buf.current(),
                          meshlet_instance_len_);
}

void Manager::ensure_visibility(View &view)
{
  if (view.manager_fingerprint_ != this->fingerprint_get()) {
    compute_visibility(view);
  }
}

void Manager::generate_commands(PassMain &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  BLI_assert_msg((pass.manager_fingerprint_ != this->fingerprint_get()) ||
                     (pass.view_fingerprint_ != view.fingerprint_get()),
                 "Resources and view did not changed no need to update");
  BLI_assert_msg((view.manager_fingerprint_ == this->fingerprint_get()) &&
                     (view.fingerprint_get() != 0),
                 "Resources or view changed, but compute_visibility was not called");

  pass.manager_fingerprint_ = this->fingerprint_get();
  pass.view_fingerprint_ = view.fingerprint_get();

  pass.draw_commands_buf_.generate_commands(pass.headers_,
                                            pass.commands_,
                                            view.get_visibility_buffer(),
                                            view.visibility_word_per_draw(),
                                            view.view_len_,
                                            pass.use_custom_ids,
                                            meshlet_buf.current(),
                                            meshlet_instance_buf.current(),
                                            view.get_meshlet_visibility_buffer(),
                                            max_uu(1, meshlet_count_max_));
}

void Manager::generate_commands(PassSortable &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  pass.sort();
  generate_commands(static_cast<PassMain &>(pass), view);
}

void Manager::generate_commands(PassSimple &pass)
{
  if (pass.is_empty()) {
    return;
  }

  BLI_assert_msg(pass.manager_fingerprint_ != this->fingerprint_get(),
                 "Resources did not changed since last generate_command, no need to update");
  pass.manager_fingerprint_ = this->fingerprint_get();

  pass.draw_commands_buf_.generate_commands(pass.headers_, pass.commands_, pass.sub_passes_);
}

void Manager::warm_shader_specialization(PassMain &pass)
{
  if (pass.is_empty()) {
    return;
  }
  command::RecordingState state;
  pass.warm_shader_specialization(state);
}

void Manager::warm_shader_specialization(PassSimple &pass)
{
  if (pass.is_empty()) {
    return;
  }
  command::RecordingState state;
  pass.warm_shader_specialization(state);
}

void Manager::submit_only(PassMain &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }
  BLI_assert_msg(pass.manager_fingerprint_ != 0, "generate_command was not called on this pass");
  BLI_assert_msg(pass.manager_fingerprint_ == this->fingerprint_get(),
                 "Resources changed since last generate_command");
  /* The function generate_commands needs to be called for each view this pass is going to be
   * submitted with. This is because the commands are stored inside the pass and not per view. */
  BLI_assert_msg(pass.view_fingerprint_ == view.fingerprint_get(),
                 "View have changed since last generate_commands or "
                 "submitting with a different view");

  debug_bind();

  command::RecordingState state;
  state.inverted_view = view.is_inverted();

  view.bind();
  pass.draw_commands_buf_.bind(state);

  resource_bind();

  pass.submit(state);

  state.cleanup();
}

void Manager::submit(PassMain &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  /* Register the pass meshes before compute_visibility reads the meshlet buffers. */
  meshlets_register_pass(pass);

  if (view.manager_fingerprint_ != this->fingerprint_get()) {
    compute_visibility(view);
  }

  if (pass.manager_fingerprint_ != this->fingerprint_get() ||
      pass.view_fingerprint_ != view.fingerprint_get())
  {
    generate_commands(pass, view);
  }

  this->submit_only(pass, view);

  debug_dump(pass, view);
}

void Manager::submit(PassSortable &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  pass.sort();

  this->submit(static_cast<PassMain &>(pass), view);
}

void Manager::submit(PassSimple &pass, bool inverted_view)
{
  if (pass.is_empty()) {
    return;
  }

  meshlets_register_pass(pass);

  if (!pass.has_generated_commands()) {
    generate_commands(pass);
  }

  debug_bind();

  command::RecordingState state;
  state.inverted_view = inverted_view;

  pass.draw_commands_buf_.bind(state);

  resource_bind();

  pass.submit(state);

  state.cleanup();
}

void Manager::submit(PassSimple &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  debug_bind();

  view.bind();

  this->submit(pass, view.is_inverted());
}

Manager::SubmitDebugOutput Manager::submit_debug(PassSimple &pass, View &view)
{
  submit(pass, view);

  pass.draw_commands_buf_.resource_id_buf_.read();

  Manager::SubmitDebugOutput output;
  output.resource_id = {pass.draw_commands_buf_.resource_id_buf_.data(),
                        pass.draw_commands_buf_.resource_id_count_};
  /* There is no command data for PassSimple. */
  output.commands = {nullptr, 0};
  /* There is no visibility data for PassSimple. */
  output.visibility = {static_cast<uint *>(view.get_visibility_buffer().data()), 0};
  return output;
}

Manager::SubmitDebugOutput Manager::submit_debug(PassMain &pass, View &view)
{
  submit(pass, view);

  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);

  pass.draw_commands_buf_.resource_id_buf_.read();
  view.get_visibility_buffer().read();
  pass.draw_commands_buf_.command_buf_.read();
  Manager::SubmitDebugOutput output;
  output.resource_id = {pass.draw_commands_buf_.resource_id_buf_.data(),
                        pass.draw_commands_buf_.resource_id_entry_count_};
  output.visibility = {static_cast<uint *>(view.get_visibility_buffer().data()),
                       divide_ceil_u(resource_len_, 32)};
  output.commands = {pass.draw_commands_buf_.command_buf_.data(),
                     pass.draw_commands_buf_.group_count_ * 2 *
                         pass.draw_commands_buf_.meshlet_max_};
  return output;
}

Manager::DataDebugOutput Manager::data_debug()
{
  matrix_buf.current().read();
  bounds_buf.current().read();
  infos_buf.current().read();
  meshlet_buf.current().read();
  meshlet_instance_buf.current().read();

  Manager::DataDebugOutput output;
  output.matrices = {matrix_buf.current().data(), resource_len_};
  output.bounds = {bounds_buf.current().data(), resource_len_};
  output.infos = {infos_buf.current().data(), resource_len_};
  output.meshlets = {meshlet_buf.current().data(), meshlet_len_};
  output.meshlet_instances = {meshlet_instance_buf.current().data(), meshlet_instance_len_};
  return output;
}
namespace {

/** `Manager::debug_dump` environment configuration, read once per process. */
struct DebugDumpEnv {
  bool enabled = false;
  std::string dir;
  uint limit = 8;
  /** Number of pass submissions to skip before the first dump (viewport warm-up). */
  uint skip = 0;
  std::string pass_filter;

  static const DebugDumpEnv &get()
  {
    static const DebugDumpEnv env = [] {
      DebugDumpEnv result;
      const char *dir = getenv("DRW_DEBUG_DUMP_DIR");
      if (dir != nullptr && dir[0] != '\0') {
        result.enabled = true;
        result.dir = dir;
      }
      const char *limit = getenv("DRW_DEBUG_DUMP_LIMIT");
      if (limit != nullptr && limit[0] != '\0') {
        result.limit = max_uu(1, static_cast<uint>(std::atoi(limit)));
      }
      const char *pass = getenv("DRW_DEBUG_DUMP_PASS");
      if (pass != nullptr && pass[0] != '\0') {
        result.pass_filter = pass;
      }
      const char *skip = getenv("DRW_DEBUG_DUMP_SKIP");
      if (skip != nullptr && skip[0] != '\0') {
        result.skip = static_cast<uint>(std::atoi(skip));
      }
      return result;
    }();
    return env;
  }
};

void debug_dump_matrix(std::ostream &out, const float4x4 &mat)
{
  for (int row = 0; row < 4; row++) {
    out << "    " << mat[row][0] << " " << mat[row][1] << " " << mat[row][2] << " " << mat[row][3] << "\n";
  }
}

}  // namespace

void Manager::debug_dump(PassMain &pass, View &view)
{
  const DebugDumpEnv &env = DebugDumpEnv::get();
  debug_dump_count_++;
  if (!env.enabled) {
    return;
  }
  const uint dumps_done = debug_dump_count_ - env.skip;
  if (dumps_done < 1 || dumps_done > env.limit) {
    return;
  }
  if (!env.pass_filter.empty() && strstr(pass.debug_name, env.pass_filter.c_str()) == nullptr) {
    return;
  }

  const DataDebugOutput data = data_debug();

  command::DrawMultiBuf &buf = pass.draw_commands_buf_;
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  buf.command_buf_.read();
  buf.instance_count_buf_.read();
  buf.resource_id_buf_.read();
  view.get_visibility_buffer().read();
  view.get_meshlet_visibility_buffer().read();

  const uint visibility_words = divide_ceil_u(resource_len_, 32) *
                                max_uu(1, uint(view.visibility_word_per_draw()));
  const uint meshlet_vis_words = divide_ceil_u(meshlet_instance_len_, 32);
  const uint command_slots = buf.group_count_ * 2 * buf.meshlet_max_;
  const uint resource_ids_len = buf.resource_id_entry_count_;

  auto visibility_bit = [&](uint resource_id, uint view_id) {
    const uint *vis = view.get_visibility_buffer().data();
    const uint words_per_draw = uint(view.visibility_word_per_draw());
    if (words_per_draw == 0) {
      return (vis[resource_id / 32] >> (resource_id % 32)) & 1u;
    }
    const uint word = (resource_id / 32) * words_per_draw + (view_id / 32);
    return (vis[word] >> (view_id % 32)) & 1u;
  };

  std::string pass_name = pass.debug_name;
  for (char &c : pass_name) {
    if (c == ' ' || c == '/') {
      c = '_';
    }
  }
  const std::string path = env.dir + "/drw_dump_" + std::to_string(dumps_done) + "_" +
                           pass_name + ".txt";
  std::ofstream out(path);
  if (!out) {
    fprintf(stderr, "DRW debug dump: cannot open %s\n", path.c_str());
    return;
  }

  out << "== DRW debug dump " << debug_dump_count_ << " ==\n";
  out << "time: " << BLI_time_now_seconds() << "\n";
  out << "pass: " << pass.debug_name << "\n";
  out << "view: " << view.debug_name_ << " (len=" << view.view_len_ << ")\n";
  out << "manager: sync=" << sync_counter_ << " resources=" << resource_len_
      << " meshlets=" << meshlet_len_ << " meshlet_instances=" << meshlet_instance_len_
      << " meshlet_max=" << meshlet_count_max_ << " fingerprint=0x" << std::hex
      << fingerprint_get() << std::dec << "\n";
  out << "near=" << view.near_clip(0) << " far=" << view.far_clip(0)
      << " pos=(" << view.location(0).x << "," << view.location(0).y << "," << view.location(0).z
      << ")\n";
  out << "viewmat:\n";
  debug_dump_matrix(out, view.viewmat(0));
  out << "winmat:\n";
  debug_dump_matrix(out, view.winmat(0));

  out << "\n--- resources (id: index random flags | bounds_min bounds_max | visible drawn meshlet_instances) ---\n";
  for (uint i = 0; i < resource_len_; i++) {
    const ObjectInfos &infos = data.infos[i];
    const ObjectBounds &bounds = data.bounds[i];
    const bool visible = (visibility_bit(i, 0) != 0);
    uint drawn = 0;
    for (uint k = 0; k < resource_ids_len; k++) {
      if (buf.resource_id_buf_[k] == i) {
        drawn++;
      }
    }
    std::string instances;
    for (uint j = 0; j < meshlet_instance_len_; j++) {
      if (data.meshlet_instances[j].resource_id == i) {
        const bool inst_visible = (view.get_meshlet_visibility_buffer()[j / 32] >> (j % 32)) & 1;
        if (!instances.empty()) {
          instances += ",";
        }
        instances += std::to_string(j) + (inst_visible ? ":1" : ":0");
      }
    }
    const Object *object = (i < resource_objects_.size()) ? resource_objects_[i] : nullptr;
    out << "[" << std::setw(4) << i << "]"
        << (object ? (std::string(" name=") + object->id.name) : std::string(" name=<loose>"))
        << " random=" << infos.random << " flags=" << (uint)infos.flag;
    if (drw_bounds_are_valid(bounds)) {
      out << " bounds=(" << bounds.bounding_min() << ") (" << bounds.bounding_max() << ")";
    }
    else {
      out << " bounds=INVALID";
    }
    out << " visible=" << (visible ? 1 : 0) << " drawn=" << drawn;
    if (!instances.empty()) {
      out << " inst=" << instances;
    }
    out << "\n";
    out << "    model:\n";
    debug_dump_matrix(out, data.matrices[i].model);
  }

  out << "\n--- visibility bits (" << visibility_words << " words; 1 = visible) ---\n";
  for (uint w = 0; w < visibility_words; w++) {
    out << "word[" << w << "] = 0x" << std::hex << std::uppercase
        << view.get_visibility_buffer()[w] << std::dec << std::nouppercase << "\n";
  }

  out << "\n--- meshlet visibility bits (" << meshlet_vis_words << " words; 1 = visible) ---\n";
  for (uint w = 0; w < meshlet_vis_words; w++) {
    out << "word[" << w << "] = 0x" << std::hex << std::uppercase
        << view.get_meshlet_visibility_buffer()[w] << std::dec << std::nouppercase << "\n";
  }

  out << "\n--- prototypes (idx: group res custom_id len) ---\n";
  for (uint i = 0; i < buf.prototype_count_; i++) {
    const command::DrawPrototype &proto = buf.prototype_buf_[i];
    out << "[" << i << "] group=" << proto.group_id << " res=" << proto.res_id
        << " custom_id=" << proto.custom_id << " len=" << proto.instance_len << "\n";
  }

  out << "\n--- groups (id: next start len front_len m_off m_cnt v_first v_len base batch) ---\n";
  for (uint i = 0; i < buf.group_count_; i++) {
    const command::DrawGroup &group = buf.group_buf_[i];
    out << "[" << i << "] next=" << group.next << " start=" << group.start << " len=" << group.len
        << " front_len=" << group.front_facing_len << " m_off=" << group.meshlet_offset
        << " m_cnt=" << group.meshlet_count << " v_first=" << (int)group.desc.vertex_first
        << " v_len=" << group.desc.vertex_len << " base=" << group.base_index
        << " batch=" << (const void *)group.desc.batch << "\n";
  }

  out << "\n--- commands (slot: group facing meshlet v_len i_len v_first i_first base) ---\n";
  for (uint s = 0; s < command_slots; s++) {
    const DrawCommand &cmd = buf.command_buf_[s];
    out << "[" << std::setw(3) << s << "] g=" << s / (2 * buf.meshlet_max_)
        << " facing=" << ((s / buf.meshlet_max_) % 2 == 0 ? "front" : "back")
        << " m=" << (s % buf.meshlet_max_) << " v_len=" << cmd.array.vertex_len
        << " i_len=" << cmd.array.instance_len << " v_first=" << cmd.array.vertex_first
        << " i_first=" << cmd.array.instance_first << " base=" << cmd.indexed.base_index
        << "\n";
  }

  out << "\n--- instance counters (per command slot) ---\n";
  for (uint s = 0; s < command_slots; s++) {
    out << buf.instance_count_buf_[s] << " ";
  }
  out << "\n";

  out << "\n--- resource ids (drawn instance list; custom_ids=" << (pass.use_custom_ids ? 1 : 0)
      << ", " << resource_ids_len << " entries) ---\n";
  for (uint k = 0; k < resource_ids_len; k++) {
    out << buf.resource_id_buf_[k] << " ";
  }
  out << "\n";
}

MeshletID Manager::meshlet_register(Batch *batch, ResourceID resource_id)
{
  /* Procedural draw-meshes are whole-batch instanced draws whose batch is a per-context dummy;
   * they have no extracted meshlets and are culled at object level, so they register nothing. */
  if (batch->batch_prim_ != GPU_PRIM_NONE) {
    return 0;
  }
  const Span<DrawMeshlet> meshlets = batch->meshlets();
  const uint meshlet_count = uint(meshlets.size());
  if (meshlet_count == 0) {
    return 0;
  }
  if (batch->meshlet_registered_sync_ != sync_counter_) {
    /* Not registered in the current sync yet: copy the meshlets into the dense array once and
     * reset the (batch, resource) instance dedup, so a re-registration in the next sync re-appends. */
    batch->meshlet_registered_sync_ = sync_counter_;
    batch->meshlet_id_ = meshlet_len_;
    batch->meshlet_instance_res_ = 0xFFFFFFFFu;
    for (const DrawMeshlet &draw_meshlet : meshlets) {
      meshlet_buf.current().get_or_resize(meshlet_len_) = draw_meshlet;
      meshlet_len_++;
    }
  }
  /* One `MeshletInstance` per meshlet of this batch under this resource. The range is distinct
   * per (batch, resource), so a multi-material object (one resource, several batches) gets a
   * non-overlapping range per batch instead of colliding in a per-resource slot. Re-registering
   * the same pair returns the cached range without re-appending. */
  if (batch->meshlet_instance_res_ != resource_id.index()) {
    batch->meshlet_instance_res_ = resource_id.index();
    batch->meshlet_instance_first_ = meshlet_instance_len_;
    for (uint j = 0; j < meshlet_count; j++) {
      meshlet_instance_buf.current().get_or_resize(meshlet_instance_len_) = MeshletInstance{
          batch->meshlet_id_ + j, resource_id.index()};
      meshlet_instance_len_++;
    }
    meshlet_count_max_ = max_uu(meshlet_count_max_, meshlet_count);
  }
  return batch->meshlet_instance_first_;
}

bool Manager::meshlets_register_commands(detail::PassBase<command::DrawCommandBuf> &pass_base)
{
  bool registered = false;
  for (const command::Header &header : pass_base.headers_) {
    if (header.type == command::Type::SubPass) {
      registered = this->meshlets_register_commands(
                       pass_base.sub_passes_[int64_t(header.index)]) ||
                   registered;
    }
    else if (header.type == command::Type::Draw) {
      const command::Draw &cmd = pass_base.commands_[int64_t(header.index)].draw;
      if (cmd.batch != nullptr && cmd.res_id.raw != 0) {
        this->meshlet_register(cmd.batch, cmd.res_id);
        registered = true;
      }
    }
  }
  return registered;
}

void Manager::meshlets_register_pass(PassSimple &pass)
{
  if (this->meshlets_register_commands(pass)) {
    meshlet_buf.current().push_update();
    meshlet_instance_buf.current().push_update();
  }
}

void Manager::meshlets_register_pass(PassMain &pass)
{
  command::DrawMultiBuf &buf = pass.draw_commands_buf_;
  bool registered = false;
  for (uint i = 0; i < buf.prototype_count_; i++) {
    const command::DrawPrototype &prototype = buf.prototype_buf_[i];
    if (prototype.res_id == 0) {
      continue;
    }
    command::DrawGroup &group = buf.group_buf_[prototype.group_id];
    if (group.desc.batch != nullptr) {
      Batch *mesh = group.desc.batch;
      const uint first = meshlet_register(mesh, prototype.res_id);
      /* Mirror `meshlet_register`'s per-resource range onto the group and extend it over every
       * resource of the group: a group can hold several resources (e.g. one mesh drawn by
       * several objects), each contributing its own contiguous instance range. Procedural meshes
       * register nothing and keep the zeroed whole-batch fallback; groups with a custom vertex
       * replace the requested range and they keep the whole-group fallback too. */
      const bool custom_range = (group.desc.vertex_len != 0) ||
                                (group.desc.vertex_first != 0 && group.desc.vertex_first != -1);
      if (mesh->batch_prim_ == GPU_PRIM_NONE && !custom_range) {
        const uint count = uint(mesh->meshlets().size());
        /* A fresh group (meshlet_count_ == 0) gets its own [first, first+count) range; a group
         * that already has a range (one mesh drawn by several objects under the same resource)
         * extends it to cover every contributing resource's instance range. */
        if (group.meshlet_count == 0) {
          group.meshlet_offset = first;
          group.meshlet_count = count;
        }
        else {
          const uint new_min = min_uu(first, group.meshlet_offset);
          const uint new_max = max_uu(first + count, group.meshlet_offset + group.meshlet_count);
          group.meshlet_offset = new_min;
          group.meshlet_count = new_max - new_min;
        }
      }
      registered = true;
    }
  }
  /* Update `meshlet_count_max_` to the widest group's meshlet count after the loop so the
   * `command_gen` shader's `instance_count_buf` and `command_buf` are sized for the widest
   * group, not just the per-batch meshlet count. */
  for (uint i = 0; i < buf.group_count_; i++) {
    meshlet_count_max_ = max_uu(meshlet_count_max_, buf.group_buf_[i].meshlet_count);
  }
  if (registered) {
    /* The group's meshlet range was rewritten on the CPU; re-upload so the GPU `command_gen`
     * reads the updated `meshlet_count` / `meshlet_offset` instead of the stale whole-batch
     * fallback. */
    pass.draw_commands_buf_.group_buf_.push_update();
    meshlet_buf.current().push_update();
    meshlet_instance_buf.current().push_update();
  }
}

}  // namespace blender::draw
