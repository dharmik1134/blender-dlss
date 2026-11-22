/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "DNA_theme_types.h"

#include "BLI_math_vector_types.hh"
#include "BLI_rect.hh"
#include "BLI_vector.hh"

#include "GPU_texture.hh"

namespace blender {

struct ARegion;
struct GPUOffScreen;
// struct uiWidgetColors;
struct wmWindow;

constexpr int BLUR_LEVELS_MAX = 5;

// struct BackdropBlurContext {
//   gpu::Texture *source_tx;   /* What to capture: window back buffer or a region color texture. */
//   gpu::FrameBuffer *source_fb;
//   int2 size;                 /* Size of the source in px. */
//   int2 origin;               /* Window px of the source's (0,0): region winrct min for nodes, 0 for windows. */
// };

// class BackdropBlurCache {   /* One per window (key: wmWindow *), or per region for nodes. */
//   int2 size_;
//   GPUOffScreen *capture_, *level_[BLUR_LEVELS_MAX];
//   bool valid_;
//   Vector<rcti> blended_;
//  public:
//   bool ensure(int2 size);
//   bool stale(const rcti &r) const;
//   void invalidate();
//   void mark_drawn(const rcti &r);
//   void free();
// };

// /* Capture if stale, run the Kawase chain over `rect` (source px). Returns false on failure. */
// bool backdrop_blur_run(BackdropBlurCache &cache, const BackdropBlurContext &ctx,
//                        const rcti &rect, float radius);

// /* One masked composite draw. */
// void backdrop_blur_composite(const BackdropBlurCache &cache, const BackdropBlurParams &p,
//                              const BackdropBlurContext &ctx, const rcti &rect,
//                              const rcti *inner, float radius, const float corners[4],


struct BackdropBlurParams {
  float radius, saturation, contrast, brightness, dispersion, bloom;
  float corner_radius = 0.0f;
  float corners[4] = {1, 1, 1, 1};
  int type = 0; /* #eThemeBlurType */
  /* Key light, view space. */
  float light_dir[2] = {1.0f, 0.0f};
  /* Liquid Glass. */
  float glass_refraction = 0, glass_curve = 0, glass_aberration = 0, glass_highlight = 0,
        glass_edge = 0;
  /* Region-specific mask. For values less than 0 derive from `menu_shadow_fac`.*/
  float alpha_threshold = 0.02f; /* 0.02 for fallback safety. */
};

/** Capture + blur chain textures & capture bookkeeping. One per window. */
struct BackdropBlurCache {
  int2 size = int2(0);
  int2 level_size[BLUR_LEVELS_MAX] = {};
  GPUOffScreen *capture = nullptr;
  GPUOffScreen *level[BLUR_LEVELS_MAX] = {};

  /** (Re)allocate for a source of \a new_size px. Invalidates the capture on change. */
  bool ensure(int2 new_size);
  /** True if the capture is missing, or something drawn since overlaps \a r. */
  bool stale(const rcti &r) const;
  /** Forget the capture (the source changed in a way we don't track). */
  void invalidate();
  /** The capture was just refreshed. */
  void mark_captured();
  /** \a r was blended into the source after the last capture. */
  void mark_drawn(const rcti &r);
  void free();
  /** Content of level \a i as uv rect inside its texture, and the clamp rect for taps. */
  float4 level_rect(int i, int2 content_px, float4 *r_clamp) const;

 private:
  bool valid_ = false;
  Vector<rcti> blended_;
};

// MARK: - `wm_backdrop_blur.cc`

BackdropBlurCache &wm_backdrop_blur_cache_get(const void *key);
void wm_backdrop_blur_window_free(const void *key);
void wm_backdrop_blur_free();

BackdropBlurParams blur_params_from_wcol(const uiWidgetColors &w);
const uiWidgetColors *wm_floating_region_wcol(const ARegion *region, bool *r_rect_mask);

/** One Kawase pass. Renders into the (0, 0, dst_px) corner of \a dst. */
void crystal_blur_pass(gpu::Texture *src, // TODO(Tri): Rename
                       GPUOffScreen *dst,
                       const int2 dst_px,
                       const float4 &src_rect,
                       const float4 &clamp_rect,
                       const int mode,
                       const float offset);

// MARK: - Appearance

struct LiquidGlassLayerStyle {
  float alpha, fill, saturation, matte, rim;
  bool refracts;
  float plainAlpha;
};

struct LiquidGlassShapesAppearance {
  LiquidGlassLayerStyle layers[3];
  float shadowStrength, shadowBlur, shadowDrop;
  float rimWidth, rimDarkAppearanceScale;
  float glassBand, glassShift;
};

LiquidGlassShapesAppearance liquidGlassAppearance(const float2 half_size);

struct BackdropBlurResult {
  gpu::Texture *texture; /* cache.level[0]. */
  float4 rect;           /* UV rect of the content inside the texture (blur_rect). */
  float4 clamp;          /* Valid UV range for taps (blur_clamp). */
};

/** Run the dual-Kawase chain on \a src (UV rect \a src_uv covers \a size_px source pixels). */
BackdropBlurResult backdrop_blur_chain(BackdropBlurCache &cache,
                                       gpu::Texture *src,
                                       const float4 &src_uv,
                                       int2 size_px,
                                       float radius);

/** Copy of \a tb with its effect strengthened by \a factor (0.1 = +10%). For small elements
 * such as the axes balls, or to emphasize selected and active items. */
ThemeBlur WM_backdrop_blur_intensified(const ThemeBlur &tb, float factor);

/** Copy of \a p with its effect strengthened by \a factor (0.1 = +10%): the same scaling as
 * #WM_backdrop_blur_intensified, for emphasized items recorded in #RegionBlurRect::strength. */
BackdropBlurParams blur_params_intensified(const BackdropBlurParams &p, const float factor);

/* Small elements get a stronger lens: glass settings are relative to the element size, so tiny
 * elements would otherwise look like plain translucent panels. 1 + k at <=48px, none at >=200px. */
BackdropBlurParams blur_params_size_boosted(const BackdropBlurParams &p, const float short_px);

}  // namespace blender