/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "GHOST_PointerIOS.hh"

#include <stdexcept>
#include <vector>

static NSMutableArray *checks;

@interface PointerTestAnimator : NSObject <UIPointerInteractionAnimating>
@end
@implementation PointerTestAnimator
- (void)addAnimations:(void (^)(void))animations
{
  animations();
}
- (void)addCompletion:(void (^)(BOOL))completion
{
  completion(YES);
}
@end

@interface PointerTestRequest : NSObject
@property(nonatomic) CGPoint location;
@end
@implementation PointerTestRequest
@end

static void require(bool condition, const char *message)
{
  if (!condition) {
    throw std::runtime_error(message);
  }
  [checks addObject:@(message)];
}

static void run_tests(UIView *view)
{
  const NSUInteger original_interactions = view.interactions.count;
  GHOSTPointerIOS *pointer = [[GHOSTPointerIOS alloc] initWithView:view];
  UIPointerInteraction *interaction = (UIPointerInteraction *)view.interactions.lastObject;
  UIPointerRegion *region = [UIPointerRegion regionWithRect:view.bounds identifier:@"test"];
  PointerTestAnimator *animator = [PointerTestAnimator new];
  require(view.interactions.count == original_interactions + 1,
          "Production pointer interaction attaches to its content view");
  CALayer *layer = nil;
  for (CALayer *candidate in view.layer.sublayers) {
    if ([candidate.name isEqual:@"GHOSTPointerCursor"]) {
      layer = candidate;
    }
  }
  require(layer != nil && layer.hidden, "Custom cursor layer starts hidden");
  require([GHOSTPointerIOS hasShape:GHOST_kStandardCursorDefault] &&
              [GHOSTPointerIOS hasShape:GHOST_kStandardCursorText],
          "System arrow and text beam use native pointer styles");
  require(![GHOSTPointerIOS hasShape:GHOST_kStandardCursorHandOpen] &&
              ![GHOSTPointerIOS hasShape:GHOST_kStandardCursorHorizontalSplit] &&
              ![GHOSTPointerIOS hasShape:GHOST_kStandardCursorCrosshair],
          "Unsupported native shapes request Blender artwork instead of a misleading arrow");
  const int size[] = {16, 12}, hotspot[] = {4, 6};
  std::vector<uint8_t> rgba(16 * 12 * 4, 0);
  rgba[0] = 200;
  rgba[3] = 255;
  require([pointer setBitmap:rgba.data() mask:nullptr size:size hotSpot:hotspot],
          "RGBA cursor accepts a non-central hot spot");
  [pointer setLocation:CGPointMake(100, 80) inside:YES];
  const CGFloat scale = view.contentScaleFactor;
  require(!layer.hidden && layer.frame.origin.x == 100 - 4 / scale &&
              layer.frame.origin.y == 80 - 6 / scale && layer.frame.size.width == 16 / scale,
          "Hot spot and image dimensions convert pixels to UIKit points together");
  rgba[0] = 0;
  CGImageRef image = (__bridge CGImageRef)layer.contents;
  NSData *copied = CFBridgingRelease(CGDataProviderCopyData(CGImageGetDataProvider(image)));
  require(((const uint8_t *)copied.bytes)[0] == 200,
          "Cursor image owns its data after the caller changes or frees the bitmap");
  [pointer setVisible:NO shape:GHOST_kStandardCursorCustom];
  require(layer.hidden, "Blender can hide the pointer for painting or modal work");
  [pointer setVisible:YES shape:GHOST_kStandardCursorCustom];
  require(!layer.hidden, "Visibility changes apply without pointer movement");
  [pointer setVisible:YES shape:GHOST_kStandardCursorText];
  require(layer.hidden && [pointer pointerInteraction:interaction styleForRegion:region] != nil,
          "Text editing restores a native beam without a duplicate custom cursor");
  [pointer setVisible:YES shape:GHOST_kStandardCursorCustom];
  [pointer setLocation:CGPointZero inside:NO];
  require(layer.hidden, "Leaving the canvas hides the software cursor");
  [pointer pointerInteraction:interaction willEnterRegion:region animator:animator];
  require(!layer.hidden, "Region entry restores the cursor after a style invalidation");
  [pointer pointerInteraction:interaction willExitRegion:region animator:animator];
  require(layer.hidden, "Region exit removes the cursor immediately");
  UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
  button.frame = CGRectMake(60, 60, 100, 100);
  [view addSubview:button];
  PointerTestRequest *request = [PointerTestRequest new];
  request.location = CGPointMake(100, 100);
  require([pointer pointerInteraction:interaction
                     regionForRequest:(UIPointerRegionRequest *)request
                        defaultRegion:region] == nil &&
              layer.hidden,
          "Native controls retain UIKit's pointer and suppress Blender's overlay");
  [button removeFromSuperview];
  require([pointer pointerInteraction:interaction
                     regionForRequest:(UIPointerRegionRequest *)request
                        defaultRegion:region] == region &&
              !layer.hidden,
          "Returning to the canvas restores the custom cursor");
  const int bad_size[] = {-1, 12}, bad_hotspot[] = {16, 0};
  require(![pointer setBitmap:rgba.data() mask:nullptr size:bad_size hotSpot:hotspot] &&
              ![pointer setBitmap:rgba.data() mask:nullptr size:size hotSpot:bad_hotspot],
          "Invalid dimensions and hot spots cannot replace the live cursor");
  require(CGImageGetWidth((__bridge CGImageRef)layer.contents) == 16,
          "Rejected cursor data preserves the previous valid image");
  uint8_t bitmap[] = {1, 0}, mask[] = {3, 0};
  const int mono_size[] = {9, 1}, mono_hotspot[] = {0, 0};
  require([pointer setBitmap:bitmap mask:mask size:mono_size hotSpot:mono_hotspot],
          "Legacy monochrome cursor supports row widths not divisible by eight");
  image = (__bridge CGImageRef)layer.contents;
  copied = CFBridgingRelease(CGDataProviderCopyData(CGImageGetDataProvider(image)));
  const uint8_t *pixels = (const uint8_t *)copied.bytes;
  require(pixels[0] == 0 && pixels[3] == 255 && pixels[4] == 255 && pixels[7] == 255 &&
              pixels[11] == 0,
          "Legacy bitmap preserves black, white, and transparent pixels");
  [pointer setLocation:CGPointMake(20, 30) inside:YES];
  [pointer setGrabHidden:YES];
  require(layer.hidden, "A hidden grab suppresses the custom cursor");
  [pointer setGrabHidden:NO];
  require(!layer.hidden && layer.animationKeys.count == 0,
          "Cursor updates do not leave implicit layer animations or trails");
  pointer = nil;
  require(view.interactions.count == original_interactions && layer.superlayer == nil,
          "Destroying the pointer owner removes its interaction and layer");
}

@interface PointerTestScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end
@implementation PointerTestScene
- (void)scene:(UIScene *)scene
    willConnectToSession:(UISceneSession *)session
                 options:(UISceneConnectionOptions *)options
{
  self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
  self.window.rootViewController = [UIViewController new];
  self.window.rootViewController.view.backgroundColor = UIColor.darkGrayColor;
  [self.window makeKeyAndVisible];
}
- (void)sceneDidBecomeActive:(UIScene *)scene
{
  static bool started = false;
  if (started) {
    return;
  }
  started = true;
  checks = [NSMutableArray new];
  NSString *failure = @"";
  try {
    run_tests(self.window.rootViewController.view);
  }
  catch (const std::exception &error) {
    failure = @(error.what());
  }
  NSDictionary *result =
      @{@"status" : failure.length ? @"fail" : @"pass", @"checks" : checks, @"error" : failure};
  NSString *documents =
      NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
  [[NSJSONSerialization dataWithJSONObject:result options:NSJSONWritingPrettyPrinted error:nil]
      writeToFile:[documents stringByAppendingPathComponent:@"pointer-test-result.json"]
       atomically:YES];
  NSLog(@"GHOST_IOS_POINTER_TEST_%@ (%lu checks) %@",
        failure.length ? @"FAIL" : @"PASS",
        (unsigned long)checks.count,
        failure);
}
@end
@interface PointerTestApp : UIResponder <UIApplicationDelegate>
@end
@implementation PointerTestApp
@end
int main(int argc, char **argv)
{
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass(PointerTestApp.class));
  }
}
