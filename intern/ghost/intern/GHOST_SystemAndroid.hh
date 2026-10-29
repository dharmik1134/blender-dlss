/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 * Declaration of GHOST_SystemAndroid class.
 *
 * Native Android backend based on the GameActivity and its native app glue: Android
 * lifecycle commands and input are queued by the Java UI thread and drained on Blender's main
 * thread (the native app glue thread running `android_main()`) by #processEvents.
 *
 * based on #GHOST_SystemSDL (the previous Android backend, used with
 * `WITH_GHOST_SDL`): same event loop structure, timer handling and capability flags, with the
 * SDL event queue replaced by the native app glue's looper and input buffers.
 */

#pragma once

#include "../GHOST_Types.hh"
#include "GHOST_Buttons.hh"
#include "GHOST_InputAndroid.hh"
#include "GHOST_ModifierKeys.hh"
#include "GHOST_System.hh"

#include <string>
#include <vector>

struct android_app;
class GHOST_WindowAndroid;

class GHOST_SystemAndroid : public GHOST_System {
 public:
  GHOST_SystemAndroid();
  ~GHOST_SystemAndroid() override;

  bool processEvents(bool waitForEvent) override;

  bool setConsoleWindowState(GHOST_TConsoleWindowState /*action*/) override
  {
    return false;
  }

  GHOST_TSuccess getModifierKeys(GHOST_ModifierKeys &keys) const override;

  GHOST_TSuccess getButtons(GHOST_Buttons &buttons) const override;

  GHOST_TCapabilityFlag getCapabilities() const override;

  char *getClipboard(bool selection) const override;

  void putClipboard(const char *buffer, bool selection) const override;

  uint64_t getMilliSeconds() const override;

  uint8_t getNumDisplays() const override;

  GHOST_TSuccess getCursorPosition(int32_t &x, int32_t &y) const override;

  GHOST_TSuccess setCursorPosition(int32_t x, int32_t y) override;

  void getAllDisplayDimensions(uint32_t &width, uint32_t &height) const override;

  void getMainDisplayDimensions(uint32_t &width, uint32_t &height) const override;

  GHOST_IContext *createOffscreenContext(GHOST_GPUSettings gpu_settings) override;

  GHOST_TSuccess disposeContext(GHOST_IContext *context) override;

  GHOST_TSuccess disposeWindow(GHOST_IWindow *window) override;

  /* Android specific. */

  android_app *getApp() const
  {
    return app_;
  }

  /** The window presenting to the activity's native window, nullptr before it is created. */
  GHOST_WindowAndroid *getMainWindow() const
  {
    return main_window_;
  }

  void addDirtyWindow(GHOST_WindowAndroid *window);

  /** Called by #GHOST_InputAndroid to keep the state queried by #getCursorPosition, etc. */
  void setCursorState(int32_t x, int32_t y);
  void setButtonState(GHOST_TButton button, bool down);
  void setModifierState(const GHOST_ModifierKeys &keys);

 private:
  GHOST_TSuccess init() override;

  GHOST_IWindow *createWindow(const char *title,
                              int32_t left,
                              int32_t top,
                              uint32_t width,
                              uint32_t height,
                              GHOST_TWindowState state,
                              GHOST_GPUSettings gpu_settings,
                              const bool exclusive = false,
                              const bool is_dialog = false,
                              const GHOST_IWindow *parent_window = nullptr) override;

  /**
   * Dispatch pending looper sources (lifecycle commands), waiting up to \a timeout_ms
   * (-1 waits indefinitely).
   * \return true when any source was processed.
   */
  bool pollLooper(int timeout_ms);

  static void handleAppCmd(android_app *app, int32_t cmd);
  void processAppCmd(int32_t cmd);

  /** Translate the queued motion and key events, \return true when any were processed. */
  bool processInput();

  bool generateWindowExposeEvents();

  android_app *app_;
  GHOST_WindowAndroid *main_window_ = nullptr;
  GHOST_InputAndroid input_;

  /** Density of the current configuration, to detect DPI changes. */
  int32_t density_dpi_ = 0;

  int32_t cursor_x_ = 0;
  int32_t cursor_y_ = 0;
  GHOST_Buttons buttons_;
  GHOST_ModifierKeys modifier_keys_;

  /** In-process clipboard, until Android's `ClipboardManager` is used. */
  mutable std::string clipboard_;

  /** The vector of windows that need to be updated. */
  std::vector<GHOST_WindowAndroid *> dirty_windows_;
};
