/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 */

#include "GHOST_WindowAndroid.hh"
#include "GHOST_SystemAndroid.hh"

#ifdef WITH_VULKAN_BACKEND
#  include "GHOST_ContextVK.hh"
#endif

#include <algorithm>

#include <android/native_window.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>

GHOST_WindowAndroid::GHOST_WindowAndroid(GHOST_SystemAndroid *system,
                                         const char *title,
                                         uint32_t width,
                                         uint32_t height,
                                         GHOST_TWindowState state,
                                         GHOST_TDrawingContextType type,
                                         const GHOST_ContextParams &context_params,
                                         const GHOST_GPUDevice &preferred_device,
                                         ANativeWindow *native_window,
                                         const bool exclusive)
    : GHOST_Window(width, height, state, context_params, exclusive),
      system_(system),
      native_window_(native_window),
      preferred_device_(preferred_device),
      title_(title ? title : ""),
      width_(int32_t(width)),
      height_(int32_t(height))
{
  if (native_window_) {
    ANativeWindow_acquire(native_window_);
  }
  updateGeometry();

  if (setDrawingContextType(type) == GHOST_kSuccess) {
    valid_setup_ = true;
  }
}

GHOST_WindowAndroid::~GHOST_WindowAndroid()
{
  releaseNativeHandles();
  if (native_window_) {
    ANativeWindow_release(native_window_);
  }
}

GHOST_Context *GHOST_WindowAndroid::newDrawingContext(GHOST_TDrawingContextType type)
{
  switch (type) {
#ifdef WITH_VULKAN_BACKEND
    case GHOST_kDrawingContextTypeVulkan: {
      GHOST_Context *context = new GHOST_ContextVK(
          want_context_params_, native_window_, 1, 1, preferred_device_, &hdr_info_);
      if (context->initializeDrawingContext()) {
        return context;
      }
      delete context;
      return nullptr;
    }
#endif

    default:
      /* Unsupported backend. */
      return nullptr;
  }
}

void GHOST_WindowAndroid::setNativeWindow(ANativeWindow *native_window)
{
  if (native_window == native_window_) {
    return;
  }
  if (native_window) {
    ANativeWindow_acquire(native_window);
  }

#ifdef WITH_VULKAN_BACKEND
  if (getDrawingContextType() == GHOST_kDrawingContextTypeVulkan) {
    GHOST_ContextVK *context = static_cast<GHOST_ContextVK *>(getContext());
    context->setAndroidWindow(native_window);
  }
#endif

  if (native_window_) {
    ANativeWindow_release(native_window_);
  }
  native_window_ = native_window;

  updateGeometry();
  invalidate();
}

void GHOST_WindowAndroid::updateGeometry()
{
  if (native_window_ == nullptr) {
    return;
  }
  width_ = ANativeWindow_getWidth(native_window_);
  height_ = ANativeWindow_getHeight(native_window_);

  /* Only the main window covers the screen, and is affected by system bars and cutouts. */
  if (system_->getMainWindow() != nullptr && system_->getMainWindow() != this) {
    return;
  }
  GameActivity *activity = system_->getApp()->activity;
  int32_t insets[4] = {0, 0, 0, 0};
  for (const GameCommonInsetsType type :
       {GAMECOMMON_INSETS_TYPE_SYSTEM_BARS, GAMECOMMON_INSETS_TYPE_DISPLAY_CUTOUT})
  {
    ARect rect = {};
    GameActivity_getWindowInsets(activity, type, &rect);
    insets[0] = std::max(insets[0], int32_t(rect.left));
    insets[1] = std::max(insets[1], int32_t(rect.top));
    insets[2] = std::max(insets[2], int32_t(rect.right));
    insets[3] = std::max(insets[3], int32_t(rect.bottom));
  }
  std::copy_n(insets, 4, insets_);
}

GHOST_TSuccess GHOST_WindowAndroid::invalidate()
{
  if (invalid_window_ == false) {
    system_->addDirtyWindow(this);
    invalid_window_ = true;
  }
  return GHOST_kSuccess;
}

bool GHOST_WindowAndroid::getValid() const
{
  return GHOST_Window::getValid() && valid_setup_;
}

void GHOST_WindowAndroid::getWindowBounds(GHOST_Rect &bounds) const
{
  getClientBounds(bounds);
}

void GHOST_WindowAndroid::getClientBounds(GHOST_Rect &bounds) const
{
  bounds.set(0, 0, width_, height_);
}

void GHOST_WindowAndroid::getSafeArea(GHOST_Rect &bounds) const
{
  bounds.set(insets_[0], insets_[1], width_ - insets_[2], height_ - insets_[3]);
}

uint16_t GHOST_WindowAndroid::getDPIHint()
{
  /* Android densities are tuned for touch input at arm's length, scale down so the UI keeps
   * Blender's density
   * */
  const int density_dpi = GameActivity_getDensityDpi(system_->getApp()->activity);
  if (density_dpi <= 0) {
    return 96;
  }
  return uint16_t(std::max(96, density_dpi * 6 / 7));
}

GHOST_TSuccess GHOST_WindowAndroid::setWindowCursorGrab(GHOST_TGrabCursorMode /*mode*/)
{
  /* TODO: Pointer capture (`View.requestPointerCapture`) */
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_WindowAndroid::setWindowCursorShape(GHOST_TStandardCursor /*shape*/)
{
  /* TODO: Map to `PointerIcon` stylus hover. */
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_WindowAndroid::hasCursorShape(GHOST_TStandardCursor /*shape*/)
{
  return GHOST_kFailure;
}

GHOST_TSuccess GHOST_WindowAndroid::setWindowCustomCursorShape(const uint8_t * /*bitmap*/,
                                                               const uint8_t * /*mask*/,
                                                               const int /*size*/[2],
                                                               const int /*hot_spot*/[2],
                                                               bool /*can_invert_color*/)
{
  return GHOST_kFailure;
}

GHOST_TSuccess GHOST_WindowAndroid::setWindowCursorVisibility(bool /*visible*/)
{
  return GHOST_kSuccess;
}

void GHOST_WindowAndroid::setTitle(const char *title)
{
  title_ = title ? title : "";
}

std::string GHOST_WindowAndroid::getTitle() const
{
  return title_;
}

GHOST_TSuccess GHOST_WindowAndroid::setClientWidth(uint32_t /*width*/)
{
  /* The size is dictated by the activity. */
  return GHOST_kFailure;
}

GHOST_TSuccess GHOST_WindowAndroid::setClientHeight(uint32_t /*height*/)
{
  return GHOST_kFailure;
}

GHOST_TSuccess GHOST_WindowAndroid::setClientSize(uint32_t /*width*/, uint32_t /*height*/)
{
  return GHOST_kFailure;
}

void GHOST_WindowAndroid::screenToClient(int32_t inX,
                                         int32_t inY,
                                         int32_t &outX,
                                         int32_t &outY) const
{
  /* The activity window always covers the whole screen space known to Blender. */
  outX = inX;
  outY = inY;
}

void GHOST_WindowAndroid::clientToScreen(int32_t inX,
                                         int32_t inY,
                                         int32_t &outX,
                                         int32_t &outY) const
{
  outX = inX;
  outY = inY;
}

GHOST_TSuccess GHOST_WindowAndroid::setState(GHOST_TWindowState /*state*/)
{
  return GHOST_kSuccess;
}

GHOST_TWindowState GHOST_WindowAndroid::getState() const
{
  /* Without a native window (app in the background) nothing can be presented. */
  return native_window_ ? GHOST_kWindowStateNormal : GHOST_kWindowStateMinimized;
}
