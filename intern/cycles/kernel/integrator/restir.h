/* SPDX-FileCopyrightText: 2011-2026 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "kernel/integrator/reservoir.h"
#include "kernel/integrator/state.h"
#include "kernel/integrator/shade_volume.h"

CCL_NAMESPACE_BEGIN

struct SpatialResampling {
  ccl_global const KernelWorkTile *tile;
  int radius;

  SpatialResampling(ccl_global const KernelWorkTile *ccl_restrict tile, const int radius)
  {
    this->tile = tile;
    this->radius = radius;
  }

  uint get_render_pixel_index(const int x, const int y) const
  {
    return (uint)tile->offset + x + y * tile->stride;
  }

  /* Get neighbors in a square. */
  uint3 get_neighbor(const float2 rand) const
  {
    const float2 offset = floor(rand * radius + 0.5f);

    const int x = tile->x + (int)offset.x;
    const int y = tile->y + (int)offset.y;

    if (x < tile->min_x || x > tile->max_x || y < tile->min_y || y > tile->max_y) {
      /* TODO(weizhen): this is wasting samples, but can we do better? For example overscan? */
      /* Out of bound. */
      return make_uint3(x, y, -1);
    }

    return make_uint3(x, y, get_render_pixel_index(x, y)); // !!!
  }

  static bool is_valid_neighbor(const ccl_private ShaderData *sd,
                                const ccl_private ShaderData *neighbor_sd)
  {
    /* TODO(weizhen): find a good criterion, for example the distance to the normal plane of sd.
     * Also check condition in `SpatialReuse.cs.slang`. */
    return (sd->object == neighbor_sd->object) && (sd->type == neighbor_sd->type);
  }
};

/* Start of a pixel's floats in the render buffer (all passes). */
ccl_device_forceinline ccl_global float *pixel_render_buffer(
    KernelGlobals kg, uint32_t render_pixel_index, ccl_global float *ccl_restrict render_buffer)
{
  const uint64_t render_buffer_offset = (uint64_t)render_pixel_index *
                                        kernel_data.film.pass_stride;

  return render_buffer + render_buffer_offset;
}

// TODO(Tri): Move elsewhere?
/* Per-pixel SSS exit record (is_exit [0]). */
ccl_device_inline const ccl_global float *restir_sss_exit_record(
    KernelGlobals kg, const uint32_t px, ccl_global float *ccl_restrict render_buffer)
{
  if (kernel_data.film.pass_restir_sss_exit == PASS_UNUSED) {
    return nullptr;
  }

  const ccl_global float *rec = pixel_render_buffer(kg, px, render_buffer) +
                                kernel_data.film.pass_restir_sss_exit;

  return (rec[0] > 0.0f) ? rec : nullptr;
}

/* Per-pixel volume scatter record (is_volume [8]). */
ccl_device_inline const ccl_global float *restir_volume_record(
    KernelGlobals kg, const uint32_t px, ccl_global float *ccl_restrict rb)
{
  if (kernel_data.film.pass_restir_sss_exit == PASS_UNUSED) { return nullptr; }
  const ccl_global float *rec = pixel_render_buffer(kg, px, rb) +
                                kernel_data.film.pass_restir_sss_exit + 8;

  return (rec[0] > 0.0f) ? rec : nullptr;
}

/* Throughput and volume stack at the primary surface hit (valid flag [31]). */
ccl_device_inline const ccl_global float *restir_surface_state_record(
    KernelGlobals kg, const uint32_t px, ccl_global float *ccl_restrict rb)
{
  if (kernel_data.film.pass_restir_sss_exit == PASS_UNUSED) {
    return nullptr;
  }
  const ccl_global float *base = pixel_render_buffer(kg, px, rb) +
                                 kernel_data.film.pass_restir_sss_exit;

  return (base[31] > 0.0f) ? base : nullptr;
}

/* Restore the primary path throughput and volume stack in the final-evaluation state,
 * so the shadow-ray sees the same volumetrics as the camera-ray. */
ccl_device_inline void restir_restore_surface_state(IntegratorState state,
                                                    const ccl_global float *base)
{
  INTEGRATOR_STATE_WRITE(state, path, throughput) = rgb_to_spectrum(
      make_float3(base[32], base[33], base[34]));

#ifdef __VOLUME__
  const ccl_global float *e = base + 19;
  for (int n = 0; n < 4; n++, e += 3) {
    VolumeStack entry;
    entry.object = (int)e[0];
    entry.shader = (int)((uint)e[1] | ((uint)e[2] << 16));

    integrator_state_write_volume_stack(state, n, entry);
    if (entry.shader == SHADER_NONE) {
      break;
    }
  }
#endif
}

ccl_device void integrator_final_volume(KernelGlobals kg, IntegratorState state,
                                        ccl_global float *ccl_restrict render_buffer,
                                        ccl_private SpatialReservoir *current,
                                        ccl_private Reservoir *reservoir,
                                        const ccl_global float *r)
{
  const float3 wi = make_float3(r[1], r[2], r[3]);
  const float3 P = make_float3(r[5], r[6], r[7]);
  const Spectrum direct_T = rgb_to_spectrum(make_float3(r[8], r[9], r[10]));
  const Spectrum unlit_throughput = zero_spectrum();

// ccl_debug_printf("integrator_final_volume(): VOLFINAL px=%u T=(%f,%f,%f) g=%f\n",
//     INTEGRATOR_STATE(state, path, render_pixel_index),
//     (double)r[8], (double)r[9], (double)r[10], (double)r[4]);

  /* Restore the volume stack, so the shadow ray sees the same volumes. */
  for (int i = 0; i < 4; i++) {
    VolumeStack e;
    e.object = (int)r[11 + 3 * i];
    e.shader = (int)((uint)r[12 + 3 * i] | ((uint)r[13 + 3 * i] << 16));
    integrator_state_write_volume_stack(state, i, e);

    if (e.shader == SHADER_NONE) {
      break;
    }
    // if (i == 3) {
    if (i == 3 && kernel_data.volume_stack_size > 4) { /* depth-4 stack: terminate at index 4 */
      VolumeStack end; end.object = OBJECT_NONE; end.shader = SHADER_NONE;
      integrator_state_write_volume_stack(state, 4, end);
    }
  }

  ShaderData sd = {};
  Ray ray = {};
  ray.P = P; ray.D = -wi; ray.tmin = 0.0f; ray.tmax = FLT_MAX; ray.time = current->sd.time;
  shader_setup_from_volume(&sd, &ray, current->sd.object);

  ShaderVolumePhases phases;
  phases.num_closure = 1;
  phases.closure[0].weight = one_spectrum();
  phases.closure[0].type = CLOSURE_VOLUME_HENYEY_GREENSTEIN_ID;
  phases.closure[0].sample_weight = 1.0f;
  phases.closure[0].param[0] = r[4]; /* g */
  phases.closure[0].param[1] = phases.closure[0].param[2] = 0.0f;

  light_sample_from_reference(kg, &reservoir->reference, P, zero_float3(), sd.time,
                              SD_BSDF_HAS_TRANSMISSION, current->path_flag, &reservoir->light);
  volume_radiance_eval(kg, state, &sd, &phases, &reservoir->light, &reservoir->radiance,
                       &reservoir->reference);

  reservoir_add_reservoir(&current->reservoir, *reservoir, 0.0f);
  reservoir_finalize(&current->reservoir);
  bsdf_eval_mul(&current->reservoir.radiance, current->reservoir.total_weight);

// ccl_debug_printf("integrator_final_volume(): VOLFINAL rad=(%f,%f,%f) w=%f\n",
//     (double)current->reservoir.radiance.sum.x, (double)current->reservoir.radiance.sum.y,
//     (double)current->reservoir.radiance.sum.z, (double)current->reservoir.total_weight);

  integrate_volume_create_shadow_path(kg,
                                      state,
                                      &sd,
                                      P,
                                      current->reservoir.light,
                                      current->reservoir.radiance,
                                      direct_T,
                                      true
#  if defined(__PATH_GUIDING__)
                                      , unlit_throughput
#  endif
                                    );
  integrator_path_next(state, DEVICE_KERNEL_INTEGRATOR_FINAL_EVALUATION,
                       DEVICE_KERNEL_INTEGRATOR_RESTIR_PT_EVALUATION);
}

// MARK: - 

/* Reconstruct the minimal ShaderData state required to rebuild the
 * complete surface using shader_setup_from_restir().
 *
 * Fields such as P, N, Ng, shader IDs, object flags and differential
 * geometry are intentionally regenerated from (object, prim, u, v)
 * rather than stored in the render buffer in `shader_setup_from_restir()`.
 */
/* TODO(weizhen): better to pack in another pass. */
ccl_device_inline bool integrator_restir_unpack_shader(ccl_private ShaderData *sd, 
                                                       ccl_private uint32_t *path_flag,
                                                       const ccl_global float *buffer)
{
  int i = 0;

  *path_flag = (uint32_t)buffer[i++];

  /* TODO(weizhen): compress the data. */
  sd->u = buffer[i++];
  sd->v = buffer[i++];
  sd->type = (uint)buffer[i++]; // !!!
  sd->object = (int)buffer[i++];
  sd->prim = (int)buffer[i++];
  /* TODO(weizhen): only Huang Hair BSDF needs LCG now. Can we find a way to remove the usage? */
  /* TODO(weizhen): check if we can compute `lcg_state` after we support curve. */
  sd->lcg_state = (uint)buffer[i++];
  sd->time = buffer[i];
  /* Not necessary to read prevoius frame's time at index 7. */

  /* TODO(weizhen): do I need to write to this? */
  // sd->closure_transparent_extinction;

  // ccl_debug_printf("\nintegrator_restir_unpack_shader():\n"
  //        "u=%f v=%f type=%d object=%d prim=%d lcg_state=%d\n\n",
  //        (double)sd->u, (double)sd->v, sd->type, sd->object, sd->prim, sd->lcg_state);

  /* Whether there is valid interesction at the current shading point. */
  // TODO(Tri):
  /* TODO(weizhen): revisit this condition when we support background and distant lights. */ // !!!
  return sd->type; // !!!: a 0 type can mean that there was no valid surface intersection stored for this pixel.
}

ccl_device_inline bool integrator_restir_unpack_shader(KernelGlobals kg,
                                                       ccl_private SpatialReservoir *reservoir,
                                                       uint32_t render_pixel_index,
                                                       ccl_global float *ccl_restrict
                                                           render_buffer)
{
  PROFILING_INIT(kg, PROFILING_RESTIR_RESERVOIR_PASSES);
  ccl_global const float *buffer = pixel_render_buffer(kg, render_pixel_index, render_buffer) +
                                   kernel_data.film.pass_surface_data;

  const bool ok = integrator_restir_unpack_shader(&reservoir->sd, &reservoir->path_flag, buffer);

  reservoir->is_sss_exit = (restir_sss_exit_record(kg, render_pixel_index, render_buffer) != nullptr);
  return ok;
}

ccl_device_inline bool integrator_restir_unpack_shader(KernelGlobals kg,
                                                       ccl_private ShaderData *sd,
                                                       uint32_t render_pixel_index,
                                                       ccl_global float *ccl_restrict
                                                           render_buffer)
{
  PROFILING_INIT(kg, PROFILING_RESTIR_RESERVOIR_PASSES);
  ccl_global const float *buffer = pixel_render_buffer(kg, render_pixel_index, render_buffer) +
                                   kernel_data.film.pass_surface_data;

  /* TODO(weizhen): maybe `path_flag` does not belong in this pass. */
  uint32_t discard;
  return integrator_restir_unpack_shader(sd, &discard, buffer);
}

ccl_device_inline bool integrator_restir_unpack_reservoir( // !!!: DI
    KernelGlobals kg,
    ccl_private Reservoir *reservoir,
    uint32_t render_pixel_index,
    ccl_global float *ccl_restrict render_buffer,
    const bool read_prev)
{
  PROFILING_INIT(kg, PROFILING_RESTIR_RESERVOIR_PASSES);

  ccl_global const float *buffer =
      pixel_render_buffer(kg, render_pixel_index, render_buffer) +
      (read_prev ? kernel_data.film.pass_restir_previous_reservoir :
                   kernel_data.film.pass_restir_reservoir);

  return restir_unpack_reservoir(kg, reservoir, buffer);
}

// TODO(Tri): Complete
ccl_device_inline bool integrator_restir_unpack_reservoir(KernelGlobals kg, // !!!: GI 
                                                          ccl_private GlobalReservoir *reservoir,
                                                          uint32_t render_pixel_index,
                                                          ccl_global float *ccl_restrict
                                                              render_buffer,
                                                          const bool read_prev)
{
  PROFILING_INIT(kg, PROFILING_RESTIR_RESERVOIR_PASSES);
  ccl_global float *buffer = pixel_render_buffer(kg, render_pixel_index, render_buffer) +
                             (read_prev ? kernel_data.film.pass_restir_pt_previous_reservoir :
                                          kernel_data.film.pass_restir_pt_reservoir);

// // Write is correct in film_add_reservoir_pt(); This is to ensure the read!
// ccl_debug_printf("PT READ pixel=%u read_prev=%d ptr=%p weight=%f\n",
//        render_pixel_index,
//        (int)read_prev,
//        buffer,
//        (double)buffer[0]);

  return restir_unpack_reservoir_pt(kg, reservoir, buffer);
}

ccl_device_inline void ray_setup(KernelGlobals kg,
                                 IntegratorState state,
                                 ccl_private Ray *ccl_restrict ray,
                                 const uint3 render_pixel_index)
{
  if (render_pixel_index.z == UINT_MAX) {
    integrator_state_read_ray(state, ray);
  }
  else {
    /* Setup neighboring ray from the camera. */
    const int x = render_pixel_index.x;
    const int y = render_pixel_index.y;

    /* TODO(weizhen): for adaptive sampling maybe the sample is not the same? */
    const int sample = INTEGRATOR_STATE(state, path, sample);
    const uint rng_pixel = path_rng_pixel_init(kg, sample, x, y);

    // !!!: cache_miss
    int cache_miss = 0;
    Spectrum T = integrate_camera_sample(kg, sample, x, y, rng_pixel, ray, cache_miss); // !!!(Tri):
    if (cache_miss) {
      // !!!
    }
  }
}

/* Rebuild an SSS exit point: geometry from (object, prim, u, v), a synthetic ray along the
 * geometric normal, and the diffuse closure that subsurface_shader_data_setup() creates. */
ccl_device_inline void shader_setup_sss_exit_from_restir(KernelGlobals kg,
                                                         ccl_private ShaderData *ccl_restrict sd,
                                                         const ccl_global float *rec)
{
  shader_setup_geometry_from_restir(kg, sd);

  const bool backfacing = rec[1] > 0.5f;
  Ray ray = {};
  ray.D = backfacing ? sd->Ng : -sd->Ng; /* Ng is still unflipped here. */
  ray.P = sd->P - ray.D;
  ray.tmin = 0.0f;
  ray.tmax = FLT_MAX;
  ray.time = sd->time;
#ifdef __RAY_DIFFERENTIALS__
  ray.dP = 0.0f;
  ray.dD = 0.0f;
#endif
  shader_setup_finish_from_restir(kg, &ray, sd);

  const float3 N = make_float3(rec[5], rec[6], rec[7]);
  sd->N = N;
  sd->flag &= ~SD_CLOSURE_FLAGS;
  sd->num_closure = 0;
  sd->num_closure_left = kernel_data.max_closures;
  bsdf_diffuse_setup(sd, N, one_spectrum());
}

ccl_device_forceinline void shader_data_setup_from_restir(KernelGlobals kg,
                                                          IntegratorState state,
                                                          ccl_private SpatialReservoir *reservoir,
                                                          ccl_global float *ccl_restrict
                                                              render_buffer)
{
  Ray ray;
  ray_setup(kg, state, &ray, reservoir->pixel_index);

  const uint32_t px = (reservoir->pixel_index.z == UINT_MAX) ?
                          INTEGRATOR_STATE(state, path, render_pixel_index) :
                          reservoir->pixel_index.z;

  if (const ccl_global float *rec = restir_sss_exit_record(kg, px, render_buffer)) {
    shader_setup_sss_exit_from_restir(kg, &reservoir->sd, rec);
    return;
  }

  PROFILING_INIT(kg, PROFILING_RESTIR_SURFACE_DATA_SETUP);
  shader_setup_from_restir(kg, &ray, &reservoir->sd);

  PROFILING_EVENT(PROFILING_RESTIR_SHADER_SETUP);

  // !!!: PathRayVisibility path_visibility
  const PathRayVisibility path_visibility = INTEGRATOR_STATE(state, path, visibility);

  /* Cast a ray, intersect, then surface_shader_eval() to populate closures */
  /* TODO(weizhen): what features are needed here? Is this the right state? */
  surface_shader_eval<KERNEL_FEATURE_NODE_MASK_SURFACE_SHADOW>( // !!!: The code path that pulls in OSL evaluation.
      kg, state, &reservoir->sd, render_buffer, path_visibility, reservoir->path_flag);
  /* TODO(weizhen): do we call `surface_shader_prepare_closures()` here? */
}

/* TODO(Tri): For genuinely deforming geometry (vertex-animated) between frames, prim's vertex 
   positions this frame differ from last's, & reconstruction would use the wrong shape... */
/* Reconstruct a fully-shaded ShaderData (with evaluated closures) at a point from
 * the PREVIOUS animation frame, from persisted SURFACE_DATA identifiers rather than
 * a live ray/intersection.
 *
 * Geometry (P, N, Ng) is re-derived by intersecting the same barycentric uv against
 * THIS frame's mesh, exact under rigid/animated-transform motion (the same
 * principle motion_triangle_vertices() relies on for motion blur), but only
 * APPROXIMATE for genuinely vertex-deforming geometry, since prim's vertex
 * positions this frame differ from last frame's and no previous-frame mesh is
 * persisted to intersect instead.
 *
 * The ray is synthesized from the historical camera position, 
 * derived from kernel_data.cam.motion_pass_pre toward the reconstructed P,
 * rather than ray_setup()'s current-camera path used for same-frame neighbors. */
ccl_device_inline bool shader_data_setup_from_restir_history(
    KernelGlobals kg,
    IntegratorState state,
    ccl_private ShaderData *ccl_restrict sd,
    ccl_global const float *ccl_restrict prev_surface_data,
    ccl_global float *ccl_restrict render_buffer,
    ccl_private uint32_t *ccl_restrict path_flag_out)
{
  int i = 0;
  *path_flag_out = (uint32_t)prev_surface_data[i++];
  sd->u = prev_surface_data[i++];
  sd->v = prev_surface_data[i++];
  sd->type = (uint)prev_surface_data[i++];
  sd->object = (int)prev_surface_data[i++];
  sd->prim = (int)prev_surface_data[i++];
  sd->lcg_state = (uint)prev_surface_data[i++];
  /* Previous frame's actual shading time */
  sd->time = prev_surface_data[i];

  // TODO(Tri):
  /* Curve/point-cloud history reconstruction not yet supported (shader_setup_geometry_from_restir())
   * also covers a pixel whose SURFACE_DATA was never finalized 
   * (PATH_RAY_SINGLE_PASS_DONE not set last frame) & is left at stale PRIMITIVE_NONE state. */
  if (!(sd->type & PRIMITIVE_TRIANGLE)) {
    return false;
  }

ccl_debug_printf("\n--- shader_data_setup_from_restir_history() prior to shader_setup_geometry_from_restir() ---\n\n\n");

  shader_setup_geometry_from_restir(kg, sd);

  /* Zero-initialize everything, including RaySelfPrimitives self. */
  Ray ray = {};
  // Ray ray ccl_optional_struct_init;

  const Transform prev_cam_to_world = transform_inverse(kernel_data.cam.motion_pass_pre);
  ray.P = transform_get_column(&prev_cam_to_world, 3);
  ray.D = normalize(sd->P - ray.P);
  ray.tmin = 0.0f;
  ray.tmax = FLT_MAX;
  ray.time = sd->time;
#ifdef __RAY_DIFFERENTIALS__
  ray.dP = 0.0f;
  ray.dD = 0.0f;
#endif

ccl_debug_printf("shader_data_setup_from_restir_history() prior to shader_setup_finish_from_restir()\n");

  shader_setup_finish_from_restir(kg, &ray, sd);

  const PathRayVisibility path_visibility = INTEGRATOR_STATE(state, path, visibility);

ccl_debug_printf("shader_data_setup_from_restir_history() prior to surface_shader_eval()\n");
  surface_shader_eval<KERNEL_FEATURE_NODE_MASK_SURFACE_SHADOW>(
      kg, state, sd, render_buffer, path_visibility, *path_flag_out);

  return true;
}

ccl_device_inline bool restir_unpack_neighbor(KernelGlobals kg,
                                              const ccl_private SpatialResampling *resampling,
                                              ccl_private SpatialReservoir *current,
                                              ccl_private SpatialReservoir *neighbor,
                                              const int id,
                                              const float3 rand,
                                              ccl_global float *ccl_restrict render_buffer,
                                              const bool read_prev)
{
  /* TODO(weizhen): probably no need to put the current sample anymore for pairwise. */
  /* Always put the current sample in the reservoir. */
  // const float2 rand_index = (id == 0) ? zero_float2() : float3_to_float2(rand) * 2.0f - 1.0f; // !!!: undeclared id float3_to_float2
  const float2 rand_index = (id == 0) ? zero_float2() : float2(rand.x, rand.y) * 2.0f - 1.0f;
  const uint3 pixel_index = resampling->get_neighbor(rand_index);

  if (pixel_index.z == -1) {
    return false;
  }

  neighbor->pixel_index = pixel_index;
  if (integrator_restir_unpack_shader(kg, neighbor, pixel_index.z, render_buffer)) {
    integrator_restir_unpack_reservoir(
        kg, &neighbor->reservoir, pixel_index.z, render_buffer, read_prev);

    if (restir_volume_record(kg, pixel_index.z, render_buffer)) {
      return false;
    }

    return resampling->is_valid_neighbor(&current->sd, &neighbor->sd) &&
           current->is_sss_exit == neighbor->is_sss_exit;
  }

  return false;
}

ccl_device_inline bool restir_unpack_neighbor(KernelGlobals kg, // !!!: GI
                                              const ccl_private SpatialResampling *resampling,
                                              ccl_private GlobalReservoir *current,
                                              ccl_private GlobalReservoir *neighbor,
                                              const int id,
                                              const float3 rand,
                                              ccl_global float *ccl_restrict render_buffer,
                                              const bool read_prev)
{
  /* TODO(weizhen): probably not needed anymore for pairwise. */
  /* Always put the current sample in the reservoir. */
  // const float2 rand_index = (id == 0) ? zero_float2() : float3_to_float2(rand) * 2.0f - 1.0f; // !!!: float3_to_float2
  const float2 rand_index = (id == 0) ? zero_float2() : float2(rand.x, rand.y) * 2.0f - 1.0f;
  /* !!!(weizhen): this is the same neighboring pixel as GI. */
  const uint3 pixel_index = resampling->get_neighbor(rand_index);

  if (pixel_index.z == -1) {
    return false;
  }

  if (integrator_restir_unpack_shader(kg, &neighbor->sd, pixel_index.z, render_buffer)) {
    integrator_restir_unpack_reservoir(kg, neighbor, pixel_index.z, render_buffer, read_prev);

    // !!!: Reject volume neighbors for v1; move to streaming_di_samples()?
    if (restir_volume_record(kg, pixel_index.z, render_buffer)) { // TODO(Tri): Remove
      return false;
    }

    // TODO(Tri): is_sss_exit in GI as well?
    return resampling->is_valid_neighbor(&current->sd, &neighbor->sd);
  }

  return false;
}

/* TODO(Tri): move this function to a more appropriate place. */
float compute_luminance(KernelGlobals kg, const ccl_private BsdfEval &radiance)
{
  return dot(spectrum_to_rgb(radiance.sum), float4_to_float3(kernel_data.film.rgb_to_y));
}

/* Unpack the canonical (this-pixel, non-neighbor) DI reservoir. Shared by
 * streaming_di_samples() and integrator_restir_temporal() — both need the
 * same "read whatever initial candidates or prior-stage result currently
 * sits in this pixel's slot" operation, just at different pipeline stages. */
ccl_device_inline Reservoir restir_unpack_canonical_reservoir(KernelGlobals kg,
                                                              IntegratorState state,
                                                              ccl_private const SpatialReservoir *current,
                                                              ccl_global float *ccl_restrict render_buffer,
                                                              const bool read_prev)
{
  Reservoir canonical;
  reservoir_init(kg, &canonical);

  const uint32_t render_pixel_index = INTEGRATOR_STATE(state, path, render_pixel_index);

  // !!!: canonical.M gets zero here:
  if (integrator_restir_unpack_reservoir(kg, &canonical, render_pixel_index, render_buffer, read_prev)) {
    light_sample_from_reference(kg,
                                &canonical.reference,
                                current->sd.P,
                                current->sd.N,
                                current->sd.time,
                                current->sd.shader,
                                current->path_flag,
                                &canonical.light);
// TODO(Tri): Maybe call radiance_eval() here, & maybe rename the func, all for simplification...? see its call sites
  }

  return canonical;
}

// TODO(Tri): Implements only Falcor's kUsePairwiseMIS == true branch
/* Add neighboring reservoirs to the current reservoir using pairewise MIS weight. */
ccl_device_inline bool streaming_di_samples(KernelGlobals kg,
                                            IntegratorState state,
                                            const ccl_private SpatialResampling *resampling,
                                            ccl_private SpatialReservoir *current,
                                            const ccl_private RNGState *rng_state,
                                            const int samples,
                                            const bool visibility,
                                            ccl_global float *ccl_restrict render_buffer)
{
  PROFILING_INIT(kg, PROFILING_RESTIR_SPATIAL_RESAMPLING);

  /* Ping-pong between two reservoirs. */
  const bool read_prev = INTEGRATOR_STATE(state, path, spatial_iteration) % 2;

  Reservoir canonical = restir_unpack_canonical_reservoir(
      kg, state, current, render_buffer, read_prev);

  /* Give the canonical sample a defensive constant in the weight. */
  float canonical_mis_weight = 1.0f;
  LightSample canonical_ls = canonical.light;
  int valid_neighbors = 1;
  const int neighbors = samples - 1;

  for (int i = 1; i < samples; i++) {
    const float3 rand = path_branched_rng_3D(
        kg,
        rng_state,
        INTEGRATOR_STATE(state, path, spatial_iteration) * samples + i,
        kernel_data.integrator.restir_spatial_iterations * samples,
        PRNG_SPATIAL_RESAMPLING);

    SpatialReservoir neighbor;
    spatial_reservoir_init(kg, &neighbor);

    if (!restir_unpack_neighbor(
            kg, resampling, current, &neighbor, i, rand, render_buffer, read_prev))
    {
      continue;
    }

    valid_neighbors++;
    shader_data_setup_from_restir(kg, state, &neighbor, render_buffer); //

    /* Calculate canonical MIS weight. */
    if (!reservoir_is_empty(&canonical)) {
      /* TODO(weizhen): verify if branching has influence on performance on GPU. This branching and
       * the `neighbor.is_empty()` check is unnecessary, because if `total_weight` is zero then the
       * sample would not picked by the reservoir regardless of the `mis_weight`. */
      BsdfEval radiance;

      /* Evaluate current sample from the neighbor shading point. */
      // light_sample_from_uv(kg, &neighbor.sd, neighbor.path_flag, &canonical_ls); // !!!
      light_sample_from_reference(
          kg,
          &canonical.reference,
          neighbor.sd.P,
          neighbor.sd.N,
          neighbor.sd.time,
          neighbor.sd.shader,
          neighbor.path_flag,
          &canonical_ls);

      radiance_eval(kg, state, &neighbor.sd, &canonical_ls, &radiance, nullptr, visibility);

      const float canonical_at_neighbor = compute_luminance(kg, radiance);

      canonical_mis_weight += (1.0f - reservoir_pairwise_mis_weight(
          canonical_at_neighbor, canonical.luminance,
          /*N0=*/(float)neighbor.reservoir.M, /*N1=*/(float)canonical.M));
    }

    if (spatial_reservoir_is_empty(&neighbor)) {
      continue;
    }

    // light_sample_from_uv(kg, &neighbor.sd, neighbor.path_flag, &neighbor.reservoir.ls); // !!!
    light_sample_from_reference(kg,
                                &neighbor.reservoir.reference,
                                neighbor.sd.P,
                                neighbor.sd.N,
                                neighbor.sd.time,
                                neighbor.sd.shader,
                                neighbor.path_flag,
                                &neighbor.reservoir.light);

    /* Jacobian. */
    const bool copy_direction = sample_copy_direction(kg, neighbor.reservoir);
    if (copy_direction) { // !!!
      neighbor.reservoir.total_weight *= neighbor.reservoir.light.jacobian_area_to_solid_angle();
    }

    /* Evaluate neighbor sample from the current shading point. */
    // light_sample_from_uv(kg, &current->sd, current->path_flag, &neighbor.reservoir.light); // !!!
    light_sample_from_reference(
        kg,
        &neighbor.reservoir.reference,
        current->sd.P,
        current->sd.N,
        current->sd.time,
        current->sd.shader,
        current->path_flag,
        &neighbor.reservoir.light);

    radiance_eval(
        kg, state, &current->sd, &neighbor.reservoir.light, &neighbor.reservoir.radiance, nullptr, visibility);
    const float neighbor_at_canonical = compute_luminance(kg, neighbor.reservoir.radiance);

    if (copy_direction) { // !!!
      neighbor.reservoir.total_weight *= neighbor.reservoir.light.jacobian_solid_angle_to_area();
    }

    /* TODO(weizhen): either the MIS weight computation should be a member function of
     * SpatialReservoir, or the struct SpatialReservoir should be removed. */
    neighbor.reservoir.total_weight *= reservoir_pairwise_mis_weight(
        neighbor.reservoir.luminance, neighbor_at_canonical,
        /*N0=*/(float)neighbor.reservoir.M * neighbors, /*N1=*/(float)canonical.M);

    spatial_reservoir_add_reservoir(current, neighbor, rand.z);
  }

  if (!reservoir_is_empty(&canonical)) {
    /* Add canonical sample to the reservoir. */
    radiance_eval(kg, state, &current->sd, &canonical.light, &canonical.radiance, nullptr, visibility);
    canonical.total_weight *= canonical_mis_weight;
    const float rand = path_branched_rng_3D(
        kg,
        rng_state,
        INTEGRATOR_STATE(state, path, spatial_iteration) ,
        kernel_data.integrator.restir_spatial_iterations * samples,
        PRNG_SPATIAL_RESAMPLING).z;

    // current->reservoir.add_reservoir(canonical, rand);
    spatial_reservoir_add_reservoir(current, canonical, rand);
  }

  current->reservoir.total_weight /= valid_neighbors;

  return reservoir_finalize(&current->reservoir);
}

// !!!(Tri): Fails in GI; Fails in SSS
/* Combines the progressive & cross-frame history into current's reservoir. */
ccl_device_inline bool streaming_temporal_resample(KernelGlobals kg,
                                                   IntegratorState state,
                                                   const ccl_private TemporalReprojection *reprojection,
                                                   ccl_private SpatialReservoir *current,
                                                   const ccl_private RNGState *rng_state,
                                                   const bool visibility,
                                                   ccl_global float *ccl_restrict render_buffer,
                                                   const bool use_frames,
                                                   const int x,
                                                   const int y,
                                                   const int scheduled_sample)
{
  (void)scheduled_sample;

  const uint32_t render_pixel_index = INTEGRATOR_STATE(state, path, render_pixel_index);

  /* Canonical: current's own reservoir, frozen as a separate local. */
  Reservoir canonical = current->reservoir;

ccl_debug_printf("PRE-CLEAR canonical: W=%f L=%f M=%d ref_valid=%d\n",
    (double)canonical.total_weight, (double)canonical.luminance, canonical.M,
    (int)reservoir_has_valid_reference(&canonical));

  reservoir_clear(&current->reservoir);
  /* override reservoir_clear()'s default of 1: we want the final M to be exactly canonical.M+sum(neighbors' M). */
  current->reservoir.M = 0;

  float canonical_mis_weight = 1.0f;
  int added_neighbors = 0;

/* MARK: - Cross-frame neighbor: reprojected pixel from the previous frame */

  if (use_frames) {
    ccl_global const float *reproj_buffer = pixel_render_buffer(kg, render_pixel_index, render_buffer) +
                                            kernel_data.film.pass_restir_reprojection_surface;
    const ReprojectionSurface curr_surf = reprojection_surface_unpack(reproj_buffer);

    if (!curr_surf.is_valid) {
      /* First frame temporal-frame reuse ran, or a background ray (background pixels
       * never go through film_write_restir_reprojection_surface_pass(), only
       * film_write_data_passes_background()). */
      // TODO(Tri): Basically background rays... Handle temporal GI here...
    }
    else {
      const uint3 prev_pixel = reprojection->get_previous_pixel(x, y, curr_surf.motion);

      if (prev_pixel.z == (uint)-1) {
        /* Off-screen last frame. */
      }
      else if (kg->restir_prev_reprojection_surface == nullptr) {
        /* No persistent history yet (first frame, or feature just enabled). */
      }
      else {
ccl_debug_printf("TEMPORAL REPROJECTION: curr=(%d,%d) prev=(%d,%d) prev_index=%u\n",
    // "restir_temporal_normal_threshold=%f restir_temporal_depth_threshold=%f\n\n",
    x, y, prev_pixel.x, prev_pixel.y, prev_pixel.z);

        const ReprojectionSurface prev_surf = reprojection_surface_unpack(
            kg->restir_prev_reprojection_surface + prev_pixel.z * RESTIR_REPROJECTION_SURFACE_STRIDE);

        if (!TemporalReprojection::is_valid_reprojection(
                &curr_surf, &prev_surf,
                kernel_data.integrator.restir_temporal_normal_threshold,
                kernel_data.integrator.restir_temporal_depth_threshold))
        {
ccl_debug_printf("streaming_temporal_resample() returned false early on is_valid_reprojection()\n\n");
        }
        else {
          Reservoir history;
          reservoir_init(kg, &history);

          const bool history_ok = restir_unpack_reservoir(
              kg, &history, kg->restir_prev_temporal_reservoir + prev_pixel.z * RESTIR_RESERVOIR_STRIDE);

          if (!history_ok) {
            ccl_debug_printf("TEMPORAL_FRAME REJECT pixel=(%d,%d) reason=NO_HISTORY\n", x, y);
          }
          else {
            history.M = min(history.M,
                            (int)((float)canonical.M * kernel_data.integrator.restir_temporal_frame_count));

            light_sample_from_reference(kg, &history.reference, current->sd.P, current->sd.N,
                                        current->sd.time, current->sd.shader, current->path_flag,
                                        &history.light);

            /* A history sample that was valid from last frame's shading point can
             * legitimately become invalid here; radiance_eval() returns pdf<=0, zero
             * luminance whenever light_sample_from_reference() reconstructs a
             * direction/PDF outside this frame's shading point's valid domain.
             * Sub-pixel jitter alone shifts the shading point frame-to-frame even on
             * a fully static scene, and lights with hard sampling-domain boundaries
             * are sensitive to that shift. Observed in practice for samples whose
             * stored luminance was already small/near-boundary; large, well-inside
             * samples reproject cleanly. */
            radiance_eval(kg, state, &current->sd, &history.light, &history.radiance, nullptr, visibility);
            const float history_at_current = compute_luminance(kg, history.radiance);

            uint32_t history_path_flag;
            ShaderData history_sd;
            const bool sd_setup = shader_data_setup_from_restir_history(
                kg, state, &history_sd,
                kg->restir_prev_surface_data + prev_pixel.z * RESTIR_PREV_SURFACE_DATA_STRIDE,
                render_buffer, &history_path_flag);

            if (!sd_setup) {
              // TODO(Tri): see shader_setup_geometry_from_restir()
              /* Curve/point-cloud history, or a pixel whose SURFACE_DATA was never
               * finalized last frame. Skip this neighbor to avoid crash. */
            }
            else {
              float current_at_history = 0.0f;
              if (!reservoir_is_empty(&canonical)) {
                LightSample current_at_history_ls = canonical.light;
                light_sample_from_reference(kg, &canonical.reference, history_sd.P, history_sd.N,
                                            history_sd.time, history_sd.shader, history_path_flag,
                                            &current_at_history_ls);
                BsdfEval current_at_history_radiance;
                radiance_eval(kg, state, &history_sd, &current_at_history_ls,
                             &current_at_history_radiance, nullptr, visibility);

// const bool has_sss_exit = restir_sss_exit_record(kg, render_pixel_index, render_buffer) != nullptr;
// if (has_sss_exit) {
//   ccl_debug_printf("streaming_temporal_resample() FOLDFINAL px=%u sss=%d inW=%f inL=%f newL=%f mis=%f pdf=%f\n",
//       render_pixel_index,
//       (int)(has_sss_exit),
//       (double)canonical.total_weight, (double)canonical.luminance,
//       (double)compute_luminance(kg, canonical.radiance), (double)canonical_mis_weight,
//       (double)canonical.light.pdf);
// }

                current_at_history = compute_luminance(kg, current_at_history_radiance);

                canonical_mis_weight += (1.0f - reservoir_pairwise_mis_weight(
                    current_at_history, canonical.luminance,
                    /*N0=*/(float)history.M, /*N1=*/(float)canonical.M));
              }

              const float history_mis_weight = reservoir_pairwise_mis_weight(
                  history.luminance, history_at_current,
                  /*N0=*/(float)history.M, /*N1=*/(float)canonical.M);

ccl_debug_printf(
  "TEMPORAL_FRAME DEBUG pixel=(%d,%d): "
  "stored_W=%f stored_L=%f reconstructed_L=%f current_at_history=%f M=%d MIS=%f\n",
  x, y,
  (double)history.total_weight,
  (double)history.luminance,
  (double)history_at_current,
  (double)current_at_history,
  history.M,
  (double)history_mis_weight);

              history.total_weight *= history_mis_weight;
              // history.total_weight *= 1000.0f; // DEBUG ONLY

              const float rand = path_state_rng_1D(kg, rng_state, PRNG_TEMPORAL_RESAMPLING);
              spatial_reservoir_add_reservoir(current, history, rand);
              current->reservoir.M += history.M;
              added_neighbors++;

ccl_debug_printf(
    "TEMPORAL_FRAME MERGE pixel=(%d,%d) history_M=%f history_W=%f history_L=%f\n\n",
    x, y, (double)history.M, (double)history.total_weight, (double)history_at_current);

            }
          }
        }
      }
    }
  }

  /* Fold canonical back in *Once*, with its fully-accumulated MIS weight. */
  if (!reservoir_is_empty(&canonical)) {
    /* To populate the canonical.radiance.sum. */
    radiance_eval(kg, state, &current->sd, &canonical.light, &canonical.radiance, nullptr, visibility);

    canonical.total_weight *= canonical_mis_weight;
    const float rand = path_state_rng_1D(kg, rng_state, PRNG_TEMPORAL_RESAMPLING);
    spatial_reservoir_add_reservoir(current, canonical, rand);
    current->reservoir.M += canonical.M;
  }

ccl_debug_printf("POST-FOLD current->reservoir: W=%f L=%f M=%d\n",
    (double)current->reservoir.total_weight, (double)current->reservoir.luminance, current->reservoir.M);

  return added_neighbors > 0;
}

/* Standalone temporal-resampling pass, dispatched once per sample before
 * spatial resampling begins. */
ccl_device bool integrator_restir_temporal(KernelGlobals kg,
                                           IntegratorState state,
                                           ccl_global const KernelWorkTile *ccl_restrict tile,
                                           ccl_global float *ccl_restrict render_buffer,
                                           const int x,
                                           const int y,
                                           const int scheduled_sample)
{
  PROFILING_INIT(kg, PROFILING_RESTIR_SPATIAL_RESAMPLING);

  SpatialReservoir current;
  spatial_reservoir_init(kg, &current);

  const uint32_t render_pixel_index = INTEGRATOR_STATE(state, path, render_pixel_index);
  if (!integrator_restir_unpack_shader(kg, &current, render_pixel_index, render_buffer)) {
    integrator_path_terminate(kg, state, render_buffer, DEVICE_KERNEL_INTEGRATOR_RESTIR_TEMPORAL);
    return false;
  }

// // if (SURFACE_DATA.type != 0) {
// ccl_debug_printf("integrator_restir_temporal() px=%u sss=%d vol=%d off_sss=%d stride=%d\n", render_pixel_index,
//   (int)(restir_sss_exit_record(kg, render_pixel_index, render_buffer) != nullptr),
//   (int)(restir_volume_record(kg, render_pixel_index, render_buffer) != nullptr),
//   kernel_data.film.pass_restir_sss_exit, kernel_data.film.pass_stride);
// // }

  // !!!: Reject volume in temporal for v1
  if (restir_volume_record(kg, render_pixel_index, render_buffer)) { // TODO(Tri): Remove
    integrator_path_terminate(kg, state, render_buffer, DEVICE_KERNEL_INTEGRATOR_RESTIR_TEMPORAL);
    return false;
  }

  shader_data_setup_from_restir(kg, state, &current, render_buffer); // sss_record

  RNGState rng_state;
  path_state_rng_load(state, &rng_state);

  const bool visibility = kernel_data.integrator.restir_unbiased; //

  // !!!: Sets current->reservoir.M
  current.reservoir = restir_unpack_canonical_reservoir(kg, state, &current, render_buffer, false);

// !!!: DEBUG ONLY
const bool dbg_sss = restir_sss_exit_record(kg, render_pixel_index, render_buffer) != nullptr;
if (dbg_sss) {
  ccl_debug_printf("integrator_restir_temporal() pre px=%u W=%f L=%f M=%d\n", render_pixel_index,
      (double)current.reservoir.total_weight, (double)current.reservoir.luminance,
      current.reservoir.M);
} else {
  ccl_debug_printf("integrator_restir_temporal() NULLPTR restir_sss_exit_record() px=%u\n",
      render_pixel_index);
}

  const bool use_temporal = kernel_data.integrator.use_temporal;

  if (use_temporal) {
    TemporalReprojection reprojection(tile);
    streaming_temporal_resample(kg, state, &reprojection, &current, &rng_state, visibility,
                                render_buffer, use_temporal, x, y, scheduled_sample);
  }

  // !!!(Tri): Necessary here?
  const bool finalize_ok = reservoir_finalize(&current.reservoir);

if (dbg_sss) {
  ccl_debug_printf("integrator_restir_temporal() post px=%u ok=%d W=%f L=%f M=%d\n", render_pixel_index,
      (int)finalize_ok, (double)current.reservoir.total_weight,
      (double)current.reservoir.luminance, current.reservoir.M);
}

ccl_debug_printf("POST-FINALIZE: ok=%d W=%f L=%f\n",
    (int)finalize_ok, (double)current.reservoir.total_weight, (double)current.reservoir.luminance);

  if (finalize_ok) {
    film_write_pass_reservoir(kg, state, &current.reservoir, render_buffer, /*write_prev=*/false);
  }

  const bool use_spatial = kernel_data.integrator.use_spatial_resampling &&
                           kernel_data.integrator.restir_spatial_radius > 0 &&
                           kernel_data.integrator.restir_spatial_neighbors > 0 &&
                           kernel_data.integrator.restir_spatial_iterations > 0;
  if (!use_spatial && finalize_ok) {
    /* Only persist here when integrator_restir() won't run this sample. */
    film_write_pass_reservoir_temporal(kg, state, &current.reservoir, render_buffer);
  }

  integrator_path_terminate(kg, state, render_buffer, DEVICE_KERNEL_INTEGRATOR_RESTIR_TEMPORAL);

ccl_debug_printf("integrator_restir_temporal(): use_spatial=(%d) radiance=(%f, %f, %f)\n",
       use_spatial, (double)current.reservoir.radiance.sum.x, (double)current.reservoir.radiance.sum.y, (double)current.reservoir.radiance.sum.z);
  return true;
}

/* Evaluate ReSTIR DI final samples. */
ccl_device void integrator_evaluate_final_samples(KernelGlobals kg, // DEVICE_KERNEL_INTEGRATOR_FINAL_EVALUATION
                                                  IntegratorState state,
                                                  ccl_global float *ccl_restrict render_buffer)
{
  SpatialReservoir current;
  spatial_reservoir_init(kg, &current);

  Reservoir reservoir;
  reservoir_init(kg, &reservoir);

  const uint32_t render_pixel_index = INTEGRATOR_STATE(state, path, render_pixel_index);

// if (render_pixel_index >= 2792 && render_pixel_index <= 2795) { // !!!: DEBUG ONLY; 24% 360
//   const ccl_global float *p = pixel_render_buffer(kg, render_pixel_index, render_buffer) +
//                               kernel_data.film.pass_restir_sss_exit;

//   ccl_debug_printf("FINALEVAL px=%u offset=%d stride=%d is_exit=%f sd_type=%f\n",
//       render_pixel_index, kernel_data.film.pass_restir_sss_exit, kernel_data.film.pass_stride,
//       (double)p[0],
//       (double)(pixel_render_buffer(kg, render_pixel_index, render_buffer) +
//                 kernel_data.film.pass_surface_data)[3]);
// }

  const bool read_prev = INTEGRATOR_STATE(state, path, spatial_iteration) % 2;

  const bool reservoir_ok = integrator_restir_unpack_reservoir(
      kg, &reservoir, render_pixel_index, render_buffer, read_prev);
  const bool shader_ok = integrator_restir_unpack_shader(
      kg, &current, render_pixel_index, render_buffer);


// if (render_pixel_index >= 2792 && render_pixel_index <= 2795) { // !!!: DEBUG ONLY
//   ccl_debug_printf("FINALEVAL px=%u reservoir_ok=%d shader_ok=%d\n",
//                     render_pixel_index, (int)reservoir_ok, (int)shader_ok);
// }


  if (!reservoir_ok || !shader_ok) {
    integrator_path_next(state,
                         DEVICE_KERNEL_INTEGRATOR_FINAL_EVALUATION,
                         DEVICE_KERNEL_INTEGRATOR_RESTIR_PT_EVALUATION); // !!!
    return;
  }

  const ccl_global float *vrec = restir_volume_record(kg, render_pixel_index, render_buffer);
  if (vrec) {
    integrator_final_volume(kg, state, render_buffer, &current, &reservoir, vrec);
    return;
  }

  shader_data_setup_from_restir(kg, state, &current, render_buffer); // !!!: 

  // light_sample_from_uv(kg, &current.sd, current.path_flag, &reservoir.ls); // !!!
  light_sample_from_reference( // !!!: Re-Constructs DI analytic lights only
      kg,
      &reservoir.reference,
      current.sd.P,
      current.sd.N,
      current.sd.time,
      current.sd.shader,
      current.path_flag,
      &reservoir.light);

  radiance_eval(kg, state, &current.sd, &reservoir.light, &reservoir.radiance, nullptr); // TODO: Remove &reservoir.reference?

  reservoir_add_reservoir(&current.reservoir, reservoir, 0.0f);

  reservoir_finalize(&current.reservoir);

  bsdf_eval_mul(&current.reservoir.radiance, current.reservoir.total_weight); // !!!: DI Blackout?

  /* Restore attenuation and volume stack of the primary hit before creating the shadow-ray. */
  if (const ccl_global float *sst = restir_surface_state_record(kg, render_pixel_index, render_buffer)) {
    restir_restore_surface_state(state, sst);
  }

  /* Restore the exit's throughput and visibility. Restore only runs when a record exists. */
  if (const ccl_global float *rec = restir_sss_exit_record(kg, render_pixel_index, render_buffer)) {
    INTEGRATOR_STATE_WRITE(state, path, throughput) = rgb_to_spectrum(
        make_float3(rec[2], rec[3], rec[4]));

    const PathRayVisibility vis = INTEGRATOR_STATE(state, path, visibility) &
                                  ~PATH_RAY_VISIBILITY_CAMERA;

    INTEGRATOR_STATE_WRITE(state, path, visibility) = vis;
  }

ccl_debug_printf("FINAL px=%u thr=(%f,%f,%f) rad=(%f,%f,%f)\n", render_pixel_index,
  (double)INTEGRATOR_STATE(state, path, throughput).x, (double)INTEGRATOR_STATE(state, path, throughput).y, (double)INTEGRATOR_STATE(state, path, throughput).z,
  (double)current.reservoir.radiance.sum.x, (double)current.reservoir.radiance.sum.y, (double)current.reservoir.radiance.sum.z);

  /* Load random number state. */
  RNGState rng_state;
  path_state_rng_load(state, &rng_state);

  integrate_direct_light_create_shadow_path<true>( // !!!
      kg, state, &rng_state, &current.sd, &current.reservoir.light, &current.reservoir.radiance, 0);

  integrator_path_next(state,
                       DEVICE_KERNEL_INTEGRATOR_FINAL_EVALUATION,
                       DEVICE_KERNEL_INTEGRATOR_RESTIR_PT_EVALUATION);
}

// !!!: still compares only object/type, so exit and non-exit pixels can mix
/* GI/PT spatial neighbor-combine step. */
ccl_device_inline void streaming_pt_samples(KernelGlobals kg,
                                            IntegratorState state,
                                            const ccl_private SpatialResampling *resampling,
                                            ccl_private GlobalReservoir *reservoir,
                                            const ccl_private RNGState *rng_state,
                                            const int samples,
                                            ccl_global float *ccl_restrict render_buffer)
{
  PROFILING_INIT(kg, PROFILING_RESTIR_SPATIAL_RESAMPLING);

  const bool read_prev = INTEGRATOR_STATE(state, path, spatial_iteration) % 2;

  const uint32_t render_pixel_index = INTEGRATOR_STATE(state, path, render_pixel_index);

  GlobalReservoir canonical;
  global_reservoir_init(kg, &canonical);

  // TODO: Do not ignore the return value.
  integrator_restir_unpack_reservoir(kg, &canonical, render_pixel_index, render_buffer, read_prev); // !!!
  integrator_restir_unpack_shader(kg, &canonical.sd, render_pixel_index, render_buffer);
  
// !!!: BasedOnDebugs: canonical is valid reservoir
  if (global_reservoir_finalize(&canonical)) {

    /* TODO(weizhen): should use rand_pick but it doesn't matter when the reservoir is empty. */
    global_reservoir_add_reservoir(reservoir, canonical, 0.0f);
  }

  int valid_neighbors = 1;
  const int neighbors = samples - 1;

  for (int i = 1; i < samples; i++) {
    const float4 rand = path_branched_rng_4D(
      kg,
      rng_state,
      INTEGRATOR_STATE(state, path, spatial_iteration) * samples + i,
      kernel_data.integrator.restir_spatial_iterations * samples,
      PRNG_SPATIAL_RESAMPLING);

    const float3 rand_neighbor = float4_to_float3(rand);
    /* Use `rand.w` because `rand.z` was used for DI. */
    const float rand_pick = rand.w;

    /* Unpack neighbor reservoir and shader data. */
    GlobalReservoir neighbor;
    global_reservoir_init(kg, &neighbor);

    const bool is_unpacked = restir_unpack_neighbor(
            kg, resampling, &canonical, &neighbor, i, rand_neighbor, render_buffer, read_prev);
    if (!is_unpacked)
    {
      ccl_debug_printf("streaming_pt_samples() is_unpacked=%d\n", is_unpacked);
      continue;
    }

ccl_debug_printf(
    "\n=== streaming_pt_samples: PT CANONICAL ===\n"
    "pixel=%u read_prev=%d\n"
    "canonical BEFORE finalize: W=%f flag=%u rcv=%d rad=(%f,%f,%f)\n\n",
    render_pixel_index,
    (int)read_prev,
    (double)canonical.total_weight, // !!!: Always W=0
    canonical.path_flag,
    canonical.rcv_index,
    (double)canonical.radiance.x, // !!!: Always rad=0
    (double)canonical.radiance.y,
    (double)canonical.radiance.z);

    valid_neighbors++;
    if (global_reservoir_finalize(&neighbor)) {

ccl_debug_printf(
    "streaming_pt_samples: canonical AFTER finalize: W=%f flag=%u rcv=%d rad=(%f,%f,%f)\n",
    (double)canonical.total_weight,
    canonical.path_flag,
    canonical.rcv_index,
    (double)canonical.radiance.x,
    (double)canonical.radiance.y,
    (double)canonical.radiance.z);

      global_reservoir_add_reservoir(reservoir, neighbor, rand_pick); // RIS

ccl_debug_printf(
    "streaming_pt_samples: current_pt AFTER CANONICAL: W=%f flag=%u rcv=%d rad=(%f,%f,%f)\n",
    (double)reservoir->total_weight,
    reservoir->path_flag,
    reservoir->rcv_index,
    (double)reservoir->radiance.x,
    (double)reservoir->radiance.y,
    (double)reservoir->radiance.z);

    }
  }

  reservoir->total_weight /= valid_neighbors;


ccl_debug_printf(
    "streaming_pt_samples: PT CURRENT FINAL: pixel=%u valid_neighbors=%d W=%f "
    "rad=(%f,%f,%f)\n",
    render_pixel_index,
    valid_neighbors,
    (double)reservoir->total_weight,
    (double)reservoir->radiance.x,
    (double)reservoir->radiance.y,
    (double)reservoir->radiance.z);
}

/* Evaluate ReSTIR PT final samples. */
/* TODO(weizhen): merge with restir DI. */
ccl_device void integrator_evaluate_restir_pt(KernelGlobals kg, // DEVICE_KERNEL_INTEGRATOR_RESTIR_PT_EVALUATION
                                              IntegratorState state,
                                              ccl_global float *ccl_restrict render_buffer) // !!!: GI
{
  PROFILING_INIT(kg, PROFILING_RESTIR_SPATIAL_RESAMPLING);

  const bool read_prev = INTEGRATOR_STATE(state, path, spatial_iteration) % 2;
  
  const uint32_t render_pixel_index = INTEGRATOR_STATE(state, path, render_pixel_index);

  GlobalReservoir reservoir;
  global_reservoir_init(kg, &reservoir);

  if (integrator_restir_unpack_reservoir(
          kg, &reservoir, render_pixel_index, render_buffer, read_prev))
  {
    const int sample = INTEGRATOR_STATE(state, path, sample);
    ccl_global float *buffer = film_pass_pixel_render_buffer(kg, state, render_buffer);

    global_reservoir_finalize(&reservoir);

    /* Clamp indirect light. */
    film_clamp_light(kg, &reservoir.radiance, 1);

    /* Direct light shadow. */
    // !!!: PathRayVisibility path_visibility
    const PathRayVisibility path_visibility = INTEGRATOR_STATE(state, path, visibility);

    // TODO(Tri): Change this maybe?
    film_write_combined_pass(kg, path_visibility, reservoir.path_flag, sample, reservoir.radiance, buffer);
  }

const float3 rad_ = reservoir.radiance;
if (rad_.x > 0 || rad_.y > 0 || rad_.z > 0) {
ccl_debug_printf("integrator_evaluate_restir_pt(): path_flag & PATH_RAY_VOLUME_PASS=%d\n\n",
    reservoir.path_flag & PATH_RAY_VOLUME_PASS);
} else {
  ccl_debug_printf("integrator_evaluate_restir_pt(): rad=(%f, %f, %f)\n\n", 
      (double)rad_.x, (double)rad_.y, (double)rad_.z);
}

  integrator_path_terminate(kg, state, render_buffer, DEVICE_KERNEL_INTEGRATOR_RESTIR_PT_EVALUATION);
}

ccl_device bool integrator_restir(KernelGlobals kg,
                                  IntegratorState state,
                                  ccl_global const KernelWorkTile *ccl_restrict tile,
                                  ccl_global float *ccl_restrict render_buffer,
                                  const int x,
                                  const int y,
                                  const int scheduled_sample)
{
  (void)x;
  (void)y;
  (void)scheduled_sample;

  PROFILING_INIT(kg, PROFILING_RESTIR_SPATIAL_RESAMPLING);

  SpatialReservoir current;
  spatial_reservoir_init(kg, &current);

  const uint32_t render_pixel_index = INTEGRATOR_STATE(state, path, render_pixel_index);
  if (!integrator_restir_unpack_shader(kg, &current, render_pixel_index, render_buffer)) { // !!!: Returns type... So, LIGHT_SUN==false?
    integrator_path_terminate(kg, state, render_buffer, DEVICE_KERNEL_INTEGRATOR_RESTIR);
    ccl_debug_printf("--- integrator_restir(), early Returned!!! can't unpack! ---\n\n\n");
    return false;
  }

  if (restir_volume_record(kg, render_pixel_index, render_buffer)) {
    /* Volume scatter pixel has no reuse in v1. Carry the reservoir over to the slot the
     * next iteration / final evaluation reads, so the ping-pong stays consistent. */
    const bool write_prev_v = (INTEGRATOR_STATE(state, path, spatial_iteration) + 1) % 2;
    const bool read_prev_v = INTEGRATOR_STATE(state, path, spatial_iteration) % 2;
    ccl_global float *pb = pixel_render_buffer(kg, render_pixel_index, render_buffer);

    const ccl_global float *src = pb + (read_prev_v ? kernel_data.film.pass_restir_previous_reservoir :
                                                      kernel_data.film.pass_restir_reservoir);
    ccl_global float *dst = pb + (write_prev_v ? kernel_data.film.pass_restir_previous_reservoir :
                                                 kernel_data.film.pass_restir_reservoir);

    for (int k = 0; k < RESTIR_RESERVOIR_STRIDE; k++) {
      dst[k] = src[k];
    }
    integrator_path_terminate(kg, state, render_buffer, DEVICE_KERNEL_INTEGRATOR_RESTIR);

    return false;
  }

  shader_data_setup_from_restir(kg, state, &current, render_buffer);

  /* Load random number state. */
  RNGState rng_state;
  path_state_rng_load(state, &rng_state);

  /* Plus one to account for the current pixel. */
  const int samples = kernel_data.integrator.restir_spatial_neighbors + 1;

  const int radius = kernel_data.integrator.restir_spatial_radius;
  SpatialResampling spatial_resampling(tile, radius);

  const bool visibility = kernel_data.integrator.restir_unbiased; // !!!: power heuristics 

  // TODO(Tri): M is only incremented with spatial_iteration?

  /* Uniformly sample neighboring reservoirs within a radius. There is probability to pick the same
   * reservoir twice, but the chance should be low if the radius is big enough and low descrepancy
   * samples are used. */
  streaming_di_samples(
      kg, state, &spatial_resampling, &current, &rng_state, samples, visibility, render_buffer);

  GlobalReservoir current_pt;
  global_reservoir_init(kg, &current_pt);

  streaming_pt_samples(
      kg, state, &spatial_resampling, &current_pt, &rng_state, samples, render_buffer);

  const bool write_prev = (INTEGRATOR_STATE(state, path, spatial_iteration) + 1) % 2; // !!!: Read uses const bool read_prev = spatial_iteration % 2;
// !!!: Does film_add_reservoir_pt() execute against the same buffer that the subsequent spatial iteration expects to read? Yes

  film_write_pass_reservoir(kg, state, &current.reservoir, render_buffer, write_prev);
  // !!!: film_finalize_reservoir_pt not needed
  film_write_pass_reservoir_pt(kg, state, &current_pt, render_buffer, write_prev); // light_pass

  /* Persists this sample's finalized reservoir as history for next sample's
  * streaming_temporal_sample(). */
  film_write_pass_reservoir_temporal(kg, state, &current.reservoir, render_buffer); // New, separate from film_write_pass_reservoir's ping-pong write

  /* Spatial RESTIR is a terminal GPU pass.
   * The next spatial iteration creates fresh states. */
  integrator_path_terminate(kg, state, render_buffer, DEVICE_KERNEL_INTEGRATOR_RESTIR);

  return true;
}

CCL_NAMESPACE_END