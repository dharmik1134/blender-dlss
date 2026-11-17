/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "GHOST_DocumentIOS.hh"

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <sys/stat.h>

using Document = GHOST_DocumentIOS;

static std::string utf8(NSString *string)
{
  return string.UTF8String ? string.UTF8String : "";
}

const char *GHOST_DocumentIOS::getSpecialDirectoryName(const char *path)
{
  std::string_view directory = path ? path : "";
  while (directory.ends_with('/')) {
    directory.remove_suffix(1);
  }
  if (directory == "/private/var/mobile/Library/Mobile Documents/com~apple~CloudDocs" ||
      directory == "/var/mobile/Library/Mobile Documents/com~apple~CloudDocs")
  {
    return "iCloud Drive";
  }
  return nullptr;
}

static std::string display_name(NSString *path, bool directory)
{
  if (directory) {
    if (const char *name = Document::getSpecialDirectoryName(path.UTF8String)) {
      return name;
    }
  }
  return utf8(path.lastPathComponent);
}

static NSString *canonical_path(NSURL *url)
{
  if (!url.isFileURL) {
    return nil;
  }
  /* Foundation can strip /private from existing paths but keep it for a new file. Resolve the
   * nearest existing ancestor with the same POSIX rules for both. A dangling/inaccessible symlink
   * must not turn into a lexical child of an authorized directory. */
  NSString *ancestor = url.path;
  NSMutableArray<NSString *> *missing = [NSMutableArray array];
  while (ancestor.length) {
    char *resolved = realpath(ancestor.fileSystemRepresentation, nullptr);
    if (resolved) {
      NSString *path = [NSFileManager.defaultManager
          stringWithFileSystemRepresentation:resolved
                                      length:strlen(resolved)];
      free(resolved);
      for (NSString *component in missing.reverseObjectEnumerator) {
        if ([component isEqualToString:@".."]) {
          path = path.stringByDeletingLastPathComponent;
        }
        else if (![component isEqualToString:@"."]) {
          path = [path stringByAppendingPathComponent:component];
        }
      }
      return path;
    }
    struct stat st;
    if (lstat(ancestor.fileSystemRepresentation, &st) == 0 || [ancestor isEqualToString:@"/"]) {
      return nil;
    }
    [missing addObject:ancestor.lastPathComponent];
    ancestor = ancestor.stringByDeletingLastPathComponent;
  }
  return nil;
}

static bool path_contains(NSString *directory, NSString *path)
{
  return directory && path &&
         ([directory isEqualToString:path] ||
          [path hasPrefix:[directory stringByAppendingString:@"/"]]);
}

static bool sandbox_url(NSURL *url)
{
  if (!url.isFileURL) {
    return false;
  }
  NSString *path = canonical_path(url);
  return path_contains(canonical_path([NSURL fileURLWithPath:NSHomeDirectory()]), path) ||
         path_contains(canonical_path(NSBundle.mainBundle.bundleURL), path) ||
         path_contains(canonical_path([NSURL fileURLWithPath:NSTemporaryDirectory()]), path);
}

/* Never use the main queue: a synchronous coordinated Blender read/write may be on that queue. */
@interface GHOST_IOSFilePresenter : NSObject <NSFilePresenter>
@property(atomic, copy) NSURL *presentedItemURL;
@property(nonatomic, strong) NSOperationQueue *presentedItemOperationQueue;
@property(atomic) BOOL changed;
@property(atomic) BOOL deleted;
@end

@implementation GHOST_IOSFilePresenter
- (instancetype)init
{
  if ((self = [super init])) {
    _presentedItemOperationQueue = [[NSOperationQueue alloc] init];
    _presentedItemOperationQueue.maxConcurrentOperationCount = 1;
  }
  return self;
}
- (void)presentedItemDidChange
{
  self.changed = YES;
}
- (void)presentedItemDidMoveToURL:(NSURL *)url
{
  self.presentedItemURL = url;
  self.changed = YES;
}
- (void)accommodatePresentedItemDeletionWithCompletionHandler:(void (^)(NSError *))completion
{
  self.deleted = YES;
  self.changed = YES;
  completion(nil);
}
- (void)presentedSubitemDidChangeAtURL:(NSURL *)url
{
  self.changed = YES;
}
- (void)presentedSubitemDidAppearAtURL:(NSURL *)url
{
  self.changed = YES;
}
- (void)presentedSubitemAtURL:(NSURL *)oldURL didMoveToURL:(NSURL *)newURL
{
  self.changed = YES;
}
@end

@interface GHOST_IOSDocumentPickerDelegate
    : NSObject <UIDocumentPickerDelegate, UIAdaptivePresentationControllerDelegate>
@property(nonatomic, copy) void (^selected)(NSURL *);
@property(nonatomic, copy) void (^cancelled)(void);
@end

@implementation GHOST_IOSDocumentPickerDelegate
- (void)documentPicker:(UIDocumentPickerViewController *)controller
    didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls
{
  if (urls.count == 1 && self.selected) {
    self.selected(urls.firstObject);
  }
  else if (self.cancelled) {
    self.cancelled();
  }
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller
{
  if (self.cancelled) {
    self.cancelled();
  }
}
- (void)presentationControllerDidDismiss:(UIPresentationController *)controller
{
  if (self.cancelled) {
    self.cancelled();
  }
}
@end

namespace {

struct Grant {
  Document::Bookmark info;
  NSData *data = nil;
  /* The very same URL that successfully started access must stop it. */
  NSURL *scope_url = nil;
  GHOST_IOSFilePresenter *presenter = nil;
  bool scoped = false;
  bool presenting = false;

  ~Grant()
  {
    setPresenting(false);
    if (scoped) {
      [scope_url stopAccessingSecurityScopedResource];
    }
  }

  void setPresenting(bool enable)
  {
    enable = enable && info.available && !sandbox_url(scope_url);
    if (enable != presenting) {
      if (enable) {
        [NSFileCoordinator addFilePresenter:presenter];
      }
      else {
        [NSFileCoordinator removeFilePresenter:presenter];
      }
      presenting = enable;
    }
  }

  NSURL *url() const
  {
    return presenter ? presenter.presentedItemURL : scope_url;
  }

  bool start(NSURL *url)
  {
    scope_url = url;
    scoped = [url startAccessingSecurityScopedResource];
    if (!scoped && !sandbox_url(url)) {
      info.error =
          "Access was denied. Select this item again in Files, or check Files and Folders "
          "in iPad Settings";
      return false;
    }
    presenter = [[GHOST_IOSFilePresenter alloc] init];
    presenter.presentedItemURL = url;
    info.available = true;
    info.path = utf8(url.path);
    info.name = display_name(url.path, info.directory);
    return true;
  }
};

struct Request {
  uint64_t identifier;
  Document::PickerMode mode;
  Document::Result result;
  UIDocumentPickerViewController *picker = nil;
  GHOST_IOSDocumentPickerDelegate *delegate = nil;
  bool processing = false;
};

struct State {
  std::recursive_mutex mutex;
  NSURL *store;
  std::vector<std::shared_ptr<Grant>> grants;
  std::shared_ptr<Request> request;
  uint64_t next_request = 1;
  std::string storage_error;
  bool preserve_store = false;
  bool background = false;

  bool save(std::string &error)
  {
    if (preserve_store) {
      error = storage_error;
      return false;
    }
    NSMutableArray *entries = [NSMutableArray array];
    for (const auto &grant : grants) {
      const auto &info = grant->info;
      [entries addObject:@{
        @"id" : @(info.identifier.c_str()),
        @"path" : @(info.path.c_str()),
        @"directory" : @(info.directory),
        @"bookmark" : grant->data,
      }];
    }
    NSError *ns_error = nil;
    NSData *data = [NSPropertyListSerialization
        dataWithPropertyList:@{
          @"version" : @1,
          @"entries" : entries,
        }
                      format:NSPropertyListBinaryFormat_v1_0
                     options:0
                       error:&ns_error];
    bool success = data &&
                   [NSFileManager.defaultManager
                              createDirectoryAtURL:store.URLByDeletingLastPathComponent
                       withIntermediateDirectories:YES
                                        attributes:nil
                                             error:&ns_error] &&
                   [data writeToURL:store options:NSDataWritingAtomic error:&ns_error];
    if (!success) {
      error = "Could not save file permissions: " + utf8(ns_error.localizedDescription);
      storage_error = error;
      return false;
    }
    /* These capabilities belong to this installation, not an iCloud/device backup. */
    [store setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
    [NSFileManager.defaultManager
        setAttributes:@{NSFileProtectionKey : NSFileProtectionCompleteUntilFirstUserAuthentication}
         ofItemAtPath:store.path
                error:nil];
    storage_error.clear();
    return true;
  }

  std::shared_ptr<Grant> find(NSURL *url, bool directory_only = false)
  {
    NSString *path = canonical_path(url);
    std::shared_ptr<Grant> best;
    for (const auto &grant : grants) {
      if (!grant->info.available || grant->presenter.deleted ||
          (directory_only && !grant->info.directory))
      {
        continue;
      }
      NSString *root = canonical_path(grant->url());
      if ((grant->info.directory ? path_contains(root, path) : [root isEqualToString:path]) &&
          (!best || root.length > canonical_path(best->url()).length))
      {
        best = grant;
      }
    }
    return best;
  }

  bool grant(NSURL *url, std::string &path, std::string &error)
  {
    if (!url.isFileURL) {
      error = "Files did not return a file URL";
      return false;
    }
    auto grant = std::make_shared<Grant>();
    grant->info.directory = true;
    grant->info.identifier = utf8(NSUUID.UUID.UUIDString);
    if (!grant->start(url)) {
      error = grant->info.error;
      return false;
    }
    NSError *ns_error = nil;
    __block NSNumber *is_directory = nil;
    __block NSError *resource_error = nil;
    NSFileCoordinator *coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
    [coordinator coordinateReadingItemAtURL:url
                                    options:0
                                      error:&ns_error
                                 byAccessor:^(NSURL *item) {
                                   [item getResourceValue:&is_directory
                                                   forKey:NSURLIsDirectoryKey
                                                    error:&resource_error];
                                 }];
    if (ns_error || resource_error || !is_directory.boolValue) {
      ns_error = ns_error ? ns_error : resource_error;
      error = ns_error ? utf8(ns_error.localizedDescription) :
                         "Select a folder to authorize in-place editing";
      return false;
    }
    /* On iOS minimal bookmarks preserve the implicit scope. WithSecurityScope is macOS-only. */
    grant->data = [url bookmarkDataWithOptions:NSURLBookmarkCreationMinimalBookmark
                includingResourceValuesForKeys:nil
                                 relativeToURL:nil
                                         error:&ns_error];
    if (!grant->data) {
      error = "Could not remember this permission: " + utf8(ns_error.localizedDescription);
      return false;
    }
    /* Provider work above must not hold the lock used by the main-thread result poll. */
    std::lock_guard lock(mutex);
    auto existing = std::find_if(grants.begin(), grants.end(), [&](const auto &item) {
      return [canonical_path(item->url()) isEqualToString:canonical_path(url)] ||
             item->info.path == grant->info.path;
    });
    auto previous = existing == grants.end() ? nullptr : *existing;
    if (previous) {
      grant->info.identifier = previous->info.identifier;
      *existing = grant;
    }
    else {
      if (grants.size() >= 64) {
        error = "64 file permissions are already saved. Forget an unused permission first";
        return false;
      }
      grants.push_back(grant);
    }
    if (!save(error)) {
      if (previous) {
        *existing = previous;
      }
      else {
        grants.pop_back();
      }
      return false;
    }
    grant->setPresenting(!background);
    path = grant->info.path;
    return true;
  }
};

static UIViewController *picker_presenter()
{
  for (UIScene *scene in UIApplication.sharedApplication.connectedScenes) {
    if (![scene isKindOfClass:UIWindowScene.class] ||
        scene.activationState != UISceneActivationStateForegroundActive)
    {
      continue;
    }
    for (UIWindow *window in ((UIWindowScene *)scene).windows) {
      if (window.isKeyWindow) {
        UIViewController *controller = window.rootViewController;
        while (controller.presentedViewController) {
          controller = controller.presentedViewController;
        }
        return controller;
      }
    }
  }
  return nil;
}

}  // namespace

struct GHOST_DocumentIOS::Impl {
  std::shared_ptr<State> state = std::make_shared<State>();
};

GHOST_DocumentIOS::GHOST_DocumentIOS(const char *store_path) : impl_(std::make_unique<Impl>())
{
  if (store_path) {
    impl_->state->store = [NSURL fileURLWithPath:@(store_path)];
  }
  else {
    NSURL *support = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory
                                                          inDomains:NSUserDomainMask]
                         .firstObject;
    impl_->state->store = [support URLByAppendingPathComponent:@"Blender/FileAccess.plist"];
  }
  std::string error;
  restoreBookmarks(error);
}

GHOST_DocumentIOS::~GHOST_DocumentIOS()
{
  auto state = impl_->state;
  if (state->request) {
    cancelPicker(state->request->identifier);
  }
  setBackground(true);
}

GHOST_DocumentIOS &GHOST_DocumentIOS::get()
{
  static GHOST_DocumentIOS documents;
  return documents;
}

bool GHOST_DocumentIOS::restoreBookmarks(std::string &error)
{
  auto &state = *impl_->state;
  std::lock_guard lock(state.mutex);
  NSError *ns_error = nil;
  NSData *data = [NSData dataWithContentsOfURL:state.store options:0 error:&ns_error];
  if (!data) {
    if (ns_error.code == NSFileReadNoSuchFileError) {
      return true;
    }
    state.storage_error = error = "Could not read saved file permissions: " +
                                  utf8(ns_error.localizedDescription);
    state.preserve_store = true;
    return false;
  }
  id root = [NSPropertyListSerialization propertyListWithData:data
                                                      options:NSPropertyListImmutable
                                                       format:nil
                                                        error:&ns_error];
  bool valid = [root isKindOfClass:NSDictionary.class] && [root[@"version"] isEqual:@1] &&
               [root[@"entries"] isKindOfClass:NSArray.class] && [root[@"entries"] count] <= 64;
  if (valid) {
    for (id entry in root[@"entries"]) {
      valid = [entry isKindOfClass:NSDictionary.class] &&
              [entry[@"id"] isKindOfClass:NSString.class] && [entry[@"id"] length] > 0 &&
              [entry[@"path"] isKindOfClass:NSString.class] &&
              [entry[@"directory"] isKindOfClass:NSNumber.class] &&
              [entry[@"directory"] boolValue] && [entry[@"bookmark"] isKindOfClass:NSData.class] &&
              [entry[@"bookmark"] length] > 0 && [entry[@"bookmark"] length] <= 1024 * 1024;
      if (!valid) {
        break;
      }
    }
  }
  if (!valid) {
    /* Preserve the damaged store before a future selection writes a new one. */
    NSURL *backup = [state.store URLByAppendingPathExtension:NSUUID.UUID.UUIDString];
    if (![NSFileManager.defaultManager copyItemAtURL:state.store toURL:backup error:&ns_error]) {
      state.storage_error = error =
          "Saved file permissions are damaged and could not be backed up";
      state.preserve_store = true;
      return false;
    }
    state.storage_error = error =
        "Saved file permissions are damaged. A backup was kept; select "
        "the files or folders again";
    state.preserve_store = false;
    return false;
  }
  std::vector<std::shared_ptr<Grant>> restored;
  bool updated = false;
  for (NSDictionary *entry in root[@"entries"]) {
    auto grant = std::make_shared<Grant>();
    grant->info.identifier = utf8(entry[@"id"]);
    grant->info.path = utf8(entry[@"path"]);
    grant->info.directory = [entry[@"directory"] boolValue];
    grant->info.name = display_name(entry[@"path"], grant->info.directory);
    grant->data = entry[@"bookmark"];
    BOOL stale = NO;
    NSURL *url = [NSURL
        URLByResolvingBookmarkData:grant->data
                           options:NSURLBookmarkResolutionWithoutUI |
                                   NSURLBookmarkResolutionWithoutMounting |
                                   NSURLBookmarkResolutionWithoutImplicitStartAccessing
                     relativeToURL:nil
               bookmarkDataIsStale:&stale
                             error:&ns_error];
    if (url.isFileURL && grant->start(url)) {
      if (stale || grant->info.path != utf8(entry[@"path"])) {
        NSData *replacement = [url bookmarkDataWithOptions:NSURLBookmarkCreationMinimalBookmark
                            includingResourceValuesForKeys:nil
                                             relativeToURL:nil
                                                     error:&ns_error];
        if (replacement) {
          grant->data = replacement;
          updated = true;
        }
        else {
          grant->info.error = "This bookmark could not be renewed. Select the item again in Files";
        }
      }
      grant->setPresenting(!state.background);
    }
    else if (grant->info.error.empty()) {
      grant->info.error = "Unavailable. Reconnect the drive or select this item again in Files";
    }
    /* Keep unavailable entries so reconnecting a provider does not destroy the user's bookmarks.
     */
    restored.push_back(grant);
  }
  state.grants = std::move(restored);
  state.preserve_store = false;
  state.storage_error.clear();
  return !updated || state.save(error);
}

std::vector<GHOST_DocumentIOS::Bookmark> GHOST_DocumentIOS::bookmarks()
{
  auto &state = *impl_->state;
  std::lock_guard lock(state.mutex);
  std::vector<Bookmark> result;
  bool moved = false;
  for (const auto &grant : state.grants) {
    if (grant->presenter) {
      grant->info.changed = grant->presenter.changed;
      if (grant->presenter.deleted) {
        grant->info.available = false;
        grant->info.error = "This item was removed. Select it again in Files";
      }
      else if (grant->info.path != utf8(grant->url().path)) {
        grant->info.path = utf8(grant->url().path);
        grant->info.name = display_name(grant->url().path, grant->info.directory);
        NSData *data = [grant->url() bookmarkDataWithOptions:NSURLBookmarkCreationMinimalBookmark
                              includingResourceValuesForKeys:nil
                                               relativeToURL:nil
                                                       error:nil];
        if (data) {
          grant->data = data;
          moved = true;
        }
      }
    }
    result.push_back(grant->info);
  }
  if (moved) {
    std::string error;
    state.save(error);
  }
  return result;
}

std::string GHOST_DocumentIOS::storageError() const
{
  std::lock_guard lock(impl_->state->mutex);
  return impl_->state->storage_error;
}

bool GHOST_DocumentIOS::forgetBookmark(const char *identifier, std::string &error)
{
  auto &state = *impl_->state;
  std::lock_guard lock(state.mutex);
  auto found = std::find_if(state.grants.begin(), state.grants.end(), [&](const auto &grant) {
    return grant->info.identifier == identifier;
  });
  if (found == state.grants.end()) {
    error = "This permission is no longer saved";
    return false;
  }
  auto previous = state.grants;
  state.grants.erase(found);
  if (!state.save(error)) {
    state.grants = std::move(previous);
    return false;
  }
  return true;
}

bool GHOST_DocumentIOS::grantDirectoryURL(void *url, std::string &path, std::string &error)
{
  return impl_->state->grant((__bridge NSURL *)url, path, error);
}

bool GHOST_DocumentIOS::importURL(void *original_url, std::string &path, std::string &error)
{
  NSURL *url = (__bridge NSURL *)original_url;
  path.clear();
  error.clear();
  if (!url.isFileURL) {
    error = "Files did not return a file URL";
    return false;
  }
  /* Keep the original URL alive and balance its temporary scope even if coordination fails. */
  Grant access;
  if (!access.start(url)) {
    error = access.info.error;
    return false;
  }
  NSURL *documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory
                                                          inDomains:NSUserDomainMask]
                         .firstObject;
  NSURL *directory = [[documents URLByAppendingPathComponent:@"Imports"]
      URLByAppendingPathComponent:NSUUID.UUID.UUIDString];
  NSURL *destination = [directory URLByAppendingPathComponent:url.lastPathComponent];
  NSFileCoordinator *coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
  NSError *coordination_error = nil;
  __block NSError *copy_error = nil;
  __block BOOL copied = NO;
  [coordinator coordinateReadingItemAtURL:url
                                  options:0
                                    error:&coordination_error
                               byAccessor:^(NSURL *item) {
                                 NSNumber *is_directory = nil;
                                 if (![item getResourceValue:&is_directory
                                                      forKey:NSURLIsDirectoryKey
                                                       error:&copy_error] ||
                                     is_directory.boolValue)
                                 {
                                   return;
                                 }
                                 copied = [NSFileManager.defaultManager
                                                     createDirectoryAtURL:directory
                                              withIntermediateDirectories:YES
                                                               attributes:nil
                                                                    error:&copy_error] &&
                                          [NSFileManager.defaultManager copyItemAtURL:item
                                                                                toURL:destination
                                                                                error:&copy_error];
                               }];
  if (!copied || coordination_error) {
    [NSFileManager.defaultManager removeItemAtURL:directory error:nil];
    NSError *failure = coordination_error ? coordination_error : copy_error;
    error = failure ? utf8(failure.localizedDescription) : "Choose a file to import, not a folder";
    return false;
  }
  path = utf8(destination.path);
  return true;
}

bool GHOST_DocumentIOS::isSandboxPath(const char *path) const
{
  return path && sandbox_url([NSURL fileURLWithPath:@(path)]);
}

bool GHOST_DocumentIOS::hasAccess(const char *path)
{
  std::lock_guard lock(impl_->state->mutex);
  return path && (isSandboxPath(path) || impl_->state->find([NSURL fileURLWithPath:@(path)]));
}

bool GHOST_DocumentIOS::hasDirectoryAccess(const char *path)
{
  std::lock_guard lock(impl_->state->mutex);
  return path &&
         (isSandboxPath(path) || impl_->state->find([NSURL fileURLWithPath:@(path)], true));
}

/* Nested cache/image operations on this thread are already covered by the outer directory
 * accessor. Coordinating that directory again would deadlock with its own writer. */
static thread_local std::vector<std::string> coordinated_directories;

struct CoordinatedDirectoryScope {
  explicit CoordinatedDirectoryScope(NSURL *url)
  {
    coordinated_directories.push_back(utf8(canonical_path(url)));
  }
  ~CoordinatedDirectoryScope()
  {
    coordinated_directories.pop_back();
  }
};

static bool coordinated_access(State &state,
                               const char *path,
                               bool write,
                               const Document::Accessor &accessor,
                               std::string &error,
                               bool directory = false)
{
  error.clear();
  NSURL *url = [NSURL fileURLWithPath:@(path)];
  if (sandbox_url(url)) {
    return accessor(path);
  }
  NSString *canonical = canonical_path(url);
  for (const std::string &parent : coordinated_directories) {
    if (path_contains(@(parent.c_str()), canonical)) {
      return accessor(path);
    }
  }
  std::shared_ptr<Grant> grant;
  {
    std::lock_guard lock(state.mutex);
    grant = state.find(url, write);
  }
  if (!grant) {
    error = write ? "Use Authorize Folder in the file browser before saving here. Blender needs "
                    "permission to create temporary and backup files beside the blend file. "
                    "You can also save in Documents and Export a Copy to Files" :
                    "Import this file or authorize its folder using Files in the file browser";
    return false;
  }
  /* Retaining the grant across the accessor also keeps its original URL's scope alive if the
   * user forgets it during a worker operation. Never hold State's lock while coordinating. */
  NSFileCoordinator *coordinator = [[NSFileCoordinator alloc]
      initWithFilePresenter:grant->presenter];
  NSError *ns_error = nil;
  __block bool success = false;
  if (write && directory) {
    [coordinator coordinateWritingItemAtURL:url
                                    options:0
                                      error:&ns_error
                                 byAccessor:^(NSURL *item) {
                                   CoordinatedDirectoryScope scope(item);
                                   success = accessor(item.path.UTF8String);
                                 }];
  }
  else if (write) {
    /* Coordinate the parent as well as the destination: BLO_write_file atomically renames a
     * temporary sibling and may rotate .blend1 backups. This requires a directory grant. */
    [coordinator coordinateWritingItemAtURL:url
                                    options:NSFileCoordinatorWritingForReplacing
                           writingItemAtURL:url.URLByDeletingLastPathComponent
                                    options:0
                                      error:&ns_error
                                 byAccessor:^(NSURL *item, NSURL * /*directory*/) {
                                   success = accessor(item.path.UTF8String);
                                 }];
  }
  else {
    [coordinator coordinateReadingItemAtURL:url
                                    options:0
                                      error:&ns_error
                                 byAccessor:^(NSURL *item) {
                                   success = accessor(item.path.UTF8String);
                                 }];
  }
  if (ns_error) {
    error = utf8(ns_error.localizedDescription) +
            ". Reconnect the provider or select the item again in Files";
    std::lock_guard lock(state.mutex);
    grant->info.error = error;
  }
  if (success) {
    std::lock_guard lock(state.mutex);
    grant->info.error.clear();
    grant->presenter.changed = NO;
  }
  return success;
}

bool GHOST_DocumentIOS::read(const char *path, const Accessor &accessor, std::string &error)
{
  return coordinated_access(*impl_->state, path, false, accessor, error);
}

bool GHOST_DocumentIOS::write(const char *path, const Accessor &accessor, std::string &error)
{
  return coordinated_access(*impl_->state, path, true, accessor, error);
}

bool GHOST_DocumentIOS::writeDirectory(const char *path,
                                       const Accessor &accessor,
                                       std::string &error)
{
  return coordinated_access(*impl_->state, path, true, accessor, error, true);
}

void GHOST_DocumentIOS::setBackground(bool background)
{
  auto &state = *impl_->state;
  std::lock_guard lock(state.mutex);
  state.background = background;
  for (const auto &grant : state.grants) {
    grant->setPresenting(!background);
  }
}

uint64_t GHOST_DocumentIOS::showPicker(PickerMode mode, const char *path, std::string &error)
{
  auto state = impl_->state;
  std::lock_guard lock(state->mutex);
  if (!NSThread.isMainThread || state->request) {
    error = "Another Files operation is active, or the request is not on the main thread";
    return 0;
  }
  UIViewController *presenter = picker_presenter();
  if (!presenter || !presenter.view.window || presenter.isBeingDismissed) {
    error = "Files requires an active Blender window";
    return 0;
  }
  auto request = std::make_shared<Request>();
  request->identifier = state->next_request++;
  request->mode = mode;
  if (mode == PickerMode::Export) {
    /* Export is explicitly a copy; its destination URL does not confer persistent access. */
    if (!path || !isSandboxPath(path) ||
        ![NSFileManager.defaultManager isReadableFileAtPath:@(path)])
    {
      error = "Save a local copy in Documents before exporting to Files";
      return 0;
    }
    request->picker = [[UIDocumentPickerViewController alloc]
        initForExportingURLs:@[ [NSURL fileURLWithPath:@(path)] ]
                      asCopy:YES];
  }
  else {
    request->picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:mode == PickerMode::Folder ? @[ UTTypeFolder ] : @[ UTTypeData ]
                            asCopy:mode == PickerMode::Import];
    if (path && path[0] && hasAccess(path)) {
      request->picker.directoryURL = [NSURL fileURLWithPath:@(path) isDirectory:YES];
    }
  }
  request->picker.allowsMultipleSelection = NO;
  request->picker.shouldShowFileExtensions = YES;
  request->picker.modalPresentationStyle = UIModalPresentationFormSheet;
  request->delegate = [[GHOST_IOSDocumentPickerDelegate alloc] init];
  std::weak_ptr<State> weak_state = state;
  const uint64_t identifier = request->identifier;
  request->delegate.cancelled = ^{
    if (auto state = weak_state.lock()) {
      std::lock_guard lock(state->mutex);
      if (state->request && state->request->identifier == identifier &&
          !state->request->processing)
      {
        state->request->result.status = Status::Cancelled;
      }
    }
  };
  request->delegate.selected = ^(NSURL *url) {
    auto state = weak_state.lock();
    if (!state) {
      return;
    }
    {
      std::lock_guard lock(state->mutex);
      if (!state->request || state->request->identifier != identifier ||
          state->request->result.status != Status::Pending || state->request->processing)
      {
        return;
      }
      state->request->processing = true;
    }
    /* File Provider materialization and bookmark creation can block. Keep the UIKit/Blender
     * event loop responsive and retain the original URL until the provider finishes. */
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        Result result;
        bool success = false;
        if (mode == PickerMode::Export) {
          result.path = utf8(url.path);
          success = true;
        }
        else if (mode == PickerMode::Import) {
          success = GHOST_DocumentIOS::importURL((__bridge void *)url, result.path, result.error);
        }
        else {
          success = state->grant(url, result.path, result.error);
        }
        result.status = success ? Status::Selected : Status::Error;
        std::lock_guard lock(state->mutex);
        if (state->request && state->request->identifier == identifier &&
            state->request->result.status == Status::Pending)
        {
          state->request->result = std::move(result);
        }
      }
    });
  };
  request->picker.delegate = request->delegate;
  request->picker.presentationController.delegate = request->delegate;
  state->request = request;
  [presenter.view endEditing:YES];
  [presenter presentViewController:request->picker animated:YES completion:nil];
  return identifier;
}

GHOST_DocumentIOS::Result GHOST_DocumentIOS::pickerResult(uint64_t identifier, bool consume)
{
  auto &state = *impl_->state;
  std::lock_guard lock(state.mutex);
  if (!state.request || state.request->identifier != identifier) {
    return {Status::Error, "", "This Files request has expired"};
  }
  Result result = state.request->result;
  if (consume && result.status != Status::Pending) {
    state.request->picker.delegate = nil;
    state.request->picker.presentationController.delegate = nil;
    state.request.reset();
  }
  return result;
}

void GHOST_DocumentIOS::cancelPicker(uint64_t identifier)
{
  auto &state = *impl_->state;
  std::lock_guard lock(state.mutex);
  if (state.request && state.request->identifier == identifier) {
    state.request->picker.delegate = nil;
    state.request->picker.presentationController.delegate = nil;
    [state.request->picker dismissViewControllerAnimated:YES completion:nil];
    state.request.reset();
  }
}
