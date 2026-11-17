/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Simulator-only probe loaded by pencil_smoke_test.py into the running Blender app. */
#include "GHOST_Types.hh"

#include <cmath>
#include <string>

#import <MetalKit/MetalKit.h>
#import <UIKit/UIKit.h>

@interface UIWindow (GHOSTPencilProbe)
- (void)handlePencilTouches:(NSSet<UITouch *> *)touches event:(UIEvent *)event;
- (const GHOST_TabletData)getTabletData;
- (void)resetInputState;
@end

@interface GHOSTProbeTouch : NSObject
@property(nonatomic) UITouchType type;
@property(nonatomic) UITouchPhase phase;
@property(nonatomic) double timestamp;
@property(nonatomic) CGFloat force;
@property(nonatomic) CGPoint position;
@property(nonatomic, retain) UIView *view;
@end
@implementation GHOSTProbeTouch
- (CGPoint)preciseLocationInView:(UIView *)view
{
  return self.position;
}
- (CGFloat)maximumPossibleForce
{
  return 4;
}
- (CGFloat)altitudeAngle
{
  return M_PI / 3;
}
- (CGFloat)azimuthAngleInView:(UIView *)view
{
  return 0;
}
- (UITouchProperties)estimatedPropertiesExpectingUpdates
{
  return 0;
}
- (void)dealloc
{
  [_view release];
  [super dealloc];
}
@end

@interface GHOSTProbeEvent : NSObject
@property(nonatomic, retain) NSArray *samples;
@end
@implementation GHOSTProbeEvent
- (NSArray *)coalescedTouchesForTouch:(UITouch *)touch
{
  return self.samples;
}
- (UIKeyModifierFlags)modifierFlags
{
  return 0;
}
- (void)dealloc
{
  [_samples release];
  [super dealloc];
}
@end

static GHOSTProbeTouch *pen;
static CGPoint origin;

static MTKView *find_surface(UIView *view)
{
  if ([view isKindOfClass:[MTKView class]]) {
    return (MTKView *)view;
  }
  for (UIView *child in view.subviews) {
    if (MTKView *surface = find_surface(child)) {
      return surface;
    }
  }
  return nil;
}

static NSDictionary *run_step(int step)
{
  UIWindow *window = nil;
  for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
    if ([scene isKindOfClass:[UIWindowScene class]]) {
      for (UIWindow *candidate in ((UIWindowScene *)scene).windows) {
        if (candidate.isKeyWindow && [candidate isKindOfClass:NSClassFromString(@"GHOSTUIWindow")])
        {
          window = candidate;
        }
      }
    }
  }
  MTKView *view = find_surface(window.rootViewController.view);
  if (!window || !view) {
    return @{@"error" : @"No active GHOST window and Metal surface"};
  }
  GHOSTProbeEvent *event = [[[GHOSTProbeEvent alloc] init] autorelease];
  if (step == 0 || step == 4) {
    [pen release];
    pen = [[GHOSTProbeTouch alloc] init];
    pen.type = UITouchTypePencil;
    pen.phase = UITouchPhaseBegan;
    pen.timestamp = NSProcessInfo.processInfo.systemUptime;
    pen.force = step == 0 ? 1 : 2;
    origin = CGPointMake(view.bounds.size.width / 2, view.bounds.size.height / 2);
    pen.position = origin;
    pen.view = view;
    [window handlePencilTouches:[NSSet setWithObject:(UITouch *)pen] event:(UIEvent *)event];
  }
  else if (step == 1) {
    NSMutableArray *samples = [NSMutableArray array];
    for (int index = 1; index <= 3; index++) {
      GHOSTProbeTouch *touch = [[[GHOSTProbeTouch alloc] init] autorelease];
      touch.type = UITouchTypePencil;
      touch.phase = UITouchPhaseMoved;
      touch.timestamp = pen.timestamp + 0.004 * index;
      touch.position = CGPointMake(origin.x + 10 * index, origin.y);
      touch.force = index;
      touch.view = view;
      [samples addObject:touch];
    }
    event.samples = samples;
    pen.timestamp += 0.012;
    pen.phase = UITouchPhaseMoved;
    pen.position = ((GHOSTProbeTouch *)samples.lastObject).position;
    pen.force = 3;
    [window handlePencilTouches:[NSSet setWithObject:(UITouch *)pen] event:(UIEvent *)event];
  }
  else if (step == 2) {
    GHOSTProbeTouch *finger = [[[GHOSTProbeTouch alloc] init] autorelease];
    finger.type = UITouchTypeDirect;
    finger.phase = UITouchPhaseEnded;
    finger.view = view;
    [window handlePencilTouches:[NSSet setWithObject:(UITouch *)finger] event:(UIEvent *)event];
  }
  else if (step == 3) {
    pen.phase = UITouchPhaseCancelled;
    [window handlePencilTouches:[NSSet setWithObject:(UITouch *)pen] event:(UIEvent *)event];
  }
  else if (step == 5) {
    [window resetInputState];
    [pen release];
    pen = nil;
  }
  else {
    return @{@"error" : @"Invalid test step"};
  }
  int finger_count = 0, enabled_count = 0;
  for (UIGestureRecognizer *gesture in view.gestureRecognizers) {
    if (gesture.delegate == (id)window &&
        [gesture.allowedTouchTypes containsObject:@(UITouchTypeDirect)])
    {
      finger_count++;
      enabled_count += gesture.enabled;
    }
  }
  const GHOST_TabletData tablet = [window getTabletData];
  return @{
    @"step" : @(step),
    @"tablet_active" : @(tablet.Active),
    @"pressure" : @(tablet.Pressure),
    @"finger_gestures" : @(finger_count),
    @"enabled_finger_gestures" : @(enabled_count),
    @"expected_mouse_x" : @(int(origin.x * view.drawableSize.width / view.bounds.size.width)),
  };
}

extern "C" const char *ghost_ios_pencil_probe(int step)
{
  static std::string result;
  @autoreleasepool {
    NSDictionary *data = run_step(step);
    NSData *json = [NSJSONSerialization dataWithJSONObject:data options:0 error:nil];
    result.assign((const char *)json.bytes, json.length);
  }
  return result.c_str();
}
