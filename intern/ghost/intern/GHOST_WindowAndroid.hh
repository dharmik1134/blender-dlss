/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 * Declaration of GHOST_WindowAndroid class.
 *
 * Android only provides a single native window per activity, owned by the system and possibly
 * destroyed at any time (e.g. when the app goes to the background). The main GHOST window
 * presents to it while it exists. Additional GHOST windows have no native window and behave like
 * minimized windows.
 *
 * based on #GHOST_WindowSDL: same Vulkan context creation through #GHOST_ContextVK, with the
 * `SDL_Window` replaced by the activity's `ANativeWindow` which is attached and released by the
 * lifecycle commands handled in #GHOST_SystemAndroid.
 */

#pragma once

#include "GHOST_Window.hh"

#include <string>

struct ANativeWindow;
class GHOST_SystemAndroid;

class GHOST_WindowAndroid : public GHOST_Window {
 public:
  GHOST_WindowAndroid(GHOST_SystemAndroid *system,
                      const char *title,
                      uint32_t width,
                      uint32_t height,
                      GHOST_TWindowState state,
                      GHOST_TDrawingContextType type,
                      const GHOST_ContextParams &context_params,
                      const GHOST_GPUDevice &preferred_device,
                      ANativeWindow *native_window,
                      const bool exclusive = false);

  ~GHOST_WindowAndroid() override;

  /* Android specific. */

  /**
   * Attach or release (nullptr) the native window, must be done synchronously while handling the
   * native app glue `APP_CMD_INIT_WINDOW` / `APP_CMD_TERM_WINDOW` commands.
   */
  void setNativeWindow(ANativeWindow *native_window);
  ANativeWindow *getNativeWindow() const
  {
    return native_window_;
  }

  /** Query the native window size and insets again, after a resize or configuration change. */
  void updateGeometry();

  void validate()
  {
    invalid_window_ = false;
  }

  GHOST_TSuccess invalidate() override;

  bool getValid() const override;

  void getWindowBounds(GHOST_Rect &bounds) const override;
  void getClientBounds(GHOST_Rect &bounds) const override;
  void getSafeArea(GHOST_Rect &bounds) const override;

  uint16_t getDPIHint() override;

 protected:
  GHOST_Context *newDrawingContext(GHOST_TDrawingContextType type) override;

  GHOST_TSuccess setWindowCursorGrab(GHOST_TGrabCursorMode mode) override;

  GHOST_TSuccess setWindowCursorShape(GHOST_TStandardCursor shape) override;
  GHOST_TSuccess hasCursorShape(GHOST_TStandardCursor shape) override;

  GHOST_TSuccess setWindowCustomCursorShape(const uint8_t *bitmap,
                                            const uint8_t *mask,
                                            const int size[2],
                                            const int hot_spot[2],
                                            bool can_invert_color) override;

  GHOST_TSuccess setWindowCursorVisibility(bool visible) override;

  void setTitle(const char *title) override;

  std::string getTitle() const override;

  GHOST_TSuccess setClientWidth(uint32_t width) override;

  GHOST_TSuccess setClientHeight(uint32_t height) override;

  GHOST_TSuccess setClientSize(uint32_t width, uint32_t height) override;

  void screenToClient(int32_t inX, int32_t inY, int32_t &outX, int32_t &outY) const override;

  void clientToScreen(int32_t inX, int32_t inY, int32_t &outX, int32_t &outY) const override;

  GHOST_TSuccess setState(GHOST_TWindowState state) override;

  GHOST_TWindowState getState() const override;

  GHOST_TSuccess setOrder(GHOST_TWindowOrder /*order*/) override
  {
    return GHOST_kSuccess;
  }

 private:
  GHOST_SystemAndroid *system_;
  ANativeWindow *native_window_;
  GHOST_GPUDevice preferred_device_;
  std::string title_;
  bool valid_setup_ = false;
  bool invalid_window_ = false;

  /** Last known size, kept while the native window is released. */
  int32_t width_;
  int32_t height_;
  /** Safe area insets in pixels (left, top, right, bottom). */
  int32_t insets_[4] = {0, 0, 0, 0};
};
