/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Simulator-only inputs at the UIKit/GHOST boundary. Loaded by input_smoke_test.py;
 * this probe is never linked into Blender or included in a device build. */
#include "GHOST_Types.hh"

#include <cmath>
#include <string>

#import <MetalKit/MetalKit.h>
#import <UIKit/UIKit.h>

@interface UIWindow (GHOSTInputProbe)
- (BOOL)handlePress:(UIPress *)press down:(BOOL)down;
- (void)handlePointerTouches:(NSSet *)touches event:(UIEvent *)event;
- (void)handlePointerHover:(id)sender;
- (void)handlePointerScroll:(id)sender;
- (void)handlePointerZoom:(id)sender;
- (void)handlePointerRotate:(id)sender;
- (void)handlePan2f:(id)sender;
- (void)handleHover:(id)sender;
- (void)pointerDidDisconnect:(NSNotification *)notification;
- (void)resetKeyboardState;
- (void)resetInputState;
- (GHOST_TSuccess)popupOnscreenKeyboard:(const GHOST_KeyboardProperties &)properties;
- (GHOST_TSuccess)hideOnscreenKeyboard;
- (UITextField *)getUITextField;
- (const char *)getLastKeyboardString;
@end

@interface GHOSTInputProbeKey : NSObject
@property(nonatomic) UIKeyboardHIDUsage keyCode;
@property(nonatomic, copy) NSString *characters, *charactersIgnoringModifiers;
@property(nonatomic) UIKeyModifierFlags modifierFlags;
@end
@implementation GHOSTInputProbeKey
@end
@interface GHOSTInputProbePress : NSObject
@property(nonatomic, strong) GHOSTInputProbeKey *key;
@end
@implementation GHOSTInputProbePress
@end
@interface GHOSTInputProbeEvent : NSObject
@property(nonatomic) UIEventType type;
@property(nonatomic) UIKeyModifierFlags modifierFlags;
@property(nonatomic) UIEventButtonMask buttonMask;
@end
@implementation GHOSTInputProbeEvent
@end
@interface GHOSTInputProbeTouch : NSObject
@property(nonatomic) UITouchType type;
@property(nonatomic) UITouchPhase phase;
@property(nonatomic, strong) UIView *view;
@property(nonatomic) CGPoint point;
@end
@implementation GHOSTInputProbeTouch
- (CGPoint)locationInView:(UIView *)view
{
  return self.point;
}
@end
@interface GHOSTInputProbeGesture : NSObject
@property(nonatomic) UIGestureRecognizerState state;
@property(nonatomic) UIKeyModifierFlags modifierFlags;
@property(nonatomic) UIScrollTypeMask allowedScrollTypesMask;
@property(nonatomic) CGPoint point, translation;
@property(nonatomic) CGFloat scale, rotation;
@property(nonatomic) NSUInteger numberOfTouches;
@end
@implementation GHOSTInputProbeGesture
- (CGPoint)getScaledTouchPoint:(void *)window
{
  return self.point;
}
- (CGPoint)getScaledTranslation:(void *)window
{
  return self.translation;
}
- (CGPoint)getRelativeTranslation:(CGPoint)translation
{
  /* Direct navigation probes send one beginning sample followed by an end. */
  return translation;
}
- (void)setCachedTranslation:(CGPoint)translation
{
}
- (void)setTranslation:(CGPoint)translation inView:(UIView *)view
{
  self.translation = translation;
}
- (CGFloat)altitudeAngle
{
  return M_PI / 2;
}
- (CGFloat)azimuthAngleInView:(UIView *)view
{
  return 0;
}
@end

static MTKView *find_surface(UIView *view)
{
  if ([view isKindOfClass:MTKView.class]) {
    return (MTKView *)view;
  }
  for (UIView *child in view.subviews) {
    if (MTKView *surface = find_surface(child)) {
      return surface;
    }
  }
  return nil;
}

static UIPress *make_press(unsigned usage,
                           NSString *characters,
                           NSString *base,
                           UIKeyModifierFlags flags)
{
  GHOSTInputProbePress *press = [GHOSTInputProbePress new];
  press.key = [GHOSTInputProbeKey new];
  press.key.keyCode = UIKeyboardHIDUsage(usage);
  press.key.characters = characters;
  press.key.charactersIgnoringModifiers = base;
  press.key.modifierFlags = flags;
  return (UIPress *)press;
}

static void key(UIWindow *window,
                unsigned usage,
                BOOL down,
                UIKeyModifierFlags flags = 0,
                NSString *characters = @"",
                NSString *base = @"")
{
  GHOSTInputProbeEvent *event = [GHOSTInputProbeEvent new];
  event.modifierFlags = flags;
  NSSet *presses = [NSSet setWithObject:make_press(usage, characters, base, flags)];
  if (down) {
    [window pressesBegan:presses withEvent:(UIPressesEvent *)event];
  }
  else {
    [window pressesEnded:presses withEvent:(UIPressesEvent *)event];
  }
}

static void buttons(UIWindow *window,
                    MTKView *view,
                    UIEventButtonMask mask,
                    UITouchPhase phase,
                    UIKeyModifierFlags flags = 0,
                    CGPoint location = CGPointMake(0.5, 0.5),
                    UIView *target = nil)
{
  GHOSTInputProbeTouch *touch = [GHOSTInputProbeTouch new];
  touch.type = UITouchTypeIndirectPointer;
  touch.phase = phase;
  touch.view = target ? target : view;
  touch.point = CGPointMake(view.bounds.size.width * location.x,
                            view.bounds.size.height * location.y);
  GHOSTInputProbeEvent *event = [GHOSTInputProbeEvent new];
  event.buttonMask = mask;
  event.modifierFlags = flags;
  [window handlePointerTouches:[NSSet setWithObject:touch] event:(UIEvent *)event];
}

static NSDictionary *run_step(int step)
{
  UIWindow *window = nil;
  for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
    if (![scene isKindOfClass:UIWindowScene.class]) {
      continue;
    }
    for (UIWindow *candidate in ((UIWindowScene *)scene).windows) {
      if (candidate.isKeyWindow && [candidate isKindOfClass:NSClassFromString(@"GHOSTUIWindow")]) {
        window = candidate;
      }
    }
  }
  MTKView *view = find_surface(window.rootViewController.view);
  if (!window || !view) {
    return @{@"error" : @"No active GHOST window and Metal view"};
  }
  GHOSTInputProbeGesture *gesture = [GHOSTInputProbeGesture new];
  gesture.point = CGPointMake(view.drawableSize.width / 2, view.drawableSize.height / 2);
  gesture.state = UIGestureRecognizerStateBegan;
  gesture.allowedScrollTypesMask = UIScrollTypeMaskContinuous;
  gesture.scale = 1;
  NSMutableDictionary *result = [NSMutableDictionary dictionaryWithDictionary:@{
    @"expected_x" : @(gesture.point.x),
    @"expected_y" : @(gesture.point.y),
    @"touches" : @(gesture.numberOfTouches),
    @"step" : @(step)
  }];
  const UIKeyModifierFlags shift = UIKeyModifierShift, control = UIKeyModifierControl;
  if (step >= 200 && step < 216) {
    /* Compare the same right/left/down/up motion from direct two-finger input and a
     * touchless trackpad, through the actual navigation operators in Blender. */
    const int index = step - 200;
    const CGPoint directions[] = {{40, 0}, {-40, 0}, {0, 40}, {0, -40}};
    gesture.translation = directions[(index / 2) % 4];
    gesture.modifierFlags = index >= 8 ? shift : 0;
    gesture.numberOfTouches = index % 2 == 0 ? 2 : 0;
    result[@"touches"] = @(gesture.numberOfTouches);
    [window resetKeyboardState];
    if (gesture.modifierFlags) {
      key(window, 0xe1, YES, shift);
    }
    if (index % 2 == 0) {
      [window handlePan2f:gesture];
      gesture.state = UIGestureRecognizerStateEnded;
      [window handlePan2f:gesture];
    }
    else {
      [window handlePointerScroll:gesture];
      gesture.state = UIGestureRecognizerStateEnded;
      [window handlePointerScroll:gesture];
    }
    return result;
  }
  switch (step) {
    case 0:
      [window resetInputState];
      [window handlePointerHover:gesture];
      break;
    case 1:
      key(window, 0xe5, YES, shift);
      key(window, 0xe1, YES, shift);
      key(window, 0x04, YES, shift, @"A", @"a");
      key(window, 0x04, NO, shift);
      break;
    case 2:
      key(window, 0xe1, NO, shift);
      key(window, 0x05, YES, shift, @"B", @"b");
      key(window, 0x05, NO, shift);
      break;
    case 3:
      key(window, 0xe5, NO);
      /* A QWERTZ layout maps physical Y to Z. Release must use the press-time identity. */
      key(window, 0x1c, YES, 0, @"z", @"z");
      break;
    case 4:
      /* Deliver the repeat in the next run loop; Blender intentionally coalesces repeats
       * already queued behind their original press. */
      key(window, 0x1c, YES, 0, @"z", @"z");
      key(window, 0x1c, NO, 0, @"y", @"y");
      key(window, 0xe4, YES, control);
      key(window, 0x1b, YES, control, @"x", @"x");
      key(window, 0x1b, NO, control);
      key(window, 0xe4, NO);
      key(window, 0xe7, YES, UIKeyModifierCommand);
      key(window, 0x06, YES, UIKeyModifierCommand, @"c", @"c");
      key(window, 0x06, NO, UIKeyModifierCommand);
      key(window, 0xe7, NO);
      key(window, 0xe6, YES, UIKeyModifierAlternate);
      key(window, 0x08, YES, UIKeyModifierAlternate, @"é", @"e");
      key(window, 0x08, NO, UIKeyModifierAlternate);
      key(window, 0xe6, NO);
      break;
    case 5:
      for (unsigned usage : {0x29, 0x2b, 0x50, 0x3a, 0x59, 0x58}) {
        key(window, usage, YES);
        key(window, usage, NO);
      }
      key(window, 0x04, YES, 0, @"中", @"a");
      key(window, 0x04, NO);
      break;
    case 6:
      buttons(window, view, 31, UITouchPhaseBegan);
      buttons(window, view, 30, UITouchPhaseMoved);
      break;
    case 7:
      buttons(window, view, 30, UITouchPhaseCancelled);
      break;
    case 8:
      key(window, 0xe4, YES, control);
      key(window, 0x0a, YES, control, @"g", @"g");
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseBegan, control);
      [window pointerDidDisconnect:nil];
      break;
    case 9:
      [window resetKeyboardState];
      break;
    case 10:
      for (int index = 0; index < 4; index++) {
        gesture.state = index == 0 ? UIGestureRecognizerStateBegan :
                        index == 3 ? UIGestureRecognizerStateEnded :
                                     UIGestureRecognizerStateChanged;
        gesture.translation = CGPointMake(index == 3 ? 2 : 0.4, index == 3 ? -2 : -0.4);
        [window handlePointerScroll:gesture];
      }
      gesture.state = UIGestureRecognizerStateBegan;
      gesture.allowedScrollTypesMask = UIScrollTypeMaskDiscrete;
      gesture.translation = CGPointMake(1, -1);
      [window handlePointerScroll:gesture];
      break;
    case 11:
      gesture.scale = 1.1;
      [window handlePointerZoom:gesture];
      gesture.state = UIGestureRecognizerStateEnded;
      gesture.scale = 1.2;
      [window handlePointerZoom:gesture];
      gesture.state = UIGestureRecognizerStateBegan;
      gesture.rotation = 0.1;
      [window handlePointerRotate:gesture];
      gesture.state = UIGestureRecognizerStateEnded;
      gesture.rotation = 0.2;
      [window handlePointerRotate:gesture];
      break;
    case 12:
      gesture.scale = NAN;
      [window handlePointerZoom:gesture];
      gesture.scale = 0;
      [window handlePointerZoom:gesture];
      gesture.scale = -1;
      [window handlePointerZoom:gesture];
      gesture.scale = 1.05;
      [window handlePointerZoom:gesture];
      gesture.rotation = NAN;
      [window handlePointerRotate:gesture];
      gesture.rotation = 0.05;
      [window handlePointerRotate:gesture];
      gesture.translation = CGPointMake(NAN, INFINITY);
      [window handlePointerScroll:gesture];
      gesture.translation = CGPointMake(3, -3);
      [window handlePointerScroll:gesture];
      break;
    case 13:
      key(window, 0xe1, YES, shift);
      key(window, 0x13, YES, shift, @"P", @"p");
      buttons(window, view, 1, UITouchPhaseBegan, shift);
      [window resetInputState];
      break;
    case 14:
      key(window, 0xe4, YES, control);
      key(window, 0xe5, YES, control | shift);
      key(window, 0x41, YES, control | shift);
      key(window, 0x41, NO, control | shift);
      break;
    case 15:
      [window resetKeyboardState];
      break;
    case 16: {
      GHOST_KeyboardProperties properties = {};
      properties.font_size = 24;
      properties.font_color[3] = 1;
      properties.text_box_origin[0] = properties.text_box_origin[1] = 100;
      properties.text_box_size[0] = 400;
      properties.text_box_size[1] = 50;
      properties.text_string = "Initial";
      [window popupOnscreenKeyboard:properties];
      result[@"native_text_focus"] = @([window getUITextField].isFirstResponder);
      result[@"native_key_pass_through"] = @(![window handlePress:make_press(0x04, @"a", @"a", 0)
                                                             down:YES]);
      [window getUITextField].text = @"";
      result[@"empty_text"] = @([window getLastKeyboardString]);
      @autoreleasepool {
        [window getUITextField].text = [@"组合输入 é " stringByAppendingFormat:@"%d", 123];
        [window hideOnscreenKeyboard];
      }
      result[@"committed_text"] = @([window getLastKeyboardString]);
      break;
    }
    case 17:
      /* iPadOS includes the released button in touchesEnded's mask. Test actual releases,
       * not just the cancellation/reset paths, which can conceal stuck buttons. */
      for (int button = 1; button <= 5; button++) {
        const UIEventButtonMask mask = UIEventButtonMaskForButtonNumber(button);
        buttons(window, view, mask, UITouchPhaseBegan);
        buttons(window, view, mask, UITouchPhaseEnded);
      }
      break;
    case 18:
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseBegan);
      buttons(
          window, view, UIEventButtonMaskSecondary, UITouchPhaseMoved, 0, CGPointMake(0.6, 0.6));
      buttons(
          window, view, UIEventButtonMaskSecondary, UITouchPhaseEnded, 0, CGPointMake(0.6, 0.6));
      buttons(
          window, view, UIEventButtonMaskSecondary, UITouchPhaseBegan, 0, CGPointMake(0.6, 0.6));
      buttons(
          window, view, UIEventButtonMaskSecondary, UITouchPhaseEnded, 0, CGPointMake(0.6, 0.6));
      result[@"drag_x"] = @(view.drawableSize.width * 0.6);
      result[@"drag_y"] = @(view.drawableSize.height * 0.4 - 1);
      break;
    case 19:
      buttons(window, view, UIEventButtonMaskPrimary, UITouchPhaseBegan);
      buttons(
          window, view, UIEventButtonMaskPrimary | UIEventButtonMaskSecondary, UITouchPhaseMoved);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseEnded);
      buttons(window, view, UIEventButtonMaskPrimary, UITouchPhaseMoved, 0, CGPointMake(0.7, 0.5));
      buttons(window, view, UIEventButtonMaskPrimary, UITouchPhaseEnded);
      break;
    case 20:
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseBegan);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseCancelled);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseMoved);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseStationary);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseEnded);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseBegan);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseEnded);
      break;
    case 21: {
      UIButton *control_view = [UIButton buttonWithType:UIButtonTypeSystem];
      control_view.frame = CGRectMake(10, 10, 60, 40);
      [view addSubview:control_view];
      buttons(window,
              view,
              UIEventButtonMaskSecondary,
              UITouchPhaseBegan,
              0,
              CGPointMake(0.5, 0.5),
              control_view);
      buttons(window,
              view,
              UIEventButtonMaskSecondary,
              UITouchPhaseEnded,
              0,
              CGPointMake(0.5, 0.5),
              control_view);
      GHOSTInputProbeTouch *touch = [GHOSTInputProbeTouch new];
      touch.view = control_view;
      touch.type = UITouchTypeIndirectPointer;
      id<UIGestureRecognizerDelegate> delegate = (id)window;
      result[@"native_control_owns_touch"] = @(![delegate
           gestureRecognizer:view.gestureRecognizers.firstObject
          shouldReceiveTouch:(UITouch *)touch]);
      [control_view removeFromSuperview];
      break;
    }
    case 22: {
      id<UIGestureRecognizerDelegate> delegate = (id)window;
      UIGestureRecognizer *direct_zoom = [window valueForKey:@"zoom_gesture_recognizer"];
      UIGestureRecognizer *zoom = [window valueForKey:@"pointer_zoom_gesture_recognizer"];
      UIGestureRecognizer *rotate = [window valueForKey:@"pointer_rotate_gesture_recognizer"];
      UIGestureRecognizer *scroll = [window valueForKey:@"pointer_scroll_gesture_recognizer"];
      UIGestureRecognizer *wheel = [window valueForKey:@"pointer_wheel_gesture_recognizer"];
      UIGestureRecognizer *hover = [window valueForKey:@"pointer_hover_gesture_recognizer"];
      GHOSTInputProbeEvent *event = [GHOSTInputProbeEvent new];
      event.type = UIEventTypeTransform;
      result[@"trackpad_transform_routing"] = @(
          ![delegate gestureRecognizer:direct_zoom shouldReceiveEvent:(UIEvent *)event] &&
          [delegate gestureRecognizer:zoom shouldReceiveEvent:(UIEvent *)event] &&
          [delegate gestureRecognizer:rotate shouldReceiveEvent:(UIEvent *)event] &&
          ![delegate gestureRecognizer:scroll shouldReceiveEvent:(UIEvent *)event]);
      event.type = UIEventTypeTouches;
      result[@"finger_pinch_routing"] = @(
          [delegate gestureRecognizer:direct_zoom shouldReceiveEvent:(UIEvent *)event] &&
          ![delegate gestureRecognizer:zoom shouldReceiveEvent:(UIEvent *)event] &&
          ![delegate gestureRecognizer:rotate shouldReceiveEvent:(UIEvent *)event]);
      event.type = UIEventTypeScroll;
      result[@"scroll_routing"] = @(
          [delegate gestureRecognizer:scroll shouldReceiveEvent:(UIEvent *)event] &&
          [delegate gestureRecognizer:wheel shouldReceiveEvent:(UIEvent *)event] &&
          ![delegate gestureRecognizer:direct_zoom shouldReceiveEvent:(UIEvent *)event]);
      result[@"wheel_hover_simultaneous"] = @([delegate gestureRecognizer:wheel
                       shouldRecognizeSimultaneouslyWithGestureRecognizer:hover]);
      break;
    }
    case 23:
      buttons(window, view, UIEventButtonMaskForButtonNumber(3), UITouchPhaseBegan);
      [window resetInputState];
      buttons(window, view, UIEventButtonMaskForButtonNumber(3), UITouchPhaseMoved);
      buttons(window, view, UIEventButtonMaskForButtonNumber(3), UITouchPhaseEnded);
      break;
    case 24:
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseBegan, control | shift);
      buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseEnded, control | shift);
      [window resetKeyboardState];
      break;
    case 25:
      buttons(window,
              view,
              UIEventButtonMaskSecondary,
              UITouchPhaseBegan,
              control | UIKeyModifierAlternate,
              CGPointMake(0.8, 0.5));
      buttons(window,
              view,
              UIEventButtonMaskSecondary,
              UITouchPhaseEnded,
              control | UIKeyModifierAlternate,
              CGPointMake(0.8, 0.5));
      break;
    case 26:
      [window resetKeyboardState];
      break;
    case 27:
      for (int click = 0; click < 2; click++) {
        buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseBegan,
                control | UIKeyModifierAlternate,
                CGPointMake(0.45, 0.45));
        buttons(window, view, UIEventButtonMaskSecondary, UITouchPhaseEnded,
                control | UIKeyModifierAlternate,
                CGPointMake(0.45, 0.45));
      }
      break;
    case 101:
      [window handleHover:gesture];
      break;
    default:
      [window handlePointerHover:gesture];
      break;
  }
  for (CALayer *layer in view.layer.sublayers) {
    if (![layer.name isEqual:@"GHOSTPointerCursor"]) {
      continue;
    }
    CGImageRef image = (__bridge CGImageRef)layer.contents;
    uint64_t digest = 14695981039346656037ull;
    if (image) {
      NSData *data = CFBridgingRelease(CGDataProviderCopyData(CGImageGetDataProvider(image)));
      for (NSUInteger i = 0; i < data.length; i++) {
        digest = (digest ^ ((const uint8_t *)data.bytes)[i]) * 1099511628211ull;
      }
    }
    result[@"cursor_hidden"] = @(layer.hidden);
    result[@"cursor_width"] = @(image ? CGImageGetWidth(image) : 0);
    result[@"cursor_hash"] = [NSString stringWithFormat:@"%llx", (unsigned long long)digest];
    result[@"cursor_frame"] = NSStringFromCGRect(layer.frame);
  }
  return result;
}

extern "C" __attribute__((visibility("default"))) const char *ghost_ios_input_probe(int step)
{
  static std::string json;
  @autoreleasepool {
    @try
    {
      NSDictionary *result = NSThread.isMainThread ? run_step(step) :
                                                     @{@"error" : @"Main thread required"};
      NSData *data = [NSJSONSerialization dataWithJSONObject:result options:0 error:nil];
      json.assign((const char *)data.bytes, data.length);
    }
    @catch (NSException *error)
    {
      NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"error" : error.reason}
                                                     options:0
                                                       error:nil];
      json.assign((const char *)data.bytes, data.length);
    }
  }
  return json.c_str();
}
