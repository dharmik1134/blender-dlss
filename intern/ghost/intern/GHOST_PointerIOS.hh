/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "GHOST_Types.hh"
#import <UIKit/UIKit.h>

/** UIKit owns the system arrow and text beam. Blender's RGBA cursors preserve their exact
 * artwork and hot spot in a non-interactive layer, with the system pointer hidden in the region.
 * UIKit path shapes cannot represent arbitrary RGBA artwork and its hot spot. */
@interface GHOSTPointerIOS : NSObject <UIPointerInteractionDelegate>
- (instancetype)initWithView:(UIView *)view;
+ (BOOL)hasShape:(GHOST_TStandardCursor)shape;
- (void)setVisible:(BOOL)visible shape:(GHOST_TStandardCursor)shape;
- (BOOL)setBitmap:(const uint8_t *)bitmap
             mask:(const uint8_t *)mask
             size:(const int *)size
          hotSpot:(const int *)hotSpot;
/** View-local points, not drawable pixels. */
- (void)setLocation:(CGPoint)location inside:(BOOL)inside;
- (void)setGrabHidden:(BOOL)hidden;
- (void)refresh;
@end
