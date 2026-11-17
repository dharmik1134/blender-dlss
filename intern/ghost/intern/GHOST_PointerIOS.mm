/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "GHOST_PointerIOS.hh"

#include <cstring>

#import <QuartzCore/QuartzCore.h>

@implementation GHOSTPointerIOS
{
  __weak UIView *view_;
  UIPointerInteraction *interaction_;
  CALayer *cursor_;
  GHOST_TStandardCursor shape_;
  BOOL visible_, inside_, grab_hidden_;
  CGPoint location_, hot_spot_;
  CGSize pixels_;
}

- (instancetype)initWithView:(UIView *)view
{
  if ((self = [super init])) {
    view_ = view;
    visible_ = YES;
    shape_ = GHOST_kStandardCursorDefault;
    interaction_ = [[UIPointerInteraction alloc] initWithDelegate:self];
    [view addInteraction:interaction_];
    cursor_ = [CALayer layer];
    cursor_.name = @"GHOSTPointerCursor";
    cursor_.hidden = YES;
    cursor_.zPosition = 1000;
    cursor_.contentsGravity = kCAGravityResize;
    [view.layer addSublayer:cursor_];
  }
  return self;
}

- (void)dealloc
{
  [view_ removeInteraction:interaction_];
  [cursor_ removeFromSuperlayer];
}

+ (BOOL)hasShape:(GHOST_TStandardCursor)shape
{
  /* Returning NO requests Blender's existing SVG artwork for resize, hand, crosshair, tools,
   * busy, and other cursors, rather than silently displaying the default arrow. */
  return shape == GHOST_kStandardCursorDefault || shape == GHOST_kStandardCursorText;
}

- (void)setVisible:(BOOL)visible shape:(GHOST_TStandardCursor)shape
{
  if (visible_ == visible && shape_ == shape) {
    return;
  }
  visible_ = visible;
  shape_ = shape;
  [self refresh];
  [interaction_ invalidate];
}

- (BOOL)setBitmap:(const uint8_t *)bitmap
             mask:(const uint8_t *)mask
             size:(const int *)size
          hotSpot:(const int *)hotSpot
{
  if (!bitmap || !size || !hotSpot || size[0] <= 0 || size[1] <= 0 || size[0] > 512 ||
      size[1] > 512 || hotSpot[0] < 0 || hotSpot[0] >= size[0] || hotSpot[1] < 0 ||
      hotSpot[1] >= size[1])
  {
    return NO;
  }
  /* Own a copy; the window manager frees its bitmap immediately after this call. */
  NSMutableData *data = [NSMutableData dataWithLength:size_t(size[0]) * size[1] * 4];
  uint8_t *rgba = (uint8_t *)data.mutableBytes;
  if (mask) {
    const int stride = (size[0] + 7) / 8;
    for (int y = 0; y < size[1]; y++) {
      for (int x = 0; x < size[0]; x++) {
        const int byte = y * stride + x / 8, bit = 1 << (x % 8);
        uint8_t *pixel = rgba + (y * size[0] + x) * 4;
        pixel[0] = pixel[1] = pixel[2] = (bitmap[byte] & bit) ? 0 : 255;
        pixel[3] = (mask[byte] & bit) ? 255 : 0;
      }
    }
  }
  else {
    memcpy(rgba, bitmap, data.length);
  }
  CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
  CGColorSpaceRef colors = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGImageRef image = CGImageCreate(size[0],
                                   size[1],
                                   8,
                                   32,
                                   size[0] * 4,
                                   colors,
                                   CGBitmapInfo(kCGImageAlphaLast) | kCGBitmapByteOrder32Big,
                                   provider,
                                   nullptr,
                                   false,
                                   kCGRenderingIntentDefault);
  CGColorSpaceRelease(colors);
  CGDataProviderRelease(provider);
  if (!image) {
    return NO;
  }
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  cursor_.contents = (__bridge id)image;
  [CATransaction commit];
  CGImageRelease(image);
  pixels_ = CGSizeMake(size[0], size[1]);
  hot_spot_ = CGPointMake(hotSpot[0], hotSpot[1]);
  shape_ = GHOST_kStandardCursorCustom;
  [self refresh];
  [interaction_ invalidate];
  return YES;
}

- (void)setLocation:(CGPoint)location inside:(BOOL)inside
{
  location_ = location;
  inside_ = inside;
  [self refresh];
}

- (void)setGrabHidden:(BOOL)hidden
{
  grab_hidden_ = hidden;
  [self refresh];
  [interaction_ invalidate];
}

- (void)refresh
{
  const CGFloat scale = MAX(view_.contentScaleFactor, 1.0);
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  cursor_.contentsScale = scale;
  cursor_.frame = CGRectMake(location_.x - hot_spot_.x / scale,
                             location_.y - hot_spot_.y / scale,
                             pixels_.width / scale,
                             pixels_.height / scale);
  cursor_.hidden = !inside_ || !visible_ || grab_hidden_ ||
                   shape_ != GHOST_kStandardCursorCustom || !cursor_.contents;
  [CATransaction commit];
}

- (UIPointerRegion *)pointerInteraction:(UIPointerInteraction *)interaction
                       regionForRequest:(UIPointerRegionRequest *)request
                          defaultRegion:(UIPointerRegion *)defaultRegion
{
  /* Native text entry and controls embedded over the Metal view keep UIKit's own pointer. */
  if ([view_ hitTest:request.location withEvent:nil] != view_) {
    [self setLocation:request.location inside:NO];
    return nil;
  }
  [self setLocation:request.location inside:YES];
  return defaultRegion;
}

- (UIPointerStyle *)pointerInteraction:(UIPointerInteraction *)interaction
                        styleForRegion:(UIPointerRegion *)region
{
  if (!visible_ || grab_hidden_ || (shape_ == GHOST_kStandardCursorCustom && cursor_.contents)) {
    return [UIPointerStyle hiddenPointerStyle];
  }
  if (shape_ == GHOST_kStandardCursorText) {
    return [UIPointerStyle styleWithShape:[UIPointerShape beamWithPreferredLength:20
                                                                             axis:UIAxisVertical]
                          constrainedAxes:0];
  }
  return [UIPointerStyle systemPointerStyle];
}

- (void)pointerInteraction:(UIPointerInteraction *)interaction
           willEnterRegion:(UIPointerRegion *)region
                  animator:(id<UIPointerInteractionAnimating>)animator
{
  inside_ = YES;
  [self refresh];
}

- (void)pointerInteraction:(UIPointerInteraction *)interaction
            willExitRegion:(UIPointerRegion *)region
                  animator:(id<UIPointerInteractionAnimating>)animator
{
  /* No fade or delayed animation: a departed cursor must not remain on the canvas. */
  inside_ = NO;
  [self refresh];
}
@end
