/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Exercise the production UIKit-to-GHOST adapter with deterministic touch samples.
 * These test doubles implement public selectors; no private event injection is used. */
#include "GHOST_PencilIOS.hh"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

#import <UIKit/UIKit.h>

@interface PencilTestTouch : NSObject
@property(nonatomic) UITouchType type;
@property(nonatomic) UITouchPhase phase;
@property(nonatomic) double timestamp;
@property(nonatomic) CGFloat force;
@property(nonatomic) CGFloat maximumPossibleForce;
@property(nonatomic) CGFloat altitudeAngle;
@property(nonatomic) CGFloat azimuth;
@property(nonatomic) CGPoint position;
@property(nonatomic, retain) UIView *view;
@property(nonatomic, retain) NSNumber *estimationUpdateIndex;
@property(nonatomic) UITouchProperties estimatedPropertiesExpectingUpdates;
@end

@implementation PencilTestTouch
- (CGPoint)preciseLocationInView:(UIView *)view
{
  return self.position;
}
- (CGPoint)locationInView:(UIView *)view
{
  return CGPointMake(std::floor(self.position.x), std::floor(self.position.y));
}
- (CGFloat)azimuthAngleInView:(UIView *)view
{
  return self.azimuth;
}
- (void)dealloc
{
  [_view release];
  [_estimationUpdateIndex release];
  [super dealloc];
}
@end

@interface PencilTestEvent : NSObject
@property(nonatomic, retain) NSArray *samples;
@end
@implementation PencilTestEvent
- (NSArray *)coalescedTouchesForTouch:(UITouch *)touch
{
  return self.samples;
}
- (void)dealloc
{
  [_samples release];
  [super dealloc];
}
@end

static NSMutableArray<NSString *> *checks;

static void require(bool condition, const char *message)
{
  if (!condition) {
    throw std::runtime_error(message);
  }
  [checks addObject:[NSString stringWithUTF8String:message]];
}

static bool near(double a, double b)
{
  return std::abs(a - b) < 1e-5;
}

static PencilTestTouch *sample(UIView *view, double time, double x, double force)
{
  PencilTestTouch *touch = [[[PencilTestTouch alloc] init] autorelease];
  touch.type = UITouchTypePencil;
  touch.phase = UITouchPhaseMoved;
  touch.timestamp = time;
  touch.position = CGPointMake(x, 20.5);
  touch.force = force;
  touch.maximumPossibleForce = 4;
  touch.altitudeAngle = M_PI_2;
  touch.view = view;
  return touch;
}

static void run_tests(UIView *view)
{
  using Pencil = GHOST_PencilIOS;
  auto data = Pencil::tabletData(1, 4, 0, M_PI_2);
  require(data.Active == GHOST_kTabletModeStylus && near(data.Pressure, 0.25),
          "Normalized stylus pressure");
  require(near(data.Xtilt, 0) && near(data.Ytilt, 0), "Vertical Pencil has no tilt");
  data = Pencil::tabletData(8, 4, 0, 0);
  require(near(data.Pressure, 1) && near(data.Xtilt, 1) && near(data.Ytilt, 0),
          "Pressure clamps and right tilt follows UIKit azimuth");
  data = Pencil::tabletData(-1, 4, M_PI_2, 0);
  require(near(data.Pressure, 0) && near(data.Xtilt, 0) && near(data.Ytilt, 1),
          "Negative pressure clamps and downward tilt points toward the user");
  data = Pencil::tabletData(1, 4, M_PI, 0);
  require(near(data.Xtilt, -1), "Left tilt");
  data = Pencil::tabletData(1, 4, -M_PI_2, 0);
  require(near(data.Ytilt, -1), "Upward tilt");
  require(near(Pencil::tabletData(1, 0, 0, 0).Pressure, 1),
          "No-pressure hardware uses constant pressure without division by zero");
  const double invalid = std::numeric_limits<double>::quiet_NaN();
  data = Pencil::tabletData(invalid, 4, invalid, invalid);
  require(near(data.Pressure, 0) && near(data.Xtilt, 0) && near(data.Ytilt, 0),
          "Invalid sensor values remain finite");
  data = Pencil::tabletData(0, 1, 0, M_PI_4);
  require(near(data.Pressure, 0) && near(data.Xtilt, std::cos(M_PI_4)),
          "Hover has zero pressure and preserves tilt");

  struct Event {
    GHOST_TEventType type;
    Pencil::Sample sample;
  };
  std::vector<Event> events;
  const Pencil::Callback emit = [&](GHOST_TEventType type, const Pencil::Sample &sample) {
    events.push_back({type, sample});
  };
  Pencil pencil;
  PencilTestTouch *pen = sample(view, 10, 10.25, 1);
  pen.phase = UITouchPhaseBegan;
  PencilTestTouch *finger = sample(view, 10, 30, 1);
  finger.type = UITouchTypeDirect;
  finger.phase = UITouchPhaseBegan;
  require(!pencil.begin((UITouch *)finger, view, 1000, emit) && events.empty(),
          "Finger contacts do not become Pencil strokes");
  require(!pencil.begin((UITouch *)pen, nil, 1000, emit),
          "Touches on a different view are ignored");
  require(pencil.begin((UITouch *)pen, view, 1000, emit), "Pencil begins immediately");
  require(events.size() == 2 && events[0].type == GHOST_kEventCursorMove &&
              events[1].type == GHOST_kEventButtonDown,
          "Initial position precedes one button press");
  require(near(events[0].sample.position.x, 10.25) && near(events[1].sample.tablet.Pressure, 0.25),
          "First press includes precise position and pressure");
  require(!pencil.begin((UITouch *)pen, view, 1000, emit), "Duplicate begin is ignored");
  finger.phase = UITouchPhaseEnded;
  pencil.end((UITouch *)finger, nil, view, emit);
  require(pencil.isActive() && events.size() == 2, "Lifting a finger preserves the Pencil stroke");

  PencilTestEvent *event = [[[PencilTestEvent alloc] init] autorelease];
  event.samples = @[
    sample(view, 10.004, 15, 1),
    sample(view, 10.008, 20, 2),
    sample(view, 10.012, 25, 3),
  ];
  pen.phase = UITouchPhaseMoved;
  pen.timestamp = 10.012;
  pen.position = CGPointMake(25, 20.5);
  pencil.move((UITouch *)pen, (UIEvent *)event, view, emit);
  require(events.size() == 5,
          "Every coalesced sample is emitted once, without duplicating the main touch");
  require(events[2].sample.time_ms == 1004 && events[3].sample.time_ms == 1008 &&
              events[4].sample.time_ms == 1012,
          "Coalesced samples retain their order and relative timing");
  require(near(events[2].sample.position.x, 15) && near(events[3].sample.tablet.Pressure, 0.5) &&
              near(events[4].sample.tablet.Pressure, 0.75),
          "Coalesced samples carry individual coordinates and pressure");
  event.samples = @[ sample(view, 10.008, 0, 1) ];
  pencil.move((UITouch *)pen, (UIEvent *)event, view, emit);
  require(events.size() == 5, "Stale samples cannot draw backwards");
  event.samples = @[];
  pen.force = 2;
  pencil.move((UITouch *)pen, (UIEvent *)event, view, emit);
  require(events.size() == 6 && near(events.back().sample.tablet.Pressure, 0.5),
          "Empty coalesced array falls back to the main touch");

  pen.timestamp = 10.020;
  pen.estimationUpdateIndex = @7;
  pen.estimatedPropertiesExpectingUpdates = UITouchPropertyForce;
  pencil.move((UITouch *)pen, nil, view, emit);
  PencilTestTouch *estimate = sample(view, 10.020, 25, 4);
  estimate.estimationUpdateIndex = @6;
  pencil.updateEstimate((UITouch *)estimate, view, 1040, emit);
  require(events.size() == 7, "Older estimates do not replay committed stroke positions");
  finger.estimationUpdateIndex = @7;
  pencil.updateEstimate((UITouch *)finger, view, 1040, emit);
  require(events.size() == 7, "Finger estimates cannot change Pencil pressure");
  estimate.estimationUpdateIndex = @7;
  pencil.updateEstimate((UITouch *)estimate, view, 1040, emit);
  require(events.size() == 8 && near(events.back().sample.tablet.Pressure, 1),
          "The latest active estimate can correct pressure");
  pencil.updateEstimate((UITouch *)estimate, view, 1041, emit);
  require(events.size() == 8, "Completed estimates are released");
  pen.timestamp = 10.032;
  pen.estimatedPropertiesExpectingUpdates = 0;
  pencil.move((UITouch *)pen, nil, view, emit);
  require(events.back().sample.time_ms >= 1040,
          "Event time remains monotonic after an estimate update");

  pen.phase = UITouchPhaseEnded;
  pen.timestamp = 10.048;
  pen.position = CGPointMake(35, 20.5);
  pencil.end((UITouch *)pen, nil, view, emit);
  require(!pencil.isActive() && events.back().type == GHOST_kEventButtonUp &&
              near(events.back().sample.tablet.Pressure, 0),
          "Lift emits one zero-pressure release");
  require(near(events[events.size() - 2].sample.position.x, 35),
          "Final contact position arrives before release");
  size_t finished = events.size();
  pencil.end((UITouch *)pen, nil, view, emit);
  pencil.cancel(1100, emit);
  pencil.updateEstimate((UITouch *)estimate, view, 1100, emit);
  require(events.size() == finished,
          "Late end, cancellation and estimates cannot revive a stroke");

  pen.phase = UITouchPhaseBegan;
  pen.timestamp = 20;
  require(pencil.begin((UITouch *)pen, view, 2000, emit), "A new stroke can start after lift");
  finished = events.size();
  pencil.cancel(2010, emit);
  require(events.size() == finished + 1 && events.back().type == GHOST_kEventButtonUp &&
              events.back().sample.tablet.Active == GHOST_kTabletModeStylus && !pencil.isActive(),
          "Cancellation releases the stylus without adding a fictional endpoint");

  __weak PencilTestTouch *weak_touch = nil;
  @autoreleasepool {
    PencilTestTouch *owned = sample(view, 30, 10, 1);
    owned.phase = UITouchPhaseBegan;
    weak_touch = owned;
    pencil.begin((UITouch *)owned, view, 3000, emit);
  }
  @autoreleasepool {
    /* Reading a weak reference temporarily retains/autoreleases it under MRC. */
    require(weak_touch != nil, "Active touch is retained until its stroke finishes");
  }
  finished = events.size();
  pencil.discard();
  require(weak_touch == nil && events.size() == finished,
          "Window teardown releases the touch without queuing events");
}

@interface PencilTestSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, retain) UIWindow *window;
@end
@implementation PencilTestSceneDelegate
- (void)scene:(UIScene *)scene
    willConnectToSession:(UISceneSession *)session
                 options:(UISceneConnectionOptions *)options
{
  self.window = [[[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene] autorelease];
  UIViewController *controller = [[[UIViewController alloc] init] autorelease];
  self.window.rootViewController = controller;
  [self.window makeKeyAndVisible];
  checks = [NSMutableArray array];
  NSMutableDictionary *result = [NSMutableDictionary dictionaryWithDictionary:@{
    @"status" : @"pass",
    @"checks" : checks,
  }];
  try {
    run_tests(controller.view);
  }
  catch (const std::exception &error) {
    result[@"status"] = @"fail";
    result[@"error"] = [NSString stringWithUTF8String:error.what()];
  }
  NSString *documents =
      NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
  NSData *json = [NSJSONSerialization dataWithJSONObject:result
                                                 options:NSJSONWritingPrettyPrinted
                                                   error:nil];
  [json writeToFile:[documents stringByAppendingPathComponent:@"pencil-test-result.json"]
         atomically:YES];
  NSLog(@"GHOST_IOS_PENCIL_TEST_%@: %lu checks %@",
        [result[@"status"] uppercaseString],
        (unsigned long)checks.count,
        result[@"error"] ?: @"");
}
@end

@interface PencilTestAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation PencilTestAppDelegate
@end

int main(int argc, char **argv)
{
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([PencilTestAppDelegate class]));
  }
}
