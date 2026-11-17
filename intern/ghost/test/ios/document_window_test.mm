/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Simulator-only helper: deliver a sandbox fixture through the actual picker delegate. No private
 * UIKit event injection or permission override is used in the Blender application. */
#import <UIKit/UIKit.h>

/* Controlled delivery to the public scene delegate entry point. The production delegate only
 * consumes URL; this does not emulate a File Provider or confer any permission. */
@interface DocumentURLContext : NSObject
@property(nonatomic, strong) NSURL *URL;
@end
@implementation DocumentURLContext
@end

extern "C" __attribute__((visibility("default"))) int ghost_ios_document_open(const char *path)
{
  if (!NSThread.isMainThread || !path) {
    return 0;
  }
  for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
    if ([scene.delegate respondsToSelector:@selector(scene:openURLContexts:)]) {
      DocumentURLContext *context = [DocumentURLContext new];
      context.URL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
      [scene.delegate scene:scene
            openURLContexts:(NSSet<UIOpenURLContext *> *)[NSSet setWithObject:context]];
      return 1;
    }
  }
  return 0;
}

extern "C" __attribute__((visibility("default"))) int ghost_ios_document_pick(const char *path)
{
  if (!NSThread.isMainThread) {
    return 0;
  }
  for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
    if (![scene isKindOfClass:UIWindowScene.class]) {
      continue;
    }
    for (UIWindow *window in ((UIWindowScene *)scene).windows) {
      UIViewController *controller = window.rootViewController;
      while (controller && ![controller isKindOfClass:UIDocumentPickerViewController.class]) {
        controller = controller.presentedViewController;
      }
      if (controller) {
        UIDocumentPickerViewController *picker = (UIDocumentPickerViewController *)controller;
        if (path) {
          NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
          [picker.delegate documentPicker:picker didPickDocumentsAtURLs:@[ url ]];
        }
        else {
          [picker.delegate documentPickerWasCancelled:picker];
        }
        [picker dismissViewControllerAnimated:NO completion:nil];
        return 1;
      }
    }
  }
  return 0;
}
