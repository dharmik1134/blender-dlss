/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Exercise the production service with controlled public scheduler callbacks. The simulator
 * cannot grant real background execution or GPU entitlements; device acceptance is a separate
 * test. No private task constructors or background-launch simulation selectors are used. */
#include "GHOST_BackgroundTaskIOS.hh"

#import <BackgroundTasks/BackgroundTasks.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

/* The test harness requires iOS 26; the production source retains its iOS 16 deployment target. */
#pragma clang diagnostic ignored "-Wunguarded-availability-new"

@interface TestContinuedTask : NSObject
@property(strong) NSProgress *progress;
@property(copy) void (^expirationHandler)(void);
@property int completionCount;
@property BOOL successful;
- (void)setTaskCompletedWithSuccess:(BOOL)success;
@end

@implementation TestContinuedTask
- (instancetype)init
{
  if ((self = [super init])) {
    self.progress = [NSProgress progressWithTotalUnitCount:0];
  }
  return self;
}
- (BOOL)isKindOfClass:(Class)type
{
  return type == BGContinuedProcessingTask.class || [super isKindOfClass:type];
}
- (void)setTaskCompletedWithSuccess:(BOOL)success
{
  @synchronized(self) {
    self.successful = success;
    self.completionCount++;
  }
}
@end

struct Registration {
  dispatch_queue_t queue;
  void (^handler)(BGTask *);
};
enum class Submission { Accept, Reject, Hold };
static std::atomic<bool> gpu_available{true};
static std::atomic<Submission> submission{Submission::Accept};
static std::mutex scheduler_mutex;
static std::map<std::string, Registration> registrations;
static BGContinuedProcessingTaskRequest *last_request;
static TestContinuedTask *last_task;
static std::atomic<int> cancellations{0};
static std::atomic<bool> submitted_on_main{false};
static NSMutableArray<NSString *> *checks;

static void require(bool value, const char *description)
{
  if (!value) {
    throw std::runtime_error(description);
  }
  [checks addObject:@(description)];
}

static void wait_for(const std::function<bool()> &predicate)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!predicate()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      throw std::runtime_error("Timed out waiting for asynchronous task lifecycle");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

static void on_main(const std::function<void()> &function)
{
  dispatch_sync(dispatch_get_main_queue(), ^{
    function();
  });
}

static BGContinuedProcessingTaskRequestResources supported_resources(id, SEL)
{
  return gpu_available ? BGContinuedProcessingTaskRequestResourcesGPU :
                         BGContinuedProcessingTaskRequestResourcesDefault;
}

static BOOL register_task(
    id, SEL, NSString *identifier, dispatch_queue_t queue, void (^handler)(BGTask *))
{
  std::lock_guard lock(scheduler_mutex);
  if ([identifier containsString:@"*"] || registrations.contains(identifier.UTF8String)) {
    return NO;
  }
  registrations.emplace(identifier.UTF8String, Registration{queue, [handler copy]});
  return YES;
}

static TestContinuedTask *launch_task(BGContinuedProcessingTaskRequest *request)
{
  std::lock_guard lock(scheduler_mutex);
  Registration registration = registrations.at(request.identifier.UTF8String);
  TestContinuedTask *task = [TestContinuedTask new];
  last_task = task;
  dispatch_async(registration.queue, ^{
    registration.handler((BGTask *)task);
  });
  return task;
}

static NSError *submit_task(BGContinuedProcessingTaskRequest *request)
{
  submitted_on_main = submitted_on_main || NSThread.isMainThread;
  {
    std::lock_guard lock(scheduler_mutex);
    last_request = request;
  }
  if (submission == Submission::Reject) {
    return [NSError errorWithDomain:BGTaskSchedulerErrorDomain
                               code:BGTaskSchedulerErrorCodeImmediateRunIneligible
                           userInfo:@{NSLocalizedDescriptionKey : @"System is busy"}];
  }
  if (submission == Submission::Accept) {
    launch_task(request);
  }
  return nil;
}

static BOOL submit_legacy(id, SEL, BGContinuedProcessingTaskRequest *request, NSError **error)
{
  NSError *failure = submit_task(request);
  if (error) {
    *error = failure;
  }
  return failure == nil;
}

static void submit_async(id,
                         SEL,
                         BGContinuedProcessingTaskRequest *request,
                         void (^completion)(NSError *))
{
  NSError *error = submit_task(request);
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
    completion(error);
  });
}

static void cancel_task(id, SEL, NSString *)
{
  cancellations++;
}

static BGContinuedProcessingTaskRequest *request_snapshot()
{
  std::lock_guard lock(scheduler_mutex);
  return last_request;
}

static TestContinuedTask *task_snapshot()
{
  std::lock_guard lock(scheduler_mutex);
  return last_task;
}

static void install_scheduler()
{
  method_setImplementation(
      class_getClassMethod(BGTaskScheduler.class, @selector(supportedResources)),
      (IMP)supported_resources);
  method_setImplementation(
      class_getInstanceMethod(BGTaskScheduler.class,
                              @selector(registerForTaskWithIdentifier:usingQueue:launchHandler:)),
      (IMP)register_task);
  method_setImplementation(
      class_getInstanceMethod(BGTaskScheduler.class, @selector(submitTaskRequest:error:)),
      (IMP)submit_legacy);
  if (@available(iOS 27.0, *)) {
    method_setImplementation(class_getInstanceMethod(BGTaskScheduler.class,
                                                     @selector(submitTaskRequest:
                                                               completionHandler:)),
                             (IMP)submit_async);
  }
  method_setImplementation(
      class_getInstanceMethod(BGTaskScheduler.class, @selector(cancelTaskRequestWithIdentifier:)),
      (IMP)cancel_task);
}

static void run_tests()
{
  GHOST_BackgroundTaskIOS manager;
  std::string message;
  auto begin = [&](bool gpu) {
    GHOST_BackgroundTaskIOS::Token token = 0;
    on_main([&] {
      manager.setForeground(true);
      message.clear();
      token = manager.begin("Test Render", gpu, message);
    });
    return token;
  };
  auto foreground = [&](bool visible) { on_main([&] { manager.setForeground(visible); }); };

  require(manager.status().state == "idle" && manager.canSubmitGPU(),
          "Idle foreground permits normal viewport GPU work");
  foreground(false);
  require(!manager.canSubmitGPU(), "Idle background cannot submit GPU work");

  gpu_available = false;
  auto token = begin(true);
  require(token && manager.status().state == "foreground_only" && !message.empty(),
          "Unsupported background GPU preserves foreground rendering with an explanation");
  require(manager.canSubmitGPU(), "Unsupported background GPU does not disable foreground GPU");
  foreground(false);
  require(manager.shouldCancel(token) && !manager.canSubmitGPU(token),
          "Leaving the foreground without a grant cancels work and blocks GPU submission");
  foreground(true);
  require(manager.shouldCancel(token), "Returning to the foreground cannot undo cancellation");
  manager.finish(token, true);
  require(manager.status().cancelled, "A cancelled job cannot report success");

  token = begin(false);
  wait_for([&] { return manager.status().state == "background_ready"; });
  TestContinuedTask *cpu_task = task_snapshot();
  require(request_snapshot().requiredResources == BGContinuedProcessingTaskRequestResourcesDefault,
          "CPU-only service clients request default resources");
  require(request_snapshot().strategy == BGContinuedProcessingTaskRequestSubmissionStrategyFail,
          "Immediate-only submission cannot enqueue a render after its scene is freed");
  std::string second_message;
  uint64_t second = 1;
  on_main([&] { second = manager.begin("Second Render", false, second_message); });
  require(second != 0 && second != token, "Concurrent jobs receive independent tokens");
  wait_for([&] {
    return manager.tasks().size() == 2 && manager.tasks()[1].state == "background_ready";
  });
  manager.finish(second, true);
  manager.progress(token, 0.35f);
  const auto units = cpu_task.progress.completedUnitCount;
  manager.progress(token, 0.1f);
  manager.progress(token, std::numeric_limits<float>::quiet_NaN());
  require(units > 3000 && cpu_task.progress.completedUnitCount == units,
          "Progress is monotonic and ignores invalid floating-point values");
  manager.progress(token, 1.0f);
  require(cpu_task.progress.completedUnitCount < 10000,
          "Progress reaches completion only after the render worker finishes");
  foreground(false);
  require(!manager.shouldCancel(token) && !manager.canSubmitGPU(),
          "An accepted CPU task continues in the background without GPU permission");
  manager.finish(token, true);
  wait_for([&] { return cpu_task.completionCount == 1; });
  require(cpu_task.successful && cpu_task.progress.completedUnitCount == 10000,
          "Worker completion updates system progress and completes the task");
  manager.finish(token, false);
  require(cpu_task.completionCount == 1 && manager.status().state == "completed",
          "Later UI cleanup cannot overwrite a completed result");

  gpu_available = true;
  token = begin(true);
  wait_for([&] { return manager.status().gpu_granted; });
  TestContinuedTask *gpu_task = task_snapshot();
  require(request_snapshot().requiredResources == BGContinuedProcessingTaskRequestResourcesGPU,
          "A GPU render explicitly requests the GPU resource");
  second = begin(true);
  wait_for([&] { return manager.tasks().size() == 2 && manager.tasks()[1].gpu_granted; });
  TestContinuedTask *second_task = task_snapshot();
  foreground(false);
  require(manager.canSubmitGPU(token) && !manager.shouldCancel(token),
          "An accepted GPU task can submit while the scene is in the background");
  gpu_task.expirationHandler();
  require(manager.shouldCancel(token) && !manager.canSubmitGPU(token),
          "System expiry or user cancellation blocks new GPU submissions immediately");
  require(manager.canSubmitGPU(second) && !manager.shouldCancel(second) && !manager.canSubmitGPU(),
          "Cancelling one task preserves the other GPU grant without authorizing the viewport");
  require(gpu_task.completionCount == 0, "Expiry waits for worker cleanup before ending the task");
  manager.finish(token, false);
  wait_for([&] { return gpu_task.completionCount == 1; });
  require(!gpu_task.successful && !gpu_task.expirationHandler,
          "Cancelled worker finishes unsuccessfully and releases its expiry handler");

  manager.finish(second, true);
  wait_for([&] { return second_task.completionCount == 1; });
  require(second_task.successful, "The unaffected concurrent task completes successfully");

  submission = Submission::Reject;
  token = begin(true);
  wait_for([&] { return manager.status().state == "foreground_only"; });
  require(manager.status().message.find("System is busy") != std::string::npos &&
              manager.canSubmitGPU(),
          "Asynchronous scheduler rejection preserves foreground work and the failure reason");
  foreground(false);
  require(manager.shouldCancel(token), "Rejected work is cancelled when it leaves the foreground");
  manager.finish(token, false);

  submission = Submission::Hold;
  NSString *previous = request_snapshot().identifier;
  token = begin(true);
  wait_for([&] { return ![request_snapshot().identifier isEqual:previous]; });
  BGContinuedProcessingTaskRequest *late_request = request_snapshot();
  const int previous_cancellations = cancellations;
  manager.finish(token, true);
  wait_for([&] { return cancellations > previous_cancellations; });
  require(manager.status().state == "completed",
          "An unlaunched request is cancelled after work ends");
  auto next_token = begin(true);
  TestContinuedTask *late_task = launch_task(late_request);
  wait_for([&] { return late_task.completionCount == 1; });
  require(!late_task.successful && !manager.status().gpu_granted,
          "A late launch cannot resurrect a freed render or attach to its replacement");
  foreground(false);
  require(manager.shouldCancel(next_token),
          "A pending launch does not grant background execution");
  manager.finish(next_token, false);
  require(!submitted_on_main, "Task submission runs away from the UIKit main thread");

  /* Registrations deliberately outlive their owner, as they do in the system scheduler. */
  foreground(true);
  previous = request_snapshot().identifier;
  auto short_lived = std::make_unique<GHOST_BackgroundTaskIOS>();
  on_main([&] { short_lived->begin("Discarded", true, message); });
  wait_for([&] { return ![request_snapshot().identifier isEqual:previous]; });
  BGContinuedProcessingTaskRequest *orphan_request = request_snapshot();
  short_lived.reset();
  TestContinuedTask *orphan = launch_task(orphan_request);
  wait_for([&] { return orphan.completionCount == 1; });
  require(!orphan.successful,
          "A retained registration safely rejects launch after its owner dies");
}

@interface BackgroundTestSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end

@implementation BackgroundTestSceneDelegate
- (void)scene:(UIScene *)scene
    willConnectToSession:(UISceneSession *)session
                 options:(UISceneConnectionOptions *)options
{
  self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
  self.window.rootViewController = [UIViewController new];
  [self.window makeKeyAndVisible];
}
- (void)sceneDidBecomeActive:(UIScene *)scene
{
  static bool started = false;
  if (started) {
    return;
  }
  started = true;
  install_scheduler();
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    @autoreleasepool {
      checks = [NSMutableArray new];
      NSString *failure = @"";
      try {
        run_tests();
      }
      catch (const std::exception &error) {
        failure = @(error.what());
      }
      NSDictionary *result = @{
        @"status" : failure.length ? @"fail" : @"pass",
        @"checks" : checks,
        @"error" : failure,
        @"scheduler" : @"controlled public callbacks; not device authorization"
      };
      NSString *documents = NSSearchPathForDirectoriesInDomains(
                                NSDocumentDirectory, NSUserDomainMask, YES)
                                .firstObject;
      NSData *data = [NSJSONSerialization dataWithJSONObject:result
                                                     options:NSJSONWritingPrettyPrinted
                                                       error:nil];
      [data writeToFile:[documents stringByAppendingPathComponent:@"background-test-result.json"]
             atomically:YES];
      NSLog(@"GHOST_IOS_BACKGROUND_TEST_%@ (%lu checks) %@",
            failure.length ? @"FAIL" : @"PASS",
            (unsigned long)checks.count,
            failure);
    }
  });
}
@end

@interface BackgroundTestDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation BackgroundTestDelegate
@end

int main(int argc, char **argv)
{
  @autoreleasepool {
    return UIApplicationMain(argc, argv, nil, NSStringFromClass(BackgroundTestDelegate.class));
  }
}
