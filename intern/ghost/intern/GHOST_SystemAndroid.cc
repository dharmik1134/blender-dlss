/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 */

#include "GHOST_SystemAndroid.hh"
#include "GHOST_Android.hh"
#include "GHOST_Event.hh"
#include "GHOST_TimerManager.hh"
#include "GHOST_WindowAndroid.hh"
#include "GHOST_WindowManager.hh"

#ifdef WITH_VULKAN_BACKEND
#  include "GHOST_ContextVK.hh"
#endif

#include "CLG_log.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <stdexcept>
#include <string>

#include <android/looper.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>

static CLG_LogRef LOG = {"ghost.android"};

/** Set by the Android creator entry point before the system is created. */
static android_app *g_android_app = nullptr;

void GHOST_AndroidSetApp(android_app *app)
{
  g_android_app = app;
}

GHOST_SystemAndroid::GHOST_SystemAndroid() : GHOST_System(), app_(g_android_app)
{
  if (app_ == nullptr) {
    throw std::runtime_error("GHOST_AndroidSetApp() was not called");
  }

  app_->userData = this;
  app_->onAppCmd = handleAppCmd;

  android_app_set_motion_event_filter(app_, nullptr);
  android_app_set_key_event_filter(app_, GHOST_InputAndroid::keyEventFilter);
  GHOST_InputAndroid::enableAxes();

  density_dpi_ = GameActivity_getDensityDpi(app_->activity);
}

GHOST_SystemAndroid::~GHOST_SystemAndroid()
{
  app_->onAppCmd = nullptr;
  app_->userData = nullptr;
}

GHOST_TSuccess GHOST_SystemAndroid::init()
{
  return GHOST_System::init();
}

GHOST_IWindow *GHOST_SystemAndroid::createWindow(const char *title,
                                                 int32_t /*left*/,
                                                 int32_t /*top*/,
                                                 uint32_t width,
                                                 uint32_t height,
                                                 GHOST_TWindowState state,
                                                 GHOST_GPUSettings gpu_settings,
                                                 const bool exclusive,
                                                 const bool /*is_dialog*/,
                                                 const GHOST_IWindow * /*parent_window*/)
{
  const GHOST_ContextParams context_params = GHOST_CONTEXT_PARAMS_FROM_GPU_SETTINGS(gpu_settings);

  ANativeWindow *native_window = nullptr;
  if (main_window_ == nullptr) {
    /* The native window is created asynchronously after the activity started, wait for it as
     * Blender needs a drawable window to initialize the GPU backend. */
    while (app_->window == nullptr && !app_->destroyRequested) {
      pollLooper(-1);
    }
    native_window = app_->window;
    if (native_window == nullptr) {
      return nullptr;
    }
  }
  else {
    /* TODO: Android only has a single native window per activity, secondary windows are kept
     * without one (like minimized windows) until a multi-window strategy is decided. */
    CLOG_WARN(&LOG, "Secondary window \"%s\" has no native window to present to", title);
  }

  GHOST_WindowAndroid *window = new GHOST_WindowAndroid(this,
                                                        title,
                                                        width,
                                                        height,
                                                        state,
                                                        gpu_settings.context_type,
                                                        context_params,
                                                        gpu_settings.preferred_device,
                                                        native_window,
                                                        exclusive);

  if (!window->getValid()) {
    delete window;
    return nullptr;
  }

  if (native_window) {
    main_window_ = window;
  }
  window_manager_->addWindow(window);
  window_manager_->setActiveWindow(window);
  pushEvent(std::make_unique<GHOST_Event>(getMilliSeconds(), GHOST_kEventWindowSize, window));
  return window;
}

GHOST_TSuccess GHOST_SystemAndroid::disposeWindow(GHOST_IWindow *window)
{
  if (window == main_window_) {
    main_window_ = nullptr;
  }
  std::erase(dirty_windows_, static_cast<GHOST_WindowAndroid *>(window));
  return GHOST_System::disposeWindow(window);
}

GHOST_IContext *GHOST_SystemAndroid::createOffscreenContext(GHOST_GPUSettings gpu_settings)
{
  const GHOST_ContextParams context_params_offscreen =
      GHOST_CONTEXT_PARAMS_FROM_GPU_SETTINGS_OFFSCREEN(gpu_settings);

  switch (gpu_settings.context_type) {
#ifdef WITH_VULKAN_BACKEND
    case GHOST_kDrawingContextTypeVulkan: {
      GHOST_Context *context = new GHOST_ContextVK(
          context_params_offscreen, nullptr, 1, 1, gpu_settings.preferred_device);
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

GHOST_TSuccess GHOST_SystemAndroid::disposeContext(GHOST_IContext *context)
{
  delete context;
  return GHOST_kSuccess;
}

void GHOST_SystemAndroid::addDirtyWindow(GHOST_WindowAndroid *window)
{
  GHOST_ASSERT((window != nullptr), "addDirtyWindow() nullptr ptr trapped (window)");
  dirty_windows_.push_back(window);
}

void GHOST_SystemAndroid::handleAppCmd(android_app *app, int32_t cmd)
{
  GHOST_SystemAndroid *system = static_cast<GHOST_SystemAndroid *>(app->userData);
  if (system) {
    system->processAppCmd(cmd);
  }
}

void GHOST_SystemAndroid::processAppCmd(int32_t cmd)
{
  GHOST_WindowAndroid *window = main_window_;
  const uint64_t event_ms = getMilliSeconds();

  switch (cmd) {
    case APP_CMD_INIT_WINDOW:
      CLOG_DEBUG(&LOG, "INIT_WINDOW");
      /* The first window picks the native window up on creation. */
      if (window) {
        window->setNativeWindow(app_->window);
        pushEvent(std::make_unique<GHOST_Event>(event_ms, GHOST_kEventWindowSize, window));
      }
      break;

    case APP_CMD_TERM_WINDOW:
      CLOG_DEBUG(&LOG, "TERM_WINDOW");
      /* Android reclaims the native window once this command returns: the surface and
       * swapchain must be released synchronously, here. */
      if (window) {
        window->setNativeWindow(nullptr);
      }
      break;

    case APP_CMD_WINDOW_RESIZED:
    case APP_CMD_CONTENT_RECT_CHANGED:
    case APP_CMD_WINDOW_INSETS_CHANGED:
      if (window) {
        window->updateGeometry();
        pushEvent(std::make_unique<GHOST_Event>(event_ms, GHOST_kEventWindowSize, window));
      }
      break;

    case APP_CMD_WINDOW_REDRAW_NEEDED:
      if (window) {
        window->invalidate();
      }
      break;

    case APP_CMD_CONFIG_CHANGED: {
      if (window == nullptr) {
        break;
      }
      window->updateGeometry();
      pushEvent(std::make_unique<GHOST_Event>(event_ms, GHOST_kEventWindowSize, window));
      const int32_t density_dpi = GameActivity_getDensityDpi(app_->activity);
      if (density_dpi != density_dpi_) {
        density_dpi_ = density_dpi;
        pushEvent(
            std::make_unique<GHOST_Event>(event_ms, GHOST_kEventWindowDPIHintChanged, window));
      }
      break;
    }

    case APP_CMD_GAINED_FOCUS:
      if (window) {
        pushEvent(std::make_unique<GHOST_Event>(event_ms, GHOST_kEventWindowActivate, window));
      }
      break;

    case APP_CMD_LOST_FOCUS:
      if (window) {
        pushEvent(std::make_unique<GHOST_Event>(event_ms, GHOST_kEventWindowDeactivate, window));
      }
      break;

    case APP_CMD_STOP:
      /* TODO: The process may be killed by Android at any point after this, trigger an
       * auto-save once the WM side for it is decided. */
      CLOG_DEBUG(&LOG, "STOP");
      break;

    case APP_CMD_LOW_MEMORY:
      CLOG_WARN(&LOG, "Low memory warning");
      break;

    case APP_CMD_DESTROY:
      CLOG_DEBUG(&LOG, "DESTROY");
      pushEvent(std::make_unique<GHOST_Event>(event_ms, GHOST_kEventQuitRequest, window));
      break;

    default:
      break;
  }
}

bool GHOST_SystemAndroid::pollLooper(int timeout_ms)
{
  bool any_processed = false;
  for (;;) {
    int events = 0;
    android_poll_source *source = nullptr;
    const int ident = ALooper_pollOnce(
        timeout_ms, nullptr, &events, reinterpret_cast<void **>(&source));
    if (ident == ALOOPER_POLL_CALLBACK) {
      timeout_ms = 0;
      continue;
    }
    if (ident < 0) {
      break;
    }
    if (source) {
      source->process(app_, source);
    }
    any_processed = true;
    /* Only wait for the first event, drain the remaining ones. */
    timeout_ms = 0;
  }
  return any_processed;
}

bool GHOST_SystemAndroid::processInput()
{
  android_input_buffer *input_buffer = android_app_swap_input_buffers(app_);
  if (input_buffer == nullptr) {
    return false;
  }

  bool any_processed = false;
  GHOST_WindowAndroid *window = main_window_;
  if (input_buffer->motionEventsCount) {
    if (window) {
      for (uint64_t i = 0; i < input_buffer->motionEventsCount; i++) {
        input_.processMotionEvent(*this, window, input_buffer->motionEvents[i]);
      }
      any_processed = true;
    }
    android_app_clear_motion_events(input_buffer);
  }
  if (input_buffer->keyEventsCount) {
    if (window) {
      for (uint64_t i = 0; i < input_buffer->keyEventsCount; i++) {
        input_.processKeyEvent(*this, window, input_buffer->keyEvents[i]);
      }
      any_processed = true;
    }
    android_app_clear_key_events(input_buffer);
  }
  return any_processed;
}

bool GHOST_SystemAndroid::generateWindowExposeEvents()
{
  bool any_processed = false;
  for (GHOST_WindowAndroid *window : dirty_windows_) {
    pushEvent(std::make_unique<GHOST_Event>(getMilliSeconds(), GHOST_kEventWindowUpdate, window));
    window->validate();
    any_processed = true;
  }
  dirty_windows_.clear();
  return any_processed;
}

bool GHOST_SystemAndroid::processEvents(bool waitForEvent)
{
  bool any_processed = false;

  do {
    GHOST_TimerManager *timer_mgr = getTimerManager();

    int timeout_ms = 0;
    if (waitForEvent && dirty_windows_.empty()) {
      const uint64_t next = timer_mgr->nextFireTime();
      if (next == GHOST_kFireTimeNever) {
        timeout_ms = -1;
      }
      else {
        const int64_t max_sleep = int64_t(next) - int64_t(getMilliSeconds());
        timeout_ms = int(std::max(int64_t(0), max_sleep));
      }
    }

    if (pollLooper(timeout_ms)) {
      any_processed = true;
    }

    if (timer_mgr->fireTimers(getMilliSeconds())) {
      any_processed = true;
    }

    if (processInput()) {
      any_processed = true;
    }

    if (generateWindowExposeEvents()) {
      any_processed = true;
    }
  } while (waitForEvent && !any_processed);

  return any_processed;
}

void GHOST_SystemAndroid::setCursorState(int32_t x, int32_t y)
{
  cursor_x_ = x;
  cursor_y_ = y;
}

void GHOST_SystemAndroid::setButtonState(GHOST_TButton button, bool down)
{
  buttons_.set(button, down);
}

void GHOST_SystemAndroid::setModifierState(const GHOST_ModifierKeys &keys)
{
  modifier_keys_ = keys;
}

GHOST_TSuccess GHOST_SystemAndroid::getModifierKeys(GHOST_ModifierKeys &keys) const
{
  keys = modifier_keys_;
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_SystemAndroid::getButtons(GHOST_Buttons &buttons) const
{
  buttons = buttons_;
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_SystemAndroid::getCursorPosition(int32_t &x, int32_t &y) const
{
  x = cursor_x_;
  y = cursor_y_;
  return GHOST_kSuccess;
}

GHOST_TSuccess GHOST_SystemAndroid::setCursorPosition(int32_t /*x*/, int32_t /*y*/)
{
  /* Android doesn't allow warping the pointer. */
  return GHOST_kFailure;
}

GHOST_TCapabilityFlag GHOST_SystemAndroid::getCapabilities() const
{
  return GHOST_TCapabilityFlag(
      GHOST_CAPABILITY_FLAG_ALL &
      /* NOTE: order the following flags as they they're declared in the source. */
      ~(
          /* Android doesn't allow warping the pointer. */
          GHOST_kCapabilityCursorWarp |
          /* The activity window position is managed by Android. */
          GHOST_kCapabilityWindowPosition |
          /* No primary selection clipboard on Android. */
          GHOST_kCapabilityClipboardPrimary |
          /* Not yet implemented. */
          GHOST_kCapabilityClipboardImage |
          /* No access to other apps' pixels. */
          GHOST_kCapabilityDesktopSample |
#ifndef WITH_INPUT_IME
          /* Built without IME support (on-screen keyboard). */
          GHOST_kCapabilityInputIME |
#endif
          /* No window decorations. */
          GHOST_kCapabilityWindowDecorationStyles |
          /* No Hyper modifier key. */
          GHOST_kCapabilityKeyboardHyperKey |
          /* Not yet implemented (PointerIcon). */
          GHOST_kCapabilityCursorRGBA | GHOST_kCapabilityCursorGenerator |
          /* A single display is used. */
          GHOST_kCapabilityMultiMonitorPlacement |
          /* No window path meta-data. */
          GHOST_kCapabilityWindowPath));
}

char *GHOST_SystemAndroid::getClipboard(bool /*selection*/) const
{
  /* TODO: Use Android's `ClipboardManager` through JNI, for now only copy & paste within Blender
   * is supported. */
  return clipboard_.empty() ? nullptr : strdup(clipboard_.c_str());
}

void GHOST_SystemAndroid::putClipboard(const char *buffer, bool selection) const
{
  if (selection) {
    return;
  }
  clipboard_ = buffer ? buffer : "";
}

uint64_t GHOST_SystemAndroid::getMilliSeconds() const
{
  /* Same clock as Android input event times (`SystemClock.uptimeMillis`). */
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000);
}

uint8_t GHOST_SystemAndroid::getNumDisplays() const
{
  return 1;
}

void GHOST_SystemAndroid::getAllDisplayDimensions(uint32_t &width, uint32_t &height) const
{
  getMainDisplayDimensions(width, height);
}

void GHOST_SystemAndroid::getMainDisplayDimensions(uint32_t &width, uint32_t &height) const
{
  if (main_window_ == nullptr) {
    return;
  }
  GHOST_Rect bounds;
  main_window_->getClientBounds(bounds);
  width = uint32_t(bounds.getWidth());
  height = uint32_t(bounds.getHeight());
}
