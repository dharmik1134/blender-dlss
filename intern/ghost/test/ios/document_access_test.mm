/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Real Foundation bookmarks, file coordination, persistence and UIKit presentation. Simulator
 * fixtures model an external provider with controlled NSURL scope results. This does not claim
 * to validate a physical device's sandbox or an iCloud/third-party provider. */
#include "GHOST_DocumentIOS.hh"

#import <UIKit/UIKit.h>
#import <objc/runtime.h>

#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

static NSMutableArray *checks;
static NSString *fixture;
static bool allow_scope = true;
static IMP original_start, original_stop;
static std::mutex scope_mutex;
static std::map<void *, int> scopes;
static int successful_starts = 0, stops = 0, unmatched_stops = 0;

static bool is_fixture(NSURL *url)
{
  /* CoreSimulator's coordinator may return /tmp for the host's /private/tmp fixture. Keep the
   * scope stub consistent even when the original URL no longer exists after a rename. */
  NSString *path = url.path;
  NSString *root = fixture;
  if ([path hasPrefix:@"/private/tmp/"]) {
    path = [path substringFromIndex:8];
  }
  if ([root hasPrefix:@"/private/tmp/"]) {
    root = [root substringFromIndex:8];
  }
  return [path hasPrefix:[root stringByAppendingString:@"/"]] || [path isEqual:root];
}

static bool same_path(NSURL *a, NSURL *b)
{
  return [a.URLByResolvingSymlinksInPath.path isEqual:b.URLByResolvingSymlinksInPath.path];
}

static BOOL scope_start(NSURL *url, SEL selector)
{
  if (!is_fixture(url)) {
    return ((BOOL (*)(id, SEL))original_start)(url, selector);
  }
  std::lock_guard lock(scope_mutex);
  if (allow_scope) {
    scopes[(__bridge void *)url]++;
    successful_starts++;
  }
  return allow_scope;
}

static void scope_stop(NSURL *url, SEL selector)
{
  if (!is_fixture(url)) {
    ((void (*)(id, SEL))original_stop)(url, selector);
    return;
  }
  std::lock_guard lock(scope_mutex);
  int &count = scopes[(__bridge void *)url];
  unmatched_stops += count <= 0;
  count--;
  stops++;
}

static void require(bool value, const char *name)
{
  if (!value) {
    throw std::runtime_error(name);
  }
  [checks addObject:@(name)];
}

static void run_tests(NSString *documents)
{
  using Manager = GHOST_DocumentIOS;
  NSURL *folder = [NSURL fileURLWithPath:[fixture stringByAppendingPathComponent:@"Project"]];
  NSURL *file = [folder URLByAppendingPathComponent:@"模型 test.txt"];
  NSURL *child = [folder URLByAppendingPathComponent:@"Textures/new.txt"];
  NSFileManager *fm = NSFileManager.defaultManager;
  require([fm fileExistsAtPath:file.path], "Host-created external fixture is available");
  NSString *store = [documents stringByAppendingPathComponent:@"FileAccess.plist"];
  [fm removeItemAtPath:store error:nil];
  std::string path, error;
  {
    Manager manager(store.UTF8String);
    require(manager.bookmarks().empty() && manager.storageError().empty(),
            "First launch needs no bookmark store");
    require(manager.isSandboxPath(documents.UTF8String),
            "Blender Documents needs no external permission");
    require(!manager.isSandboxPath(
                [NSHomeDirectory() stringByAppendingString:@"-other/file"].UTF8String),
            "Sandbox prefix collisions do not confer access");
    require(!manager.hasAccess(file.path.UTF8String), "A raw external path grants no access");
    require(!manager.grantDirectoryURL(
                (__bridge void *)[NSURL URLWithString:@"https://example.com/test"], path, error),
            "Non-file URLs cannot become directory grants");
    allow_scope = false;
    require(!manager.grantDirectoryURL((__bridge void *)folder, path, error) &&
                manager.bookmarks().empty(),
            "Denied URLs do not create grants");
    require(!Manager::importURL((__bridge void *)file, path, error),
            "Denied imports fail without opening a partial copy");
    allow_scope = true;
    require(!manager.grantDirectoryURL((__bridge void *)file, path, error),
            "Individual files cannot receive persistent editing permission");
    require(Manager::importURL((__bridge void *)file, path, error),
            "A single Unicode file imports into a durable local copy");
    const std::string imported = path;
    require(manager.isSandboxPath(path.c_str()) && path != file.path.UTF8String &&
                manager.bookmarks().empty() && !manager.hasAccess(file.path.UTF8String),
            "Import leaves the external source ungranted");
    require([[@"local edit" description] writeToFile:@(path.c_str())
                                          atomically:YES
                                            encoding:NSUTF8StringEncoding
                                               error:nil] &&
                [[NSString stringWithContentsOfURL:file encoding:NSUTF8StringEncoding
                                             error:nil] isEqual:@"fixture"],
            "Editing an imported copy preserves its source");
    require(Manager::importURL((__bridge void *)file, path, error) && path != imported,
            "Repeated imports never overwrite an existing copy");
    bool called = false;
    require(!manager.write(
                file.path.UTF8String,
                [&](const char *) {
                  called = true;
                  return true;
                },
                error) &&
                !called,
            "External writes require directory permission");
    require(!manager.read(
                file.path.UTF8String, [](const char *) { return true; }, error),
            "Import does not authorize subsequent reads of its external source");
    require(manager.grantDirectoryURL((__bridge void *)folder, path, error),
            "Folder selection grants in-place editing");
    std::string identifier = manager.bookmarks()[0].identifier;
    require(manager.grantDirectoryURL((__bridge void *)folder, path, error) &&
                manager.bookmarks().size() == 1 && manager.bookmarks()[0].identifier == identifier,
            "Reselecting a directory preserves its identity");
    require(manager.read(
                file.path.UTF8String,
                [&](const char *item) {
                  return [[NSString stringWithContentsOfFile:@(item)
                                                    encoding:NSUTF8StringEncoding
                                                       error:nil] isEqual:@"fixture"];
                },
                error),
            "Directory permission enables coordinated file reads");
    require(Manager::importURL((__bridge void *)file, path, error) &&
                path != file.path.UTF8String && manager.bookmarks().size() == 1,
            "Single-file import remains a copy even inside an authorized directory");
    require(manager.hasAccess(child.path.UTF8String) &&
                manager.hasDirectoryAccess(child.path.UTF8String),
            "Folder permission covers new files in nested directories");
    NSString *sibling = [fixture stringByAppendingPathComponent:@"Project-other/secret.txt"];
    require(!manager.hasAccess(sibling.UTF8String), "Folder prefix collision is rejected");
    require(!manager.hasAccess(
                [folder.path stringByAppendingPathComponent:@"../Project-other/secret.txt"]
                    .UTF8String),
            "Parent traversal cannot escape a directory grant");
    NSString *link = [folder.path stringByAppendingPathComponent:@"escape"];
    [fm removeItemAtPath:link error:nil];
    require([fm createSymbolicLinkAtPath:link
                     withDestinationPath:[fixture stringByAppendingPathComponent:@"Project-other"]
                                   error:nil] &&
                !manager.hasAccess([link stringByAppendingPathComponent:@"secret.txt"].UTF8String),
            "Symlinks cannot make an ungranted sibling appear authorized");
    require(manager.write(
                child.path.UTF8String,
                [&](const char *item) {
                  return [@"saved" writeToFile:@(item)
                                    atomically:YES
                                      encoding:NSUTF8StringEncoding
                                         error:nil];
                },
                error),
            "Coordinated directory write supports a new file and atomic temporary sibling");
    const NSUInteger presenters = NSFileCoordinator.filePresenters.count;
    NSString *cache_dir = [folder.path stringByAppendingPathComponent:@"New Cache/Frame"];
    require(manager.writeDirectory(
                cache_dir.UTF8String,
                [&](const char *directory) {
                  if (![fm createDirectoryAtPath:@(directory)
                          withIntermediateDirectories:YES
                                           attributes:nil
                                                error:nil])
                  {
                    return false;
                  }
                  NSString *cache_file = [@(directory)
                      stringByAppendingPathComponent:@"frame.bin"];
                  return manager.write(
                      cache_file.UTF8String,
                      [](const char *item) {
                        return [@"cache" writeToFile:@(item)
                                          atomically:YES
                                            encoding:NSUTF8StringEncoding
                                               error:nil];
                      },
                      error);
                },
                error),
            "Coordinated cache creation supports new directories and nested file writes");
    require(presenters >= 1, "External directories register file presenters");
    manager.setBackground(true);
    require(NSFileCoordinator.filePresenters.count == presenters - 1,
            "Backgrounding unregisters file presenters");
    manager.setBackground(false);
    require(NSFileCoordinator.filePresenters.count == presenters,
            "Foregrounding restores file presenters");

    NSURL *moving = [NSURL
        fileURLWithPath:[fixture stringByAppendingPathComponent:NSUUID.UUID.UUIDString]];
    NSURL *moved = [moving URLByAppendingPathExtension:@"moved"];
    require([fm createDirectoryAtURL:moving
                withIntermediateDirectories:NO
                                 attributes:nil
                                      error:nil] &&
                manager.grantDirectoryURL((__bridge void *)moving, path, error),
            "Move test begins with an authorized directory");
    id<NSFilePresenter> move_presenter = nil;
    for (id<NSFilePresenter> presenter in NSFileCoordinator.filePresenters) {
      if ([presenter.presentedItemURL.path isEqual:moving.path]) {
        move_presenter = presenter;
      }
    }
    NSFileCoordinator *mover = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
    __block BOOL did_move = NO;
    [mover coordinateWritingItemAtURL:moving
                              options:NSFileCoordinatorWritingForMoving
                     writingItemAtURL:moved
                              options:NSFileCoordinatorWritingForReplacing
                                error:nil
                           byAccessor:^(NSURL *source, NSURL *destination) {
                             [mover itemAtURL:source willMoveToURL:destination];
                             did_move = [fm moveItemAtURL:source toURL:destination error:nil];
                             if (did_move) {
                               [mover itemAtURL:source didMoveToURL:destination];
                             }
                           }];
    for (int i = 0; i < 100 && !same_path(move_presenter.presentedItemURL, moved); i++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(did_move && same_path(move_presenter.presentedItemURL, moved),
            "A real coordinated rename updates the registered file presenter");
    auto moved_bookmark = manager.bookmarks().back();
    require(same_path([NSURL fileURLWithPath:@(moved_bookmark.path.c_str())], moved) &&
                moved_bookmark.changed,
            "Moved file path and external-change status reach the bookmark list");
    {
      Manager restored_move(store.UTF8String);
      require(restored_move.hasAccess(moved.path.UTF8String),
              "The updated bookmark restores access at its new location");
    }
    require(manager.forgetBookmark(moved_bookmark.identifier.c_str(), error),
            "A moved bookmark can be forgotten");

    NSDictionary *saved = [NSDictionary dictionaryWithContentsOfFile:store];
    require([saved[@"version"] isEqual:@1] &&
                [saved[@"entries"][0][@"bookmark"] isKindOfClass:NSData.class],
            "Persistent store contains versioned bookmark data rather than path-only permissions");
    {
      Manager restored(store.UTF8String);
      require(restored.bookmarks().size() == 1 &&
                  restored.hasDirectoryAccess(child.path.UTF8String),
              "A new manager restores directory capabilities");
    }
    allow_scope = false;
    {
      Manager denied(store.UTF8String);
      require(denied.bookmarks().size() == 1 && !denied.bookmarks()[0].available &&
                  !denied.hasAccess(file.path.UTF8String),
              "Revoked permissions stay listed as unavailable and do not authorize paths");
    }
    allow_scope = true;
    identifier = manager.bookmarks()[0].identifier;
    require(manager.forgetBookmark(identifier.c_str(), error) &&
                !manager.hasAccess(file.path.UTF8String),
            "Forgetting the final folder grant releases its descendants");
    require([fm fileExistsAtPath:file.path],
            "Forgetting permissions never deletes the user's files");
    require(!manager.forgetBookmark(identifier.c_str(), error),
            "Expired permission identifiers fail cleanly");
  }

  NSString *bad = [documents stringByAppendingPathComponent:@"Damaged.plist"];
  [@"invalid plist" writeToFile:bad atomically:YES encoding:NSUTF8StringEncoding error:nil];
  {
    Manager damaged(bad.UTF8String);
    require(!damaged.storageError().empty() && damaged.bookmarks().empty(),
            "Corrupt stores produce a recoverable error");
    require([[NSString stringWithContentsOfFile:bad encoding:NSUTF8StringEncoding
                                          error:nil] isEqual:@"invalid plist"],
            "Corrupt store is preserved before the user reselects a resource");
    require(damaged.grantDirectoryURL((__bridge void *)folder, path, error),
            "Reselection recovers from a backed-up corrupt store");
  }
  NSString *not_directory = [documents stringByAppendingPathComponent:@"NotDirectory"];
  [@"file" writeToFile:not_directory atomically:YES encoding:NSUTF8StringEncoding error:nil];
  {
    Manager unwritable(
        [not_directory stringByAppendingPathComponent:@"FileAccess.plist"].UTF8String);
    require(!unwritable.grantDirectoryURL((__bridge void *)folder, path, error) &&
                unwritable.bookmarks().empty(),
            "Storage failure rolls back the new grant and reports an error");
  }
  require(
      successful_starts == stops && unmatched_stops == 0,
      "Every successful scope start stops on the same NSURL, including failures and replacements");
}

static void write_result(NSString *documents, NSString *failure = nil)
{
  NSDictionary *result = @{
    @"status" : failure ? @"fail" : @"pass",
    @"checks" : checks,
    @"error" : failure ?: @"",
    @"starts" : @(successful_starts),
    @"stops" : @(stops),
  };
  [[NSJSONSerialization dataWithJSONObject:result options:NSJSONWritingPrettyPrinted error:nil]
      writeToFile:[documents stringByAppendingPathComponent:@"document-test-result.json"]
       atomically:YES];
  NSLog(@"GHOST_IOS_DOCUMENT_TEST_%@: %lu checks %@",
        failure ? @"FAIL" : @"PASS",
        checks.count,
        failure ?: @"");
}

@interface DocumentTestSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end
@implementation DocumentTestSceneDelegate
- (void)scene:(UIScene *)scene
    willConnectToSession:(UISceneSession *)session
                 options:(UISceneConnectionOptions *)options
{
  self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
  self.window.rootViewController = [[UIViewController alloc] init];
  [self.window makeKeyAndVisible];
  checks = [NSMutableArray array];
  fixture = NSProcessInfo.processInfo.environment[@"GHOST_IOS_DOCUMENT_FIXTURE"];
  NSString *documents =
      NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    Method start = class_getInstanceMethod(NSURL.class,
                                           @selector(startAccessingSecurityScopedResource));
    Method stop = class_getInstanceMethod(NSURL.class,
                                          @selector(stopAccessingSecurityScopedResource));
    original_start = method_setImplementation(start, (IMP)scope_start);
    original_stop = method_setImplementation(stop, (IMP)scope_stop);
    @try
    {
      try {
        require(fixture != nil, "External fixture environment is configured");
        run_tests(documents);
        /* Exercise presentation and cancellation through the actual UIKit controller. */
        std::string error;
        auto &manager = GHOST_DocumentIOS::get();
        uint64_t request = manager.showPicker(
            GHOST_DocumentIOS::PickerMode::Folder, documents.UTF8String, error);
        require(request != 0, "An active iPad window presents a native folder picker");
        require(manager.showPicker(GHOST_DocumentIOS::PickerMode::Import, "", error) == 0,
                "Duplicate picker requests are rejected");
        require(manager.pickerResult(request).status == GHOST_DocumentIOS::Status::Pending,
                "Picker is asynchronous while the user chooses");
        manager.cancelPicker(request);
        require(manager.pickerResult(request).status == GHOST_DocumentIOS::Status::Error,
                "Cancellation invalidates the request without a stale selection");
        write_result(documents);
      }
      catch (const std::exception &error) {
        write_result(documents, @(error.what()));
      }
    }
    @catch (NSException *exception)
    {
      write_result(documents, exception.description);
    }
    method_setImplementation(start, original_start);
    method_setImplementation(stop, original_stop);
  });
}
@end

@interface DocumentTestAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation DocumentTestAppDelegate
@end

int main(int argc, char **argv)
{
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass(DocumentTestAppDelegate.class));
  }
}
