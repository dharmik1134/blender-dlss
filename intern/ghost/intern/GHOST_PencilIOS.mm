/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "GHOST_PencilIOS.hh"

#include <algorithm>
#include <cmath>

#import <UIKit/UIKit.h>

GHOST_PencilIOS::~GHOST_PencilIOS()
{
  discard();
}

bool GHOST_PencilIOS::isActive() const
{
  return touch_ != nil;
}

bool GHOST_PencilIOS::ownsTouch(UITouch *touch) const
{
  return touch_ != nil && touch_ == touch;
}

GHOST_TabletData GHOST_PencilIOS::tabletData(const double force,
                                             const double maximum_force,
                                             const double azimuth,
                                             const double altitude)
{
  GHOST_TabletData data = {GHOST_kTabletModeStylus, 1.0f, 0.0f, 0.0f};
  if (!std::isfinite(force)) {
    data.Pressure = 0.0f;
  }
  else if (std::isfinite(maximum_force) && maximum_force > 0.0) {
    data.Pressure = float(std::clamp(force / maximum_force, 0.0, 1.0));
  }
  /* A Pencil without pressure reporting behaves like a constant-pressure stylus. */
  if (std::isfinite(azimuth) && std::isfinite(altitude)) {
    const double tilt = std::cos(std::clamp(altitude, 0.0, M_PI_2));
    /* UIKit's azimuth starts at +X; view +Y points toward the user, as GHOST expects. */
    data.Xtilt = float(std::cos(azimuth) * tilt);
    data.Ytilt = float(std::sin(azimuth) * tilt);
  }
  return data;
}

bool GHOST_PencilIOS::begin(UITouch *touch,
                            UIView *view,
                            const uint64_t now_ms,
                            const Callback &emit)
{
  if (isActive() || touch.type != UITouchTypePencil || touch.view != view ||
      touch.phase != UITouchPhaseBegan)
  {
    return false;
  }
  touch_ = [touch retain];
  start_time_ = last_time_ = touch.timestamp;
  start_time_ms_ = now_ms;
  emitSample(touch, view, emit);
  emit(GHOST_kEventButtonDown, last_sample_);
  return true;
}

void GHOST_PencilIOS::emitSample(UITouch *touch, UIView *view, const Callback &emit)
{
  /* Ignore stale samples rather than moving a stroke backwards. Equal timestamps can carry
   * updated pressure at the same location, so those must still be delivered. */
  if (touch.timestamp < last_time_) {
    return;
  }
  last_time_ = touch.timestamp;
  last_sample_.position = [touch preciseLocationInView:view];
  last_sample_.tablet = tabletData(touch.force,
                                   touch.maximumPossibleForce,
                                   [touch azimuthAngleInView:view],
                                   touch.altitudeAngle);
  last_sample_.time_ms = std::max(last_sample_.time_ms,
                                  start_time_ms_ +
                                      uint64_t(std::llround((last_time_ - start_time_) * 1000.0)));
  [estimate_index_ release];
  estimate_index_ = touch.estimatedPropertiesExpectingUpdates ?
                        [touch.estimationUpdateIndex retain] :
                        nil;
  emit(GHOST_kEventCursorMove, last_sample_);
}

void GHOST_PencilIOS::emitCoalesced(UITouch *touch,
                                    UIEvent *event,
                                    UIView *view,
                                    const Callback &emit)
{
  /* UIKit includes a copy of the main touch in this array. Do not emit it a second time.
   * Retrieve the samples during the callback; UIKit does not retain them for later use. */
  NSArray<UITouch *> *samples = [event coalescedTouchesForTouch:touch];
  if (samples.count == 0) {
    emitSample(touch, view, emit);
    return;
  }
  for (UITouch *sample in samples) {
    emitSample(sample, view, emit);
  }
}

void GHOST_PencilIOS::move(UITouch *touch, UIEvent *event, UIView *view, const Callback &emit)
{
  if (ownsTouch(touch)) {
    emitCoalesced(touch, event, view, emit);
  }
}

void GHOST_PencilIOS::end(UITouch *touch, UIEvent *event, UIView *view, const Callback &emit)
{
  if (ownsTouch(touch)) {
    emitCoalesced(touch, event, view, emit);
    releaseButton(last_sample_.time_ms, emit);
  }
}

void GHOST_PencilIOS::updateEstimate(UITouch *touch,
                                     UIView *view,
                                     const uint64_t now_ms,
                                     const Callback &emit)
{
  /* GHOST cannot rewrite already-consumed paint events. Correct only the latest active sample;
   * replaying older estimated positions would draw backwards over the committed stroke. */
  if (isActive() && touch.type == UITouchTypePencil && touch.view == view && estimate_index_ &&
      [estimate_index_ isEqual:touch.estimationUpdateIndex])
  {
    last_sample_.position = [touch preciseLocationInView:view];
    last_sample_.tablet = tabletData(touch.force,
                                     touch.maximumPossibleForce,
                                     [touch azimuthAngleInView:view],
                                     touch.altitudeAngle);
    last_sample_.time_ms = std::max(now_ms, last_sample_.time_ms);
    if (touch.estimatedPropertiesExpectingUpdates == 0) {
      [estimate_index_ release];
      estimate_index_ = nil;
    }
    emit(GHOST_kEventCursorMove, last_sample_);
  }
}

void GHOST_PencilIOS::releaseButton(const uint64_t time_ms, const Callback &emit)
{
  last_sample_.tablet.Pressure = 0.0f;
  last_sample_.time_ms = std::max(time_ms, last_sample_.time_ms);
  emit(GHOST_kEventButtonUp, last_sample_);
  discard();
}

void GHOST_PencilIOS::cancel(const uint64_t now_ms, const Callback &emit)
{
  if (isActive()) {
    releaseButton(now_ms, emit);
  }
}

void GHOST_PencilIOS::discard()
{
  [touch_ release];
  touch_ = nil;
  [estimate_index_ release];
  estimate_index_ = nil;
  last_sample_ = {};
}
