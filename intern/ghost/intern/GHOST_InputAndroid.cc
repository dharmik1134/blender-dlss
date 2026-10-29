/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 */

#include "GHOST_InputAndroid.hh"
#include "GHOST_EventButton.hh"
#include "GHOST_EventCursor.hh"
#include "GHOST_EventKey.hh"
#include "GHOST_EventTrackpad.hh"
#include "GHOST_EventWheel.hh"
#include "GHOST_SystemAndroid.hh"
#include "GHOST_WindowAndroid.hh"

#include <algorithm>
#include <cmath>
#include <memory>

#include <android/input.h>
#include <android/keycodes.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>

void GHOST_InputAndroid::enableAxes()
{
  /* Only the X and Y axes are reported by default, see `GameActivityEvents.h`.
   * `AXIS_RZ` carries the stylus barrel rotation (twist) on Wacom pens, it reads as 0.0
   * on pens without it. */
  for (const int32_t axis : {AMOTION_EVENT_AXIS_PRESSURE,
                             AMOTION_EVENT_AXIS_TILT,
                             AMOTION_EVENT_AXIS_ORIENTATION,
                             AMOTION_EVENT_AXIS_RZ,
                             AMOTION_EVENT_AXIS_DISTANCE,
                             AMOTION_EVENT_AXIS_VSCROLL,
                             AMOTION_EVENT_AXIS_HSCROLL})
  {
    GameActivityPointerAxes_enableAxis(axis);
  }
}

bool GHOST_InputAndroid::keyEventFilter(const GameActivityKeyEvent *event)
{
  switch (event->keyCode) {
    case AKEYCODE_VOLUME_UP:
    case AKEYCODE_VOLUME_DOWN:
    case AKEYCODE_VOLUME_MUTE:
    case AKEYCODE_POWER:
    case AKEYCODE_CAMERA:
    case AKEYCODE_MEDIA_PLAY_PAUSE:
    case AKEYCODE_MEDIA_NEXT:
    case AKEYCODE_MEDIA_PREVIOUS:
      return false;
    default:
      return true;
  }
}

static GHOST_ModifierKeys modifier_keys_from_meta_state(const int32_t meta_state)
{
  GHOST_ModifierKeys keys;
  keys.set(GHOST_kModifierKeyLeftShift, (meta_state & AMETA_SHIFT_LEFT_ON) != 0);
  keys.set(GHOST_kModifierKeyRightShift, (meta_state & AMETA_SHIFT_RIGHT_ON) != 0);
  keys.set(GHOST_kModifierKeyLeftControl, (meta_state & AMETA_CTRL_LEFT_ON) != 0);
  keys.set(GHOST_kModifierKeyRightControl, (meta_state & AMETA_CTRL_RIGHT_ON) != 0);
  keys.set(GHOST_kModifierKeyLeftAlt, (meta_state & AMETA_ALT_LEFT_ON) != 0);
  keys.set(GHOST_kModifierKeyRightAlt, (meta_state & AMETA_ALT_RIGHT_ON) != 0);
  keys.set(GHOST_kModifierKeyLeftOS, (meta_state & AMETA_META_LEFT_ON) != 0);
  keys.set(GHOST_kModifierKeyRightOS, (meta_state & AMETA_META_RIGHT_ON) != 0);
  return keys;
}

/**
 * Convert Android's polar stylus tilt to Blender's per-axis tilt.
 *
 * Android reports the angle from the screen normal (`AXIS_TILT`, 0..PI/2) and the direction the
 * stylus points to (`AXIS_ORIENTATION`, -PI..PI, 0 being up and PI/2 right). Blender expects
 * `-1.0 (left)..1.0 (right)` and `-1.0 (away from user)..1.0 (toward user)`.
 */
static void tilt_from_polar(const float tilt, const float orientation, float &r_x, float &r_y)
{
  const float magnitude = std::sin(std::clamp(tilt, 0.0f, float(M_PI_2)));
  r_x = std::clamp(magnitude * std::sin(orientation), -1.0f, 1.0f);
  r_y = std::clamp(-magnitude * std::cos(orientation), -1.0f, 1.0f);
}

/** Convert Android's stylus barrel rotation (`AXIS_RZ`, -PI..PI) to Blender's -1.0..1.0 range. */
static float twist_from_android(const float rz)
{
  return std::clamp(rz / float(M_PI), -1.0f, 1.0f);
}

static GHOST_TButton stylus_button_from_android(const int32_t button)
{
  /* Same mapping as the SDL backend, `SDLSurface` forwards Android's stylus buttons as SDL
   * pen buttons 1 (primary), 2 (secondary) and 3 (tertiary),
   * see #GHOST_SystemSDL::processPenEvent. */
  switch (button) {
    case AMOTION_EVENT_BUTTON_STYLUS_PRIMARY:
      return GHOST_kButtonMaskRight;
    case AMOTION_EVENT_BUTTON_STYLUS_SECONDARY:
      return GHOST_kButtonMaskMiddle;
    case AMOTION_EVENT_BUTTON_TERTIARY:
      return GHOST_kButtonMaskButton4;
    default:
      return GHOST_kButtonMaskNone;
  }
}

static GHOST_TButton mouse_button_from_android(const int32_t button)
{
  switch (button) {
    case AMOTION_EVENT_BUTTON_PRIMARY:
      return GHOST_kButtonMaskLeft;
    case AMOTION_EVENT_BUTTON_SECONDARY:
      return GHOST_kButtonMaskRight;
    case AMOTION_EVENT_BUTTON_TERTIARY:
      return GHOST_kButtonMaskMiddle;
    case AMOTION_EVENT_BUTTON_BACK:
      return GHOST_kButtonMaskButton4;
    case AMOTION_EVENT_BUTTON_FORWARD:
      return GHOST_kButtonMaskButton5;
    default:
      return GHOST_kButtonMaskNone;
  }
}

static void push_cursor(GHOST_SystemAndroid &system,
                        GHOST_WindowAndroid *window,
                        const float x,
                        const float y,
                        const GHOST_TabletData &tablet)
{
  const int32_t xi = int32_t(x);
  const int32_t yi = int32_t(y);
  system.setCursorState(xi, yi);
  system.pushEvent(std::make_unique<GHOST_EventCursor>(
      system.getMilliSeconds(), GHOST_kEventCursorMove, window, xi, yi, tablet));
}

static void push_button(GHOST_SystemAndroid &system,
                        GHOST_WindowAndroid *window,
                        const GHOST_TButton button,
                        const bool down,
                        const GHOST_TabletData &tablet)
{
  system.setButtonState(button, down);
  system.pushEvent(
      std::make_unique<GHOST_EventButton>(system.getMilliSeconds(),
                                          down ? GHOST_kEventButtonDown : GHOST_kEventButtonUp,
                                          window,
                                          button,
                                          tablet));
}

static void push_trackpad(GHOST_SystemAndroid &system,
                          GHOST_WindowAndroid *window,
                          const GHOST_TTrackpadEventSubTypes subtype,
                          const float center[2],
                          const int32_t delta_x,
                          const int32_t delta_y)
{
  /* Touch content follows the fingers, like natural scrolling. */
  system.pushEvent(std::make_unique<GHOST_EventTrackpad>(system.getMilliSeconds(),
                                                         window,
                                                         subtype,
                                                         int32_t(center[0]),
                                                         int32_t(center[1]),
                                                         delta_x,
                                                         delta_y,
                                                         true));
}

void GHOST_InputAndroid::processMotionEvent(GHOST_SystemAndroid &system,
                                            GHOST_WindowAndroid *window,
                                            const GameActivityMotionEvent &event)
{
  if (event.pointerCount == 0) {
    return;
  }
  system.setModifierState(modifier_keys_from_meta_state(event.metaState));

  const int32_t pointer_index = (event.action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
  const int32_t tool_type =
      event.pointers[std::min(uint32_t(pointer_index), event.pointerCount - 1)].toolType;

  switch (tool_type) {
    case AMOTION_EVENT_TOOL_TYPE_STYLUS:
    case AMOTION_EVENT_TOOL_TYPE_ERASER:
      processStylusEvent(system, window, event);
      break;
    case AMOTION_EVENT_TOOL_TYPE_MOUSE:
      processMouseEvent(system, window, event);
      break;
    default:
      processTouchEvent(system, window, event);
      break;
  }
}

void GHOST_InputAndroid::processStylusEvent(GHOST_SystemAndroid &system,
                                            GHOST_WindowAndroid *window,
                                            const GameActivityMotionEvent &event)
{
  const int32_t action = event.action & AMOTION_EVENT_ACTION_MASK;
  const GameActivityPointerAxes &pointer = event.pointers[0];

  stylus_.Active = (pointer.toolType == AMOTION_EVENT_TOOL_TYPE_ERASER) ? GHOST_kTabletModeEraser :
                                                                          GHOST_kTabletModeStylus;
  stylus_last_ms_ = system.getMilliSeconds();

  /* Batched intermediate samples since the previous event, needed for smooth strokes at the
   * digitizer's report rate (higher than the display refresh rate). */
  const bool is_contact = (action == AMOTION_EVENT_ACTION_MOVE);
  const bool is_hover = (action == AMOTION_EVENT_ACTION_HOVER_MOVE);
  if (is_contact || is_hover) {
    for (int h = 0; h < event.historySize; h++) {
      GHOST_TabletData tablet = stylus_;
      tablet.Pressure = is_contact ?
                            std::clamp(GameActivityMotionEvent_getHistoricalPressure(&event, 0, h),
                                       0.0f,
                                       1.0f) :
                            0.0f;
      tilt_from_polar(
          GameActivityMotionEvent_getHistoricalAxisValue(&event, AMOTION_EVENT_AXIS_TILT, 0, h),
          GameActivityMotionEvent_getHistoricalOrientation(&event, 0, h),
          tablet.Xtilt,
          tablet.Ytilt);
      tablet.Twist = twist_from_android(
          GameActivityMotionEvent_getHistoricalAxisValue(&event, AMOTION_EVENT_AXIS_RZ, 0, h));
      push_cursor(system,
                  window,
                  GameActivityMotionEvent_getHistoricalX(&event, 0, h),
                  GameActivityMotionEvent_getHistoricalY(&event, 0, h),
                  tablet);
    }
  }

  stylus_.Pressure = std::clamp(GameActivityPointerAxes_getPressure(&pointer), 0.0f, 1.0f);
  tilt_from_polar(GameActivityPointerAxes_getAxisValue(&pointer, AMOTION_EVENT_AXIS_TILT),
                  GameActivityPointerAxes_getOrientation(&pointer),
                  stylus_.Xtilt,
                  stylus_.Ytilt);
  stylus_.Twist = twist_from_android(
      GameActivityPointerAxes_getAxisValue(&pointer, AMOTION_EVENT_AXIS_RZ));
  const float x = GameActivityPointerAxes_getX(&pointer);
  const float y = GameActivityPointerAxes_getY(&pointer);

  /* The barrel buttons are taken from the button state of every event, like the SDL backend
   * does, as `ACTION_BUTTON_PRESS`/`RELEASE` aren't reliably delivered for the stylus. */
  if (event.buttonState != stylus_buttons_) {
    for (const int32_t android_button : {AMOTION_EVENT_BUTTON_STYLUS_PRIMARY,
                                         AMOTION_EVENT_BUTTON_STYLUS_SECONDARY,
                                         AMOTION_EVENT_BUTTON_TERTIARY})
    {
      const bool was_down = (stylus_buttons_ & android_button) != 0;
      const bool is_down = (event.buttonState & android_button) != 0;
      if (was_down == is_down) {
        continue;
      }
      /* Update the cursor before the button event, which has no coordinates of its own. */
      push_cursor(system, window, x, y, stylus_);
      push_button(system, window, stylus_button_from_android(android_button), is_down, stylus_);
    }
    stylus_buttons_ = event.buttonState;
  }

  switch (action) {
    case AMOTION_EVENT_ACTION_HOVER_ENTER:
    case AMOTION_EVENT_ACTION_HOVER_MOVE: {
      GHOST_TabletData tablet = stylus_;
      tablet.Pressure = 0.0f;
      push_cursor(system, window, x, y, tablet);
      break;
    }
    case AMOTION_EVENT_ACTION_HOVER_EXIT: {
      /* Also sent right before the tip touches the screen, which sets the tool again. */
      GHOST_TabletData tablet = stylus_;
      tablet.Pressure = 0.0f;
      push_cursor(system, window, x, y, tablet);
      stylus_ = GHOST_TABLET_DATA_NONE;
      break;
    }
    case AMOTION_EVENT_ACTION_DOWN:
      /* Update the cursor before the button event, which has no coordinates of its own. */
      push_cursor(system, window, x, y, stylus_);
      push_button(system, window, GHOST_kButtonMaskLeft, true, stylus_);
      break;
    case AMOTION_EVENT_ACTION_MOVE:
      push_cursor(system, window, x, y, stylus_);
      break;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_CANCEL:
      stylus_.Pressure = 0.0f;
      push_cursor(system, window, x, y, stylus_);
      push_button(system, window, GHOST_kButtonMaskLeft, false, stylus_);
      break;
    default:
      /* `BUTTON_PRESS`/`RELEASE`: handled with the button state above. */
      break;
  }
}

void GHOST_InputAndroid::processMouseEvent(GHOST_SystemAndroid &system,
                                           GHOST_WindowAndroid *window,
                                           const GameActivityMotionEvent &event)
{
  const int32_t action = event.action & AMOTION_EVENT_ACTION_MASK;
  const GameActivityPointerAxes &pointer = event.pointers[0];
  const float x = GameActivityPointerAxes_getX(&pointer);
  const float y = GameActivityPointerAxes_getY(&pointer);

  switch (action) {
    case AMOTION_EVENT_ACTION_HOVER_ENTER:
    case AMOTION_EVENT_ACTION_HOVER_MOVE:
    case AMOTION_EVENT_ACTION_MOVE:
      push_cursor(system, window, x, y, GHOST_TABLET_DATA_NONE);
      break;
    /* Buttons are handled with the explicit button actions, `DOWN`/`UP` duplicate them. */
    case AMOTION_EVENT_ACTION_BUTTON_PRESS:
    case AMOTION_EVENT_ACTION_BUTTON_RELEASE: {
      const GHOST_TButton button = mouse_button_from_android(event.actionButton);
      if (button != GHOST_kButtonMaskNone) {
        push_cursor(system, window, x, y, GHOST_TABLET_DATA_NONE);
        push_button(system,
                    window,
                    button,
                    action == AMOTION_EVENT_ACTION_BUTTON_PRESS,
                    GHOST_TABLET_DATA_NONE);
      }
      break;
    }
    case AMOTION_EVENT_ACTION_SCROLL: {
      const int32_t vscroll = int32_t(
          std::lround(GameActivityPointerAxes_getAxisValue(&pointer, AMOTION_EVENT_AXIS_VSCROLL)));
      const int32_t hscroll = int32_t(
          std::lround(GameActivityPointerAxes_getAxisValue(&pointer, AMOTION_EVENT_AXIS_HSCROLL)));
      if (vscroll) {
        system.pushEvent(std::make_unique<GHOST_EventWheel>(
            system.getMilliSeconds(), window, GHOST_kEventWheelAxisVertical, vscroll));
      }
      if (hscroll) {
        system.pushEvent(std::make_unique<GHOST_EventWheel>(
            system.getMilliSeconds(), window, GHOST_kEventWheelAxisHorizontal, hscroll));
      }
      break;
    }
    default:
      break;
  }
}

void GHOST_InputAndroid::processTouchEvent(GHOST_SystemAndroid &system,
                                           GHOST_WindowAndroid *window,
                                           const GameActivityMotionEvent &event)
{
  const int32_t action = event.action & AMOTION_EVENT_ACTION_MASK;

  /* Palm rejection: ignore new touches while the stylus is in proximity.
   * Time based, as `HOVER_EXIT` isn't guaranteed and would otherwise block touch indefinitely. */
  constexpr uint64_t palm_rejection_ms = 300;
  if (stylus_.Active != GHOST_kTabletModeNone && !touch_button_down_ && !touch_gesture_ &&
      (system.getMilliSeconds() - stylus_last_ms_) < palm_rejection_ms)
  {
    return;
  }

  auto gesture_state = [&](float r_center[2], float &r_distance, float &r_angle) {
    const GameActivityPointerAxes &a = event.pointers[0];
    const GameActivityPointerAxes &b = event.pointers[1];
    const float ax = GameActivityPointerAxes_getX(&a), ay = GameActivityPointerAxes_getY(&a);
    const float bx = GameActivityPointerAxes_getX(&b), by = GameActivityPointerAxes_getY(&b);
    r_center[0] = (ax + bx) * 0.5f;
    r_center[1] = (ay + by) * 0.5f;
    r_distance = std::hypot(bx - ax, by - ay);
    r_angle = std::atan2(by - ay, bx - ax);
  };

  const GameActivityPointerAxes &first = event.pointers[0];
  const float x = GameActivityPointerAxes_getX(&first);
  const float y = GameActivityPointerAxes_getY(&first);

  /* Taps: all fingers down and up again within this time, without moving further than the slop.
   * Two to four fingers send a tap event instead of emulating the mouse.
   * The slop matches Android's own touch slop (8dp). */
  constexpr uint64_t tap_ms = 300;
  const int density_dpi = GameActivity_getDensityDpi(system.getApp()->activity);
  const float tap_slop = 8.0f * float(density_dpi > 0 ? density_dpi : 160) / 160.0f;
  const uint64_t now_ms = system.getMilliSeconds();

  switch (action) {
    case AMOTION_EVENT_ACTION_DOWN:
      /* A single finger emulates the left mouse button, pressed once the finger moves (or is
       * lifted, as a click) so a multi-finger tap doesn't start with a stray click. */
      push_cursor(system, window, x, y, GHOST_TABLET_DATA_NONE);
      touch_down_ms_ = now_ms;
      touch_down_xy_[0] = x;
      touch_down_xy_[1] = y;
      touch_max_pointers_ = 1;
      touch_moved_ = false;
      break;

    case AMOTION_EVENT_ACTION_POINTER_DOWN:
      touch_max_pointers_ = std::max(touch_max_pointers_, int(event.pointerCount));
      if (event.pointerCount != 2 || touch_gesture_) {
        break;
      }
      /* A second finger turns the touch into a navigation gesture. */
      if (touch_button_down_) {
        push_button(system, window, GHOST_kButtonMaskLeft, false, GHOST_TABLET_DATA_NONE);
        touch_button_down_ = false;
      }
      gesture_state(gesture_center_, gesture_distance_, gesture_angle_);
      gesture_magnify_remainder_ = 0.0f;
      gesture_rotate_remainder_ = 0.0f;
      touch_gesture_ = true;
      push_cursor(system, window, gesture_center_[0], gesture_center_[1], GHOST_TABLET_DATA_NONE);
      break;

    case AMOTION_EVENT_ACTION_MOVE:
      if (touch_gesture_ && event.pointerCount >= 2) {
        float center[2], distance, angle;
        gesture_state(center, distance, angle);

        /* Wait for the fingers to move before navigating, so a tap doesn't nudge the view. */
        if (!touch_moved_) {
          const float moved = std::hypot(center[0] - gesture_center_[0],
                                         center[1] - gesture_center_[1]);
          if (moved < tap_slop && std::abs(distance - gesture_distance_) < tap_slop &&
              (now_ms - touch_down_ms_) < tap_ms)
          {
            break;
          }
          touch_moved_ = true;
        }

        const int32_t pan_x = int32_t(center[0]) - int32_t(gesture_center_[0]);
        const int32_t pan_y = int32_t(center[1]) - int32_t(gesture_center_[1]);
        if (pan_x || pan_y) {
          push_trackpad(system, window, GHOST_kTrackpadEventScroll, center, pan_x, pan_y);
        }

        if (gesture_distance_ > 0.0f) {
          gesture_magnify_remainder_ += (distance / gesture_distance_ - 1.0f) * 100.0f;
          const int32_t magnify = int32_t(gesture_magnify_remainder_);
          if (magnify) {
            gesture_magnify_remainder_ -= float(magnify);
            push_trackpad(system, window, GHOST_kTrackpadEventMagnify, center, magnify, 0);
          }
        }

        float angle_delta = angle - gesture_angle_;
        if (angle_delta > float(M_PI)) {
          angle_delta -= float(2.0 * M_PI);
        }
        else if (angle_delta < -float(M_PI)) {
          angle_delta += float(2.0 * M_PI);
        }
        gesture_rotate_remainder_ += angle_delta * float(180.0 / M_PI);
        const int32_t rotate = int32_t(gesture_rotate_remainder_);
        if (rotate) {
          gesture_rotate_remainder_ -= float(rotate);
          push_trackpad(system, window, GHOST_kTrackpadEventRotate, center, rotate, 0);
        }

        gesture_center_[0] = center[0];
        gesture_center_[1] = center[1];
        gesture_distance_ = distance;
        gesture_angle_ = angle;
      }
      else if (touch_max_pointers_ == 1) {
        if (!touch_button_down_) {
          if (std::hypot(x - touch_down_xy_[0], y - touch_down_xy_[1]) < tap_slop) {
            break;
          }
          push_button(system, window, GHOST_kButtonMaskLeft, true, GHOST_TABLET_DATA_NONE);
          touch_button_down_ = true;
          touch_moved_ = true;
        }
        for (int h = 0; h < event.historySize; h++) {
          push_cursor(system,
                      window,
                      GameActivityMotionEvent_getHistoricalX(&event, 0, h),
                      GameActivityMotionEvent_getHistoricalY(&event, 0, h),
                      GHOST_TABLET_DATA_NONE);
        }
        push_cursor(system, window, x, y, GHOST_TABLET_DATA_NONE);
      }
      break;

    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_CANCEL:
      if (touch_button_down_) {
        push_cursor(system, window, x, y, GHOST_TABLET_DATA_NONE);
        push_button(system, window, GHOST_kButtonMaskLeft, false, GHOST_TABLET_DATA_NONE);
      }
      else if (action == AMOTION_EVENT_ACTION_UP && touch_max_pointers_ == 1) {
        /* A single finger that never moved: a click. */
        push_cursor(system, window, x, y, GHOST_TABLET_DATA_NONE);
        push_button(system, window, GHOST_kButtonMaskLeft, true, GHOST_TABLET_DATA_NONE);
        push_button(system, window, GHOST_kButtonMaskLeft, false, GHOST_TABLET_DATA_NONE);
      }
      else if (action == AMOTION_EVENT_ACTION_UP && !touch_moved_ &&
               (now_ms - touch_down_ms_) < tap_ms && touch_max_pointers_ <= 4)
      {
        const GHOST_TEventType tap_types[] = {
            GHOST_kEventTwoFingerTap, GHOST_kEventThreeFingerTap, GHOST_kEventFourFingerTap};
        system.pushEvent(
            std::make_unique<GHOST_Event>(now_ms, tap_types[touch_max_pointers_ - 2], window));
      }
      touch_button_down_ = false;
      touch_gesture_ = false;
      touch_max_pointers_ = 0;
      break;

    case AMOTION_EVENT_ACTION_POINTER_UP:
      /* The remaining pointers are re-indexed, end the gesture.
       * The tap state is kept until all fingers are lifted. */
      touch_gesture_ = false;
      break;

    default:
      break;
  }
}

#define GXMAP(k, x, y) \
  case x: \
    k = y; \
    break

/* Key events from hardware keyboards (USB, Bluetooth, keyboard covers). On-screen keyboards
 * mostly commit text through the IME instead. */
static GHOST_TKey ghost_key_from_android(const int32_t key_code)
{
  GHOST_TKey type;

  if ((key_code >= AKEYCODE_A) && (key_code <= AKEYCODE_Z)) {
    type = GHOST_TKey(key_code - AKEYCODE_A + int(GHOST_kKeyA));
  }
  else if ((key_code >= AKEYCODE_0) && (key_code <= AKEYCODE_9)) {
    type = GHOST_TKey(key_code - AKEYCODE_0 + int(GHOST_kKey0));
  }
  else if ((key_code >= AKEYCODE_F1) && (key_code <= AKEYCODE_F12)) {
    type = GHOST_TKey(key_code - AKEYCODE_F1 + int(GHOST_kKeyF1));
  }
  else if ((key_code >= AKEYCODE_NUMPAD_0) && (key_code <= AKEYCODE_NUMPAD_9)) {
    type = GHOST_TKey(key_code - AKEYCODE_NUMPAD_0 + int(GHOST_kKeyNumpad0));
  }
  else {
    switch (key_code) {
      GXMAP(type, AKEYCODE_DEL, GHOST_kKeyBackSpace);
      GXMAP(type, AKEYCODE_TAB, GHOST_kKeyTab);
      GXMAP(type, AKEYCODE_ENTER, GHOST_kKeyEnter);
      /* Back is Escape, as Blender has no other use for it. */
      GXMAP(type, AKEYCODE_BACK, GHOST_kKeyEsc);
      GXMAP(type, AKEYCODE_ESCAPE, GHOST_kKeyEsc);
      GXMAP(type, AKEYCODE_SPACE, GHOST_kKeySpace);

      GXMAP(type, AKEYCODE_SEMICOLON, GHOST_kKeySemicolon);
      GXMAP(type, AKEYCODE_PERIOD, GHOST_kKeyPeriod);
      GXMAP(type, AKEYCODE_COMMA, GHOST_kKeyComma);
      GXMAP(type, AKEYCODE_APOSTROPHE, GHOST_kKeyQuote);
      GXMAP(type, AKEYCODE_GRAVE, GHOST_kKeyAccentGrave);
      GXMAP(type, AKEYCODE_MINUS, GHOST_kKeyMinus);
      GXMAP(type, AKEYCODE_PLUS, GHOST_kKeyPlus);
      GXMAP(type, AKEYCODE_SLASH, GHOST_kKeySlash);
      GXMAP(type, AKEYCODE_BACKSLASH, GHOST_kKeyBackslash);
      GXMAP(type, AKEYCODE_EQUALS, GHOST_kKeyEqual);
      GXMAP(type, AKEYCODE_LEFT_BRACKET, GHOST_kKeyLeftBracket);
      GXMAP(type, AKEYCODE_RIGHT_BRACKET, GHOST_kKeyRightBracket);
      GXMAP(type, AKEYCODE_BREAK, GHOST_kKeyPause);

      GXMAP(type, AKEYCODE_SHIFT_LEFT, GHOST_kKeyLeftShift);
      GXMAP(type, AKEYCODE_SHIFT_RIGHT, GHOST_kKeyRightShift);
      GXMAP(type, AKEYCODE_CTRL_LEFT, GHOST_kKeyLeftControl);
      GXMAP(type, AKEYCODE_CTRL_RIGHT, GHOST_kKeyRightControl);
      GXMAP(type, AKEYCODE_ALT_LEFT, GHOST_kKeyLeftAlt);
      GXMAP(type, AKEYCODE_ALT_RIGHT, GHOST_kKeyRightAlt);
      GXMAP(type, AKEYCODE_META_LEFT, GHOST_kKeyLeftOS);
      GXMAP(type, AKEYCODE_META_RIGHT, GHOST_kKeyRightOS);
      GXMAP(type, AKEYCODE_MENU, GHOST_kKeyApp);

      GXMAP(type, AKEYCODE_CAPS_LOCK, GHOST_kKeyCapsLock);
      GXMAP(type, AKEYCODE_NUM_LOCK, GHOST_kKeyNumLock);
      GXMAP(type, AKEYCODE_SCROLL_LOCK, GHOST_kKeyScrollLock);

      GXMAP(type, AKEYCODE_DPAD_LEFT, GHOST_kKeyLeftArrow);
      GXMAP(type, AKEYCODE_DPAD_RIGHT, GHOST_kKeyRightArrow);
      GXMAP(type, AKEYCODE_DPAD_UP, GHOST_kKeyUpArrow);
      GXMAP(type, AKEYCODE_DPAD_DOWN, GHOST_kKeyDownArrow);

      GXMAP(type, AKEYCODE_SYSRQ, GHOST_kKeyPrintScreen);
      GXMAP(type, AKEYCODE_INSERT, GHOST_kKeyInsert);
      GXMAP(type, AKEYCODE_FORWARD_DEL, GHOST_kKeyDelete);
      GXMAP(type, AKEYCODE_MOVE_HOME, GHOST_kKeyHome);
      GXMAP(type, AKEYCODE_MOVE_END, GHOST_kKeyEnd);
      GXMAP(type, AKEYCODE_PAGE_UP, GHOST_kKeyUpPage);
      GXMAP(type, AKEYCODE_PAGE_DOWN, GHOST_kKeyDownPage);

      GXMAP(type, AKEYCODE_NUMPAD_DOT, GHOST_kKeyNumpadPeriod);
      GXMAP(type, AKEYCODE_NUMPAD_ENTER, GHOST_kKeyNumpadEnter);
      GXMAP(type, AKEYCODE_NUMPAD_ADD, GHOST_kKeyNumpadPlus);
      GXMAP(type, AKEYCODE_NUMPAD_SUBTRACT, GHOST_kKeyNumpadMinus);
      GXMAP(type, AKEYCODE_NUMPAD_MULTIPLY, GHOST_kKeyNumpadAsterisk);
      GXMAP(type, AKEYCODE_NUMPAD_DIVIDE, GHOST_kKeyNumpadSlash);

      default:
        type = GHOST_kKeyUnknown;
        break;
    }
  }

  return type;
}

#undef GXMAP

/** Encode a code-point as UTF8, \return false for control characters. */
static bool utf8_from_unicode(const uint32_t code, char r_utf8[6])
{
  std::fill_n(r_utf8, 6, '\0');
  if (code < 0x20 || code == 0x7f) {
    return false;
  }
  if (code < 0x80) {
    r_utf8[0] = char(code);
  }
  else if (code < 0x800) {
    r_utf8[0] = char(0xc0 | (code >> 6));
    r_utf8[1] = char(0x80 | (code & 0x3f));
  }
  else if (code < 0x10000) {
    r_utf8[0] = char(0xe0 | (code >> 12));
    r_utf8[1] = char(0x80 | ((code >> 6) & 0x3f));
    r_utf8[2] = char(0x80 | (code & 0x3f));
  }
  else if (code < 0x110000) {
    r_utf8[0] = char(0xf0 | (code >> 18));
    r_utf8[1] = char(0x80 | ((code >> 12) & 0x3f));
    r_utf8[2] = char(0x80 | ((code >> 6) & 0x3f));
    r_utf8[3] = char(0x80 | (code & 0x3f));
  }
  else {
    return false;
  }
  return true;
}

void GHOST_InputAndroid::processKeyEvent(GHOST_SystemAndroid &system,
                                         GHOST_WindowAndroid *window,
                                         const GameActivityKeyEvent &event)
{
  if (event.action != AKEY_EVENT_ACTION_DOWN && event.action != AKEY_EVENT_ACTION_UP) {
    return;
  }
  system.setModifierState(modifier_keys_from_meta_state(event.metaState));

  const GHOST_TKey key = ghost_key_from_android(event.keyCode);
  const bool is_down = (event.action == AKEY_EVENT_ACTION_DOWN);
  char utf8[6];
  const bool has_text = is_down && utf8_from_unicode(uint32_t(event.unicodeChar), utf8);

  system.pushEvent(
      std::make_unique<GHOST_EventKey>(system.getMilliSeconds(),
                                       is_down ? GHOST_kEventKeyDown : GHOST_kEventKeyUp,
                                       window,
                                       key,
                                       event.repeatCount > 0,
                                       has_text ? utf8 : nullptr));
}
