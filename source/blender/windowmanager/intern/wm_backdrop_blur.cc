/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// TODO(Tri): Prune includes
#include <cstdlib>
#include <cstring>

#include "DNA_camera_types.h"
#include "DNA_color_types.h"
#include "DNA_listBase.h"
#include "DNA_object_types.h"
#include "DNA_screen_types.h"
#include "DNA_space_types.h"
#include "DNA_userdef_types.h"
#include "DNA_view3d_types.h"
#include "DNA_windowmanager_types.h"

#include "MEM_guardedalloc.h"

#include "BLI_math_vector.hh"

#include "BLI_listbase.hh"
#include "BLI_math_matrix_c.hh"
#include "BLI_math_vector_c.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_rect.hh"
#include "BLI_utildefines.hh"

#include "BKE_context.hh"
#include "BKE_image.hh"
#include "BKE_layer.hh"
#include "BKE_scene.hh"
#include "BKE_screen.hh"

#include "GPU_batch_presets.hh"
#include "GPU_capabilities.hh"
#include "GPU_context.hh"
#include "GPU_debug.hh"
#include "GPU_framebuffer.hh"
#include "GPU_immediate.hh"
#include "GPU_matrix.hh"
#include "GPU_state.hh"
#include "GPU_texture.hh"
#include "GPU_viewport.hh"

#include "PRF_profile.hh"

#include "RE_engine.h"

#include "WM_api.hh"
#include "WM_toolsystem.hh"
#include "WM_types.hh"
#include "wm.hh"
#include "wm_draw.hh"
#include "wm_event_system.hh"
#include "wm_surface.hh"
#include "wm_window.hh"
#include "wm_window_private.hh"

#include "UI_resources.hh"
#include "UI_interface.hh"



#include "BLI_map.hh"
#include <memory>
#include "wm_backdrop_blur.hh"

namespace blender {

using std::min;
using std::clamp;
using std::round;
using std::make_unique;
using std::log2;
using std::unique_ptr;

/* -------------------------------------------------------------------- */
/** \name Backdrop blur
 * \{ */

namespace {

// namespace gpu {
// class Texture;
// class FrameBuffer;
// }

// // constexpr int BLUR_LEVELS_MAX = 5;

// // struct BackdropBlurCache {
// //   int2 win_size = int2(0);
// //   int2 level_size[BLUR_LEVELS_MAX] = {};
// //   GPUOffScreen *capture = nullptr;
// //   GPUOffScreen *level[BLUR_LEVELS_MAX] = {};
// // };
// // BackdropBlurCache g_blur;

// // /* Capture bookkeeping: rects blended into the window since `g_blur.capture` was last updated. */
// // bool g_capture_valid = false;
// // Vector<rcti> g_blended_since_capture;

// }  // namespace

// !!!: ---------------------------------------------------------------------------------
}  // namespace

BackdropBlurParams blur_params_from_wcol(const uiWidgetColors &w)
{
  BackdropBlurParams p = {w.blur_radius, w.blur_saturation, w.blur_contrast,
                          w.blur_brightness, w.blur_dispersion, w.blur_noise};
  p.type = w.blur_type;
  /* Liquid Glass. */
  p.glass_refraction = w.glass_refraction; p.glass_curve = w.glass_curve;
  p.glass_aberration = w.glass_aberration; p.glass_highlight = w.glass_highlight;
  p.glass_edge = w.glass_edge;
  return p;
}

// // /* Floating regions (menus, popovers, tooltips, pies) only need blur when one of their theme
// //  * backgrounds is translucent. */
// // static bool wm_floating_region_wants_blur()
// // {
// //   const ThemeUI &tui = ui::theme::theme_get()->tui;
// //   return (tui.wcol_menu_back.blur && tui.wcol_menu_back.inner[3] < 255) ||
// //          (tui.wcol_tooltip.blur && tui.wcol_tooltip.inner[3] < 255) ||
// //          (tui.wcol_pie_menu.blur && tui.wcol_pie_menu.inner[3] < 255);
// // }

// TODO(Tri): Complete
/* Which theme widget style a floating region uses. \a r_rect_mask is true only for regions
 * whose popup rect we can mask exactly (menus, popovers). */
const uiWidgetColors *wm_floating_region_wcol(const ARegion *region, bool *r_rect_mask)
{
  const ThemeUI &tui = ui::theme::theme_get()->tui;
  *r_rect_mask = false;
  if (ui::region_has_pie_menu(region)) {
    return &tui.wcol_pie_menu; /* Full-window region, not a rounded rect. */
  }
  if (!ui::region_has_blocks(region)) {
    return &tui.wcol_tooltip;
  }
  *r_rect_mask = true;
  return &tui.wcol_menu_back; /* Menus, popovers. */
}

// static bool blur_capture_stale(const rcti &r)
// {
//   if (!g_capture_valid) {
//     return true;
//   }
//   for (const rcti &b : g_blended_since_capture) {
//     if (BLI_rcti_isect(&b, &r, nullptr)) {
//       return true;
//     }
//   }
//   return false;
// }

// static void wm_backdrop_blur_frame_begin()
// {
//   g_capture_valid = false;
//   g_blended_since_capture.clear();
// }

// static GPUOffScreen *blur_offscreen_create(int2 size)
// {
//   GPUOffScreen *ofs = GPU_offscreen_create(size.x,
//                                            size.y,
//                                            false,
//                                            gpu::TextureFormat::UNORM_8_8_8_8,
//                                            GPU_TEXTURE_USAGE_SHADER_READ,
//                                            false,
//                                            nullptr);
//   if (ofs) {
//     gpu::Texture *tx = GPU_offscreen_color_texture(ofs);
//     GPU_texture_filter_mode(tx, true);
//     GPU_texture_extend_mode(tx, GPU_SAMPLER_EXTEND_MODE_EXTEND);
//   }
//   return ofs;
// }

// static void blur_cache_free()
// {
//   if (g_blur.capture) {
//     GPU_offscreen_free(g_blur.capture);
//     g_blur.capture = nullptr;
//   }
//   for (GPUOffScreen *&l : g_blur.level) {
//     if (l) {
//       GPU_offscreen_free(l);
//       l = nullptr;
//     }
//   }
//   g_blur.win_size = int2(0);
//   g_capture_valid = false;
// }

// void wm_backdrop_blur_free()
// {
//   blur_cache_free();
//   g_blended_since_capture.clear_and_shrink();
// }

// bool blur_cache_ensure(int2 win_size)
// {
//   if (g_blur.capture && g_blur.win_size == win_size) {
//     return true;
//   }
//   blur_cache_free(); /* Also invalidates the capture. */
//   g_blur.win_size = win_size;
//   g_blur.capture = blur_offscreen_create(win_size);
//   for (int i = 0; i < BLUR_LEVELS_MAX; i++) {
//     g_blur.level_size[i] = math::max(int2(1), (win_size + (1 << (i + 1)) - 1) >> (i + 1));
//     g_blur.level[i] = blur_offscreen_create(g_blur.level_size[i]);
//   }
//   return g_blur.capture != nullptr;
// }

// MARK: - 

/* One Kawase pass. Renders into the (0, 0, dst_px) corner of `dst`. */
void crystal_blur_pass(gpu::Texture *src,
                        GPUOffScreen *dst,
                        const int2 dst_px,
                        const float4 &src_rect,   /* uv origin + scale of the content. */
                        const float4 &clamp_rect, /* uv min + max allowed for taps. */
                        const int mode,           /* 0: down, 1: up. */
                        const float offset)
{
  gpu::FrameBuffer *fb;
  gpu::Texture *color, *depth;
  GPU_offscreen_viewport_data_get(dst, &fb, &color, &depth);
  GPU_framebuffer_bind(fb);
  GPU_viewport(0, 0, dst_px.x, dst_px.y);
  GPU_scissor_test(false);

  GPU_matrix_push();
  GPU_matrix_push_projection();
  GPU_matrix_identity_set();
  GPU_matrix_identity_projection_set();

  gpu::Shader *sh = GPU_shader_get_builtin_shader(GPU_SHADER_2D_BACKDROP_BLUR);
  GPU_shader_bind(sh);
  const float rect_geom[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
  const float2 halfpixel = 0.5f * float2(src_rect.z, src_rect.w) / float2(dst_px);
  GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, "rect_geom"), 4, 1, rect_geom);
  GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, "src_rect"), 4, 1, src_rect);
  GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, "clamp_rect"), 4, 1, clamp_rect);
  GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, "halfpixel"), 2, 1, halfpixel);
  GPU_shader_uniform_1f(sh, "offset", offset);
  GPU_shader_uniform_1i(sh, "mode", mode);
  GPU_texture_bind(src, GPU_shader_get_sampler_binding(sh, "image"));

  gpu::Batch *quad = GPU_batch_preset_quad();
  GPU_batch_set_shader(quad, sh);
  GPU_batch_draw(quad);

  GPU_texture_unbind(src);
  GPU_matrix_pop_projection();
  GPU_matrix_pop();
}

// /* Content of level `i` as uv rect inside its texture, shrunk half a texel for the clamp. */
// float4 blur_level_rect(int i, int2 content_px, float4 *r_clamp)
// {
//   const float2 tsize = float2(g_blur.level_size[i]); // !!!: g_blur
//   const float2 scale = float2(content_px) / tsize;
//   *r_clamp = float4(0.5f / tsize.x, 0.5f / tsize.y, scale.x - 0.5f / tsize.x, scale.y - 0.5f / tsize.y);
//   return float4(0.0f, 0.0f, scale.x, scale.y);
// }

// MARK: - Glass Appearance

// TODO(Tri): Expose through the theme. Values are placeholders to tune by eye...
LiquidGlassShapesAppearance liquidGlassAppearance(const float2 half_size)
{
  const float s = UI_SCALE_FAC;
  /* Radius, relative to 1/2 shorter side */
  const float R = min(half_size.x, half_size.y); // !!!(Tri): UNUSED
  LiquidGlassShapesAppearance a{};

  a.layers[0] = {1.0f, 0.0f, 0.0f, 0.0f, 0.35f, true, 0.0f};
  a.layers[1] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false, 0.0f};
  a.layers[2] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false, 0.0f};
  a.shadowStrength = 0.0f; // Blender already draws the menu shadow.
  a.shadowBlur = 8.0f * s;
  a.shadowDrop = 4.0f * s;
  // a.rimWidth = 5.0f * s; // !!!: Wrong: Grows the blurred region...
  a.rimDarkAppearanceScale = 1.0f;
  // a.glassBand = min(0.32f * R, R); // Source: 0.32 * radius.
  // a.glassShift = 0.4f * R;              // Source: ~0.4 * radius.
  return a;
}

BackdropBlurResult backdrop_blur_chain(BackdropBlurCache &cache,
                                       gpu::Texture *src,
                                       const float4 &src_uv,
                                       const int2 size_px,
                                       const float radius)
{
  /* Radius -> (levels, offset): blur size is roughly `offset * 2^levels`, and offsets above
   * ~2.5 get blocky, so large radii use more levels instead. */
  const int levels = clamp(int(round(log2(radius))), 1, BLUR_LEVELS_MAX);
  const float offset = clamp(radius / float(1 << levels), 0.5f, 2.5f);

  int2 content[BLUR_LEVELS_MAX];
  for (int i = 0; i < levels; i++) {
    content[i] = math::max(int2(1), (size_px + (1 << (i + 1)) - 1) >> (i + 1));
  }

  crystal_blur_pass(src, cache.level[0], content[0], src_uv, float4(0, 0, 1, 1), 0, offset);
  for (int i = 1; i < levels; i++) {
    float4 clamp_rect;
    const float4 src_rect = cache.level_rect(i - 1, content[i - 1], &clamp_rect);
    crystal_blur_pass(GPU_offscreen_color_texture(cache.level[i - 1]), cache.level[i], content[i],
              src_rect, clamp_rect, 0, offset);
  }

  for (int i = levels - 2; i >= 0; i--) {
    float4 clamp_rect;
    const float4 src_rect = cache.level_rect(i + 1, content[i + 1], &clamp_rect);
    crystal_blur_pass(GPU_offscreen_color_texture(cache.level[i + 1]), cache.level[i], content[i],
              src_rect, clamp_rect, 1, offset);
  }

  BackdropBlurResult r;
  r.texture = GPU_offscreen_color_texture(cache.level[0]);
  r.rect = cache.level_rect(0, content[0], &r.clamp);
  return r;
}

static GPUOffScreen *blur_offscreen_create(int2 size)
{
  GPUOffScreen *ofs = GPU_offscreen_create(size.x, size.y, false,
                                           gpu::TextureFormat::UNORM_8_8_8_8,
                                           GPU_TEXTURE_USAGE_SHADER_READ, false, nullptr);
  if (ofs) {
    gpu::Texture *tx = GPU_offscreen_color_texture(ofs);
    GPU_texture_filter_mode(tx, true);
    GPU_texture_extend_mode(tx, GPU_SAMPLER_EXTEND_MODE_EXTEND);
  }
  return ofs;
}

// MARK: - Cache

bool BackdropBlurCache::ensure(int2 new_size)
{
  if (capture && size == new_size) {
    return true;
  }
  free(); /* Also invalidates the capture. */

  size = new_size;
  capture = blur_offscreen_create(new_size);
  if (!capture) {
    return false;
  }

  for (int i = 0; i < BLUR_LEVELS_MAX; i++) {
    level_size[i] = math::max(int2(1), (new_size + (1 << (i + 1)) - 1) >> (i + 1));
    level[i] = blur_offscreen_create(level_size[i]);
    /* Cut out on partial chains and let the caller retry. */
    if (!level[i]) {
      free();
      return false;
    }
  }

  return capture != nullptr;
}

bool BackdropBlurCache::stale(const rcti &r) const
{
  if (!valid_) {
    return true;
  }
  for (const rcti &b : blended_) {
    if (BLI_rcti_isect(&b, &r, nullptr)) {
      return true;
    }
  }
  return false;
}

void BackdropBlurCache::invalidate()
{
  valid_ = false;
  blended_.clear();
}

void BackdropBlurCache::mark_captured()
{
  valid_ = true;
  blended_.clear();
}

void BackdropBlurCache::mark_drawn(const rcti &r)
{
  blended_.append(r);
}

void BackdropBlurCache::free()
{
  if (capture) {
    GPU_offscreen_free(capture);
    capture = nullptr;
  }
  for (GPUOffScreen *&l : level) {
    if (l) {
      GPU_offscreen_free(l);
      l = nullptr;
    }
  }
  size = int2(0);
  valid_ = false;
  blended_.clear();
}

/* Content of level `i` as uv rect inside its texture, shrunk half a texel for the clamp. */
float4 BackdropBlurCache::level_rect(int i, int2 content_px, float4 *r_clamp) const
{
  const float2 tsize = float2(level_size[i]);
  const float2 scale = float2(content_px) / tsize;
  *r_clamp = float4(0.5f / tsize.x, 0.5f / tsize.y, scale.x - 0.5f / tsize.x, scale.y - 0.5f / tsize.y);
  return float4(0.0f, 0.0f, scale.x, scale.y);
}

/* One cache per window, so windows of different sizes don't thrash a shared one. */
static Map<const wmWindow *, unique_ptr<BackdropBlurCache>> &blur_caches()
{
  static Map<const wmWindow *, unique_ptr<BackdropBlurCache>> caches;
  return caches;
}

BackdropBlurCache &wm_backdrop_blur_cache_get(const wmWindow *win)
{
  return *blur_caches().lookup_or_add_cb(win, []() { return make_unique<BackdropBlurCache>(); });
}

void wm_backdrop_blur_window_free(const wmWindow *win)
{
  if (unique_ptr<BackdropBlurCache> *c = blur_caches().lookup_ptr(win)) {
    (*c)->free();
    blur_caches().remove(win);
  }
}

void wm_backdrop_blur_free()
{
  for (auto &c : blur_caches().values()) {
    c->free();
  }
  blur_caches().clear();
}

} // namespace blender