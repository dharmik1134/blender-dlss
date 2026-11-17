/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Standalone simulator integration test using the production context and real Metal drawables. */
#include "GHOST_ContextIOS.hh"

#include <memory>

#import <MetalKit/MetalKit.h>
#import <UIKit/UIKit.h>

static int presentations = 0;
static int completed_views = 0;
static id<MTLCommandQueue> present_queue = nil;

static void require(bool condition, const char *message)
{
  if (!condition) {
    NSLog(@"GHOST_IOS_METAL_TEST_FAIL: %s", message);
    abort();
  }
}

static void present(MTLRenderPassDescriptor *pass,
                    id<MTLRenderPipelineState> pipeline,
                    id<MTLTexture> texture,
                    id<CAMetalDrawable> drawable)
{
  id<MTLCommandBuffer> buffer = [present_queue commandBuffer];
  id<MTLRenderCommandEncoder> encoder = [buffer renderCommandEncoderWithDescriptor:pass];
  [encoder setRenderPipelineState:pipeline];
  [encoder setFragmentTexture:texture atIndex:0];
  [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [encoder endEncoding];
  [buffer presentDrawable:drawable];
  [buffer commit];
  [buffer waitUntilCompleted];
  require(buffer.status == MTLCommandBufferStatusCompleted, "Metal command buffer failed");
  presentations++;
}

/* Simulate transient drawable loss while retaining a real MTKView for successful frames. */
@interface TestMetalView : MTKView
@property(nonatomic) BOOL drawableUnavailable;
@end
@implementation TestMetalView
- (MTLRenderPassDescriptor *)currentRenderPassDescriptor
{
  return self.drawableUnavailable ? nil : [super currentRenderPassDescriptor];
}
@end

@interface MetalTestRenderer : NSObject <MTKViewDelegate>
{
  std::unique_ptr<GHOST_ContextIOS> context_;
  int frames_;
}
- (instancetype)initWithView:(TestMetalView *)view;
@end

@implementation MetalTestRenderer
- (instancetype)initWithView:(TestMetalView *)view
{
  self = [super init];
  if (self) {
    context_ = std::make_unique<GHOST_ContextIOS>(GHOST_ContextParams{}, view, view);
    require(context_->initializeDrawingContext() == GHOST_kSuccess, "Context initialization");
    require(context_->swapBufferRelease() == GHOST_kFailure, "Present outside draw callback");
  }
  return self;
}

- (void)drawInMTKView:(MTKView *)view
{
  TestMetalView *test_view = (TestMetalView *)view;
  require(context_->beginFrame(), "Begin frame");
  require(!context_->beginFrame(), "Reject a reentrant frame");
  const int previous_presentations = presentations;
  if (frames_ == 0) {
    require(context_->swapBufferRelease() == GHOST_kFailure, "Missing callback must be safe");
    context_->metalRegisterPresentCallback(present);
  }
  test_view.drawableUnavailable = YES;
  require(context_->swapBufferRelease() == GHOST_kFailure, "Unavailable drawable must retry");
  test_view.drawableUnavailable = NO;
  present_queue = (id<MTLCommandQueue>)context_->metalCommandQueue();
  require(context_->swapBufferRelease() == GHOST_kSuccess, "Present after drawable recovery");
  require(context_->swapBufferRelease() == GHOST_kFailure, "Reject duplicate present");
  require(presentations == previous_presentations + 1, "Exactly one submission per draw");
  context_->endFrame();
  require(context_->swapBufferRelease() == GHOST_kFailure, "Reject present after frame end");
  frames_++;
  if (frames_ == 30) {
    view.drawableSize = CGSizeMake(320, 240);
  }
  if (frames_ == 60) {
    view.paused = YES;
    completed_views++;
    if (completed_views == 2) {
      NSLog(@"GHOST_IOS_METAL_TEST_PASS: %d presentations, 2 views, resize and drawable recovery",
            presentations);
      NSString *documents = NSSearchPathForDirectoriesInDomains(
                                NSDocumentDirectory, NSUserDomainMask, YES)
                                .firstObject;
      [@"PASS\n" writeToFile:[documents stringByAppendingPathComponent:@"metal-test-result.txt"]
                  atomically:YES
                    encoding:NSUTF8StringEncoding
                       error:nil];
    }
  }
}

- (void)mtkView:(MTKView *)view drawableSizeWillChange:(CGSize)size
{
}
@end

@interface MetalTestSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, retain) UIWindow *window;
@property(nonatomic, retain) NSMutableArray *renderers;
@end

@implementation MetalTestSceneDelegate
- (void)scene:(UIScene *)scene
    willConnectToSession:(UISceneSession *)session
                 options:(UISceneConnectionOptions *)options
{
  /* No other contexts exist yet. The last owner must release the shared queue. */
  __weak id<MTLCommandQueue> released_queue = nil;
  @autoreleasepool {
    GHOST_ContextIOS temporary(GHOST_ContextParams{}, nil, nil);
    require(temporary.initializeDrawingContext() == GHOST_kSuccess, "Offscreen initialization");
    released_queue = (id<MTLCommandQueue>)temporary.metalCommandQueue();
    id<MTLCommandBuffer> buffer = [released_queue commandBuffer];
    [buffer commit];
    [buffer waitUntilCompleted];
  }
  require(released_queue == nil, "Last context must release its command queue");

  self.window = [[[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene] autorelease];
  UIViewController *controller = [[[UIViewController alloc] init] autorelease];
  self.window.rootViewController = controller;
  self.renderers = [NSMutableArray array];
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  for (int index = 0; index < 2; index++) {
    TestMetalView *view = [[[TestMetalView alloc]
        initWithFrame:CGRectMake(40, 80 + index * 300, 400, 260)
               device:device] autorelease];
    view.colorPixelFormat = MTLPixelFormatRGBA16Float;
    view.preferredFramesPerSecond = 30;
    MetalTestRenderer *renderer = [[[MetalTestRenderer alloc] initWithView:view] autorelease];
    [self.renderers addObject:renderer];
    view.delegate = renderer;
    [controller.view addSubview:view];
  }
  [device release];
  [self.window makeKeyAndVisible];
}
@end

@interface MetalTestAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation MetalTestAppDelegate
@end

int main(int argc, char **argv)
{
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass([MetalTestAppDelegate class]));
  }
}
