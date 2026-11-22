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

using math::max; // TODO(Tri): Drop this, dangerous!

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

// MARK: - WCOL

BackdropBlurParams blur_params_from_wcol(const uiWidgetColors &w)
{
  BackdropBlurParams p = {w.blur_radius, w.blur_saturation, w.blur_contrast,
                          w.blur_brightness, w.blur_dispersion, w.blur_bloom};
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
//     g_blur.level_size[i] = max(int2(1), (win_size + (1 << (i + 1)) - 1) >> (i + 1));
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
  // const float R = min(half_size.x, half_size.y); // !!!(Tri): UNUSED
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

/* Radius -> (levels, offset): blur size is roughly `offset * 2^levels`, and offsets above
 * ~2.5 get blocky, so large radii use more levels instead. */
static void blur_levels_from_radius(const float radius, int &r_levels, float &r_offset)
{
  r_levels = clamp(int(round(log2(radius))), 1, BLUR_LEVELS_MAX);
  r_offset = clamp(radius / float(1 << r_levels), 0.5f, 2.5f);
}

BackdropBlurResult backdrop_blur_chain(BackdropBlurCache &cache,
                                       gpu::Texture *src,
                                       const float4 &src_uv,
                                       const int2 size_px,
                                       const float radius)
{
  int levels;
  float offset;

  /* Skip the chain when the radius is below 0.5 and sample the capture directly. 
   * The composites must bind blur.texture instead of cache.level[0] for blur_tx. */
  if (radius < 0.5f) {
    const float2 tex = float2(GPU_texture_width(src), GPU_texture_height(src));
    BackdropBlurResult r;
    r.texture = src;
    r.rect = src_uv;
    r.clamp = float4(src_uv.x + 0.5f / tex.x, src_uv.y + 0.5f / tex.y,
                    src_uv.x + src_uv.z - 0.5f / tex.x, src_uv.y + src_uv.w - 0.5f / tex.y);
    return r;
  }

  blur_levels_from_radius(radius, levels, offset);

  int2 content[BLUR_LEVELS_MAX];
  for (int i = 0; i < levels; i++) {
    content[i] = max(int2(1), (size_px + (1 << (i + 1)) - 1) >> (i + 1));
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

/** Copy of \a tb with its effect strengthened by \a factor (0.1 = +10%). For small elements
 * such as the axes balls, or to emphasize selected and active items. */
ThemeBlur WM_backdrop_blur_intensified(const ThemeBlur &tb, float factor)
{
  ThemeBlur r = tb;
  const float k = 1.0f + factor;
  r.glass_refraction *= k;
  r.glass_curve *= k;
  r.glass_aberration *= k;
  r.glass_highlight *= k;
  r.dispersion *= k;
  r.saturation = 1.0f + (tb.saturation - 1.0f) * k; /* Scale the deviation from neutral. */
  r.contrast *= k;
  /* Radius stays: a bigger blur would swallow a small element. */
  return r;
}

BackdropBlurParams blur_params_intensified(const BackdropBlurParams &p, const float factor)
{
  BackdropBlurParams r = p;
  const float k = 1.0f + factor;
  r.glass_refraction *= k;
  r.glass_curve *= k;
  r.glass_aberration *= k;
  r.glass_highlight *= k;
  r.dispersion *= k;
  r.saturation = 1.0f + (p.saturation - 1.0f) * k; /* Scale the deviation from neutral. */
  r.contrast *= k;
  /* Radius stays: a bigger blur would swallow a small element. */
  return r;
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
    level_size[i] = max(int2(1), (new_size + (1 << (i + 1)) - 1) >> (i + 1));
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
static Map<const void *, unique_ptr<BackdropBlurCache>> &blur_caches()
{
  static Map<const void *, unique_ptr<BackdropBlurCache>> caches;
  return caches;
}

BackdropBlurCache &wm_backdrop_blur_cache_get(const void *key)
{
  return *blur_caches().lookup_or_add_cb(key, []() { return make_unique<BackdropBlurCache>(); });
}

void wm_backdrop_blur_window_free(const void *key)
{
  if (unique_ptr<BackdropBlurCache> *c = blur_caches().lookup_ptr(key)) {
    (*c)->free();
    blur_caches().remove(key);
  }
}

void wm_backdrop_blur_free()
{
  for (auto &c : blur_caches().values()) {
    c->free();
  }
  blur_caches().clear();
}

// MARK: - Window

/*
Two flaws: the chain samples only the clipped rect r, but the mask uses rect_px.
For nodes partly off-screen the blur content is cropped, so the clamp rect is wrong
at the cut edge. It’s cosmetic, and I’d fix it after the basics work. And blur_composite_rect’s
rect_geom should use r when the node is clipped.
*/

BackdropBlurParams blur_params_from_theme_blur(const ThemeBlur &tb)
{
  BackdropBlurParams p = {tb.radius, tb.saturation, tb.contrast, tb.brightness, tb.dispersion, tb.bloom};
  p.type = tb.type;
  p.glass_refraction = tb.glass_refraction;
  p.glass_curve = tb.glass_curve;
  p.glass_aberration = tb.glass_aberration;
  p.glass_highlight = tb.glass_highlight;
  p.glass_edge = tb.glass_edge;
  return p;
}

/* Draw the blurred level through a rounded-rect mask. `rect` is in source px (origin 0), so
 * `gl_FragCoord` and the mask share a space. */
static void blur_composite_rect(const BackdropBlurParams &p,
                                gpu::Texture *capture_tx,
                                gpu::Texture *blur_tx,
                                const rcti &rect,
                                const float4 &blur_rect,
                                const float4 &blur_clamp)
{
  const float2 rect_size(BLI_rcti_size_x(&rect), BLI_rcti_size_y(&rect));

  const float material[4] = {p.saturation, p.brightness, p.bloom, 1.0f + p.contrast};
  const float material2[4] = {p.dispersion, 0.0f, 0.0f, 0.0f}; // TODO(Tri): Alpha? 

  const float half_x = 0.5f * rect_size.x, half_y = 0.5f * rect_size.y;
  const float mask_rect[4] = {
      rect.xmin + half_x,
      rect.ymin + half_y,
      half_x, half_y
  };
  const float mask_info[4] = {
      min(p.corner_radius,
      min(half_x, half_y)),
      1.0f, rect_size.x,
      rect_size.y
  };
  const float mask_corners[4] = {1, 1, 1, 1};

  const float rect_geom[4] = {
      float(rect.xmin),
      float(rect.ymin),
      float(rect.xmax + 1),
      float(rect.ymax + 1)
  };
  const float rect_icon[4] = {0, 0, 1, 1};

  const bool use_glass = p.type == TH_BLUR_LIQUID_GLASS;
  gpu::Shader *sh = GPU_shader_get_builtin_shader(
      use_glass ? GPU_SHADER_2D_BACKDROP_LIQUID_GLASS : GPU_SHADER_2D_BACKDROP_COMPOSITE);
  GPU_shader_bind(sh);
  auto set4 = [&](const char *name, const float *v) {
    GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, name), 4, 1, v);
  };
  set4("material", material);
  set4("material2", material2);
  set4("mask_rect", mask_rect);
  set4("mask_info", mask_info);
  set4("mask_corners", mask_corners);
  set4("blur_clamp", blur_clamp);
  set4("rect_geom", rect_geom);
  set4("rect_icon", rect_icon);
  set4("blur_rect", blur_rect);
  /* The alpha-threshold path is unused here, but the sampler must still be bound. */
  GPU_texture_bind(capture_tx, GPU_shader_get_sampler_binding(sh, "region_tx"));
  GPU_texture_bind(blur_tx,    GPU_shader_get_sampler_binding(sh, "blur_tx"));

  if (use_glass) {
    const LiquidGlassShapesAppearance a = liquidGlassAppearance(float2(half_x, half_y));
    const float gradient[4] = {1, 1, 1, 1};
    float layer_style[3][4], layer_rim[3][4];

    for (int i = 0; i < 3; i++) {
      const LiquidGlassLayerStyle &l = a.layers[i];
      const float style[4] = {l.alpha, l.fill, l.saturation, l.matte};
      const float rim[4] = {l.rim, l.refracts ? 1.0f : 0.0f, l.plainAlpha, 0.0f};
      memcpy(layer_style[i], style, sizeof(style));
      memcpy(layer_rim[i], rim, sizeof(rim));
    }
    const float min_dim = 2.0f * min(half_x, half_y);
    const float params[4] = {
        0.0f,
        0.0f,
        max(p.glass_edge * min_dim, 1.0f),
        a.rimDarkAppearanceScale
    };
    const float lens[4] = {p.glass_refraction * min_dim, p.glass_curve * min_dim,
                           p.glass_aberration * min_dim, p.glass_highlight};
    const float light[4] = {p.light_dir[0], p.light_dir[1], 0.0f, 0.0f};
    const float shadow[4] = {a.shadowStrength, a.shadowBlur, a.shadowDrop, rect_size.x};

    set4("glass_lens", lens);
    set4("glass_gradient0", gradient);
    set4("glass_gradient1", gradient);
    GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, "glass_layer_style"),
                                4, 3, &layer_style[0][0]);
    GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, "glass_layer_rim"),
                                4, 3, &layer_rim[0][0]);
    set4("glass_params", params);
    GPU_shader_uniform_float_ex(sh, GPU_shader_get_uniform(sh, "glass_light"), 4, 1, light);
    set4("glass_shadow", shadow);
  }

  GPU_blend(GPU_BLEND_ALPHA_PREMULT);
  gpu::Batch *quad = GPU_batch_preset_quad();
  GPU_batch_set_shader(quad, sh);
  GPU_batch_draw(quad);

  GPU_texture_unbind(capture_tx);
  GPU_texture_unbind(blur_tx);
}

void WM_backdrop_blur_rect_begin(const ARegion *region)
{
  wm_backdrop_blur_cache_get(region).invalidate();
}

void WM_backdrop_blur_rect_done(const ARegion *region, const rcti &rect_px)
{
  wm_backdrop_blur_cache_get(region).mark_drawn(rect_px);
}

void WM_backdrop_blur_rect(ARegion *region, const rcti &rect_px, const float radius_px,
                           const ThemeBlur *tb_in, GPUViewport *merge_source, const float *light_dir)
{
  const ThemeBlur &tb = tb_in ? *tb_in : ui::theme::theme_get()->space_node.overlap_blur;
  if (!tb.enable || (tb.radius < 0.5f && tb.type != TH_BLUR_LIQUID_GLASS)) {
    return;
  }
  gpu::FrameBuffer *source_fb = GPU_framebuffer_active_get();
  if (!source_fb) {
    return;
  }
  BackdropBlurParams p = blur_params_from_theme_blur(tb);
  p.corner_radius = radius_px;

  p = blur_params_size_boosted(p, float(min(BLI_rcti_size_x(&rect_px), BLI_rcti_size_y(&rect_px))));

  if (light_dir) {
    p.light_dir[0] = light_dir[0];
    p.light_dir[1] = light_dir[1];
  }

  const int2 size(region->winx, region->winy);
  BackdropBlurCache &cache = wm_backdrop_blur_cache_get(region);
  if (!cache.ensure(size)) {
    return;
  }

  /* Clip to the region (+ margin). */
  rcti padded = rect_px;
  BLI_rcti_pad(&padded, 2, 2);
  const rcti bounds = {0, size.x - 1, 0, size.y - 1};
  rcti r;
  if (!BLI_rcti_isect(&padded, &bounds, &r)) {
    return;
  }
  const int2 rect_size(BLI_rcti_size_x(&r) + 1, BLI_rcti_size_y(&r) + 1);

  /* Save state the chain disturbs. */
  int viewport[4], scissor[4];
  GPU_viewport_size_get_i(viewport);
  GPU_scissor_get(scissor);
  const GPUBlend old_blend = GPU_blend_get();

  /* I) Capture the region as drawn so far (links, frames, earlier nodes). */
  gpu::FrameBuffer *cap_fb;
  gpu::Texture *cap_tx, *cap_depth;
  GPU_offscreen_viewport_data_get(cache.capture, &cap_fb, &cap_tx, &cap_depth);

  if (cache.stale(r)) {
    if (merge_source) {
    /* In 3D viewport the overlay buffer has no scene in it, so build the merged image. */
      GPU_viewport_draw_merged_to_fb(merge_source, cap_fb);
    }
    else {
      GPU_framebuffer_blit(source_fb, 0, cap_fb, 0, GPU_COLOR_BIT);
    }
    cache.mark_captured();
  }

  /* II) Kawase chain over the node's rect only. */
  const float4 src_uv(float(r.xmin) / size.x, float(r.ymin) / size.y,
                      float(rect_size.x) / size.x, float(rect_size.y) / size.y);
  const BackdropBlurResult blur = backdrop_blur_chain(cache, cap_tx, src_uv, rect_size, p.radius);

  /* III) Rebind back into the region source_fb, composite through the node's shape. */
  GPU_framebuffer_bind_no_srgb(source_fb);
  GPU_viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  GPU_scissor(scissor[0], scissor[1], scissor[2], scissor[3]);

  GPU_matrix_push_projection();
  GPU_matrix_push();
  GPU_matrix_identity_set();
  GPU_matrix_ortho_set(0, size.x, 0, size.y, GPU_MATRIX_ORTHO_CLIP_NEAR_DEFAULT,
                       GPU_MATRIX_ORTHO_CLIP_FAR_DEFAULT);

  /* Mask with the node's own rect, not the padded one. */
  blur_composite_rect(p, cap_tx, blur.texture, rect_px, blur.rect, blur.clamp);

  GPU_matrix_pop();
  GPU_matrix_pop_projection();
  GPU_blend(old_blend); /* node_draw_space() keeps ALPHA blending on for the whole pass. */
}

BackdropBlurParams blur_params_size_boosted(const BackdropBlurParams &p, const float short_px)
{
  // const float x = clamp((short_px - 48.0f) / (200.0f - 48.0f), 0.0f, 1.0f); // !!!: Smoothstep
  // const float small = 1.0f - x * x * (3.0f - 2.0f * x);
  // const float k = 1.0f + 1.5f * small;
  /* Reciprocal: f(s) = 1 / (1 + (s / s0)^n) */
//   const float small = 1.0f / (1.0f + powf(short_px / 128.0f, 3.0f));
//   const float k = 1.0f + 1.5f * small;

  /* Small elements get a stronger lens: boost k goes from 1+1.5 (tiny) to 1 (large). The glass
  * settings are relative to element size, so tiny shapes otherwise look like plain alpha-blended panels. */
  const float small = ui::size_falloff(short_px, 128.0f, 3.0f);
  const float k = 1.0f + 1.5f * small;

// fprintf(stderr, "blur_params_size_boosted(): small=%.3f k=%.3f\n", small, k);

  BackdropBlurParams r = p;
  r.glass_refraction *= k;
  r.glass_curve *= k;
  r.glass_aberration *= k;
  return r;
}

} // namespace blender