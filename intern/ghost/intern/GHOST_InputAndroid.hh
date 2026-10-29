/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 * Declaration of GHOST_InputAndroid class.
 *
 * Translates GameActivity motion and key events into GHOST events.
 */

#pragma once

#include "../GHOST_Types.hh"

#include <cstdint>

struct GameActivityKeyEvent;
struct GameActivityMotionEvent;
class GHOST_SystemAndroid;
class GHOST_WindowAndroid;

class GHOST_InputAndroid {
 public:
  /** Enable the pointer axes GameActivity doesn't report by default (tilt, twist, hover...). */
  static void enableAxes();

  /**
   * Filter for the native app glue, keep system keys (volume, power...) handled by Android.
   * \return true when the key event should be passed to Blender.
   */
  static bool keyEventFilter(const GameActivityKeyEvent *event);

  void processMotionEvent(GHOST_SystemAndroid &system,
                          GHOST_WindowAndroid *window,
                          const GameActivityMotionEvent &event);

  void processKeyEvent(GHOST_SystemAndroid &system,
                       GHOST_WindowAndroid *window,
                       const GameActivityKeyEvent &event);

 private:
  void processStylusEvent(GHOST_SystemAndroid &system,
                          GHOST_WindowAndroid *window,
                          const GameActivityMotionEvent &event);
  void processMouseEvent(GHOST_SystemAndroid &system,
                         GHOST_WindowAndroid *window,
                         const GameActivityMotionEvent &event);
  void processTouchEvent(GHOST_SystemAndroid &system,
                         GHOST_WindowAndroid *window,
                         const GameActivityMotionEvent &event);

  /** Tablet state of the stylus, kept across events as hover doesn't report all axes. */
  GHOST_TabletData stylus_ = GHOST_TABLET_DATA_NONE;
  /** Stylus: `AMOTION_EVENT_BUTTON_*` state of the previous event, to detect changes. */
  int32_t stylus_buttons_ = 0;
  /** Time of the last stylus event, for palm rejection (see #processTouchEvent). */
  uint64_t stylus_last_ms_ = 0;

  /** Touch: true while a single finger emulates the left mouse button. */
  bool touch_button_down_ = false;
  /** Touch: time, position and most fingers of the current touch, to recognize taps. */
  uint64_t touch_down_ms_ = 0;
  float touch_down_xy_[2] = {0.0f, 0.0f};
  int touch_max_pointers_ = 0;
  /** Touch: true once a finger moved further than the tap slop. */
  bool touch_moved_ = false;
  /** Touch: true while two fingers drive navigation gestures. */
  bool touch_gesture_ = false;
  /** Touch gesture state of the previous event: centroid, finger distance and angle. */
  float gesture_center_[2] = {0.0f, 0.0f};
  float gesture_distance_ = 0.0f;
  float gesture_angle_ = 0.0f;
  /** Sub-unit remainders, to avoid losing slow gestures to integer rounding. */
  float gesture_magnify_remainder_ = 0.0f;
  float gesture_rotate_remainder_ = 0.0f;
};
