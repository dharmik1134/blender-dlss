/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "GHOST_Types.hh"

#include <CoreGraphics/CGGeometry.h>
#include <functional>

@class NSNumber;
@class UIEvent;
@class UITouch;
@class UIView;

/** Convert a Pencil contact into ordered cursor/button events, independently of finger gestures.
 */
class GHOST_PencilIOS {
 public:
  struct Sample {
    CGPoint position = CGPointZero;
    GHOST_TabletData tablet = GHOST_TABLET_DATA_NONE;
    uint64_t time_ms = 0;
  };
  using Callback = std::function<void(GHOST_TEventType, const Sample &)>;

  GHOST_PencilIOS() = default;
  ~GHOST_PencilIOS();
  GHOST_PencilIOS(const GHOST_PencilIOS &) = delete;
  GHOST_PencilIOS &operator=(const GHOST_PencilIOS &) = delete;

  bool isActive() const;
  bool ownsTouch(UITouch *touch) const;
  bool begin(UITouch *touch, UIView *view, uint64_t now_ms, const Callback &emit);
  void move(UITouch *touch, UIEvent *event, UIView *view, const Callback &emit);
  void end(UITouch *touch, UIEvent *event, UIView *view, const Callback &emit);
  void updateEstimate(UITouch *touch, UIView *view, uint64_t now_ms, const Callback &emit);
  void cancel(uint64_t now_ms, const Callback &emit);
  /** Forget a destroyed window's input without queuing events that refer to it. */
  void discard();

  static GHOST_TabletData tabletData(double force,
                                     double maximum_force,
                                     double azimuth,
                                     double altitude);

 private:
  UITouch *touch_ = nullptr;
  NSNumber *estimate_index_ = nullptr;
  double start_time_ = 0;
  double last_time_ = 0;
  uint64_t start_time_ms_ = 0;
  Sample last_sample_;

  void emitSample(UITouch *touch, UIView *view, const Callback &emit);
  void emitCoalesced(UITouch *touch, UIEvent *event, UIView *view, const Callback &emit);
  void releaseButton(uint64_t time_ms, const Callback &emit);
};
