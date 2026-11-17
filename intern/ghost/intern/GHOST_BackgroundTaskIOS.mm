/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "GHOST_BackgroundTaskIOS.hh"

#import <BackgroundTasks/BackgroundTasks.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>

namespace {

using Token = GHOST_BackgroundTaskIOS::Token;

struct Work {
  Token token;
  NSString *identifier;
  NSString *title;
  bool needs_gpu;
  bool submitted = false;
  bool granted = false;
  bool cancelled = false;
  bool finished = false;
  int64_t completed = 0;
  BGTask *task = nil;
  std::string message;
};

struct State {
  mutable std::mutex mutex;
  dispatch_queue_t queue = dispatch_queue_create("org.blender.background-work",
                                                 DISPATCH_QUEUE_SERIAL);
  std::map<Token, std::shared_ptr<Work>> works;
  Token next_token = 1;
  bool foreground = true;
  GHOST_BackgroundTaskIOS::Status last;
};

static bool supported()
{
  if (@available(iOS 26.0, *)) {
    return true;
  }
  return false;
}

static bool gpu_supported()
{
  if (@available(iOS 26.0, *)) {
    return (BGTaskScheduler.supportedResources & BGContinuedProcessingTaskRequestResourcesGPU) !=
           0;
  }
  return false;
}

static std::string error_message(NSError *error)
{
  NSString *description = error.localizedDescription;
  return description.UTF8String ? description.UTF8String : "Background processing is unavailable";
}

static thread_local Token current_token = 0;
static std::atomic<uint64_t> memory_pressure_generation{0};

static void cancel_work(Work &work, const char *message)
{
  if (!work.finished) {
    work.cancelled = true;
    work.message = message;
  }
}

static std::shared_ptr<Work> find_work(const State &state, Token token)
{
  const auto it = state.works.find(token);
  return it == state.works.end() ? nullptr : it->second;
}

static void submission_failed(const std::shared_ptr<State> &state,
                              const std::shared_ptr<Work> &work,
                              const std::string &message)
{
  std::lock_guard lock(state->mutex);
  if (!work->finished && !work->granted) {
    work->submitted = false;
    work->message = message + ". Keep Blender open to finish this task";
    if (!state->foreground) {
      work->cancelled = true;
    }
  }
}

}  // namespace

struct GHOST_BackgroundTaskIOS::Impl {
  std::shared_ptr<State> state = std::make_shared<State>();
  id memory_observer = nil;
};

GHOST_BackgroundTaskIOS::GHOST_BackgroundTaskIOS() : impl_(std::make_unique<Impl>())
{
  impl_->memory_observer = [NSNotificationCenter.defaultCenter
      addObserverForName:UIApplicationDidReceiveMemoryWarningNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification *) {
                ++memory_pressure_generation;
              }];
}

uint64_t GHOST_BackgroundTaskIOS::memoryPressureGeneration()
{
  return memory_pressure_generation.load(std::memory_order_relaxed);
}

GHOST_BackgroundTaskIOS::~GHOST_BackgroundTaskIOS()
{
  [NSNotificationCenter.defaultCenter removeObserver:impl_->memory_observer];
  const auto state = impl_->state;
  std::vector<Token> tokens;
  {
    std::lock_guard lock(state->mutex);
    for (const auto &[token, work] : state->works) {
      tokens.push_back(token);
    }
  }
  for (Token token : tokens) {
    finish(token, false);
  }
}

GHOST_BackgroundTaskIOS &GHOST_BackgroundTaskIOS::get()
{
  static GHOST_BackgroundTaskIOS instance;
  return instance;
}

GHOST_BackgroundTaskIOS::Token GHOST_BackgroundTaskIOS::begin(const char *title,
                                                              bool needs_gpu,
                                                              std::string &message)
{
  if (!NSThread.isMainThread) {
    message = "Background work must be started by a foreground user action";
    return 0;
  }
  const auto state = impl_->state;
  auto work = std::make_shared<Work>();
  {
    std::lock_guard lock(state->mutex);
    work->token = state->next_token++;
    work->title = @(title);
    work->needs_gpu = needs_gpu;
    work->identifier = [NSString stringWithFormat:@"%@.render.%@",
                                                  NSBundle.mainBundle.bundleIdentifier,
                                                  NSUUID.UUID.UUIDString];
    state->works.emplace(work->token, work);
    state->last = {};
    if (!state->foreground ||
        UIApplication.sharedApplication.applicationState != UIApplicationStateActive)
    {
      work->cancelled = true;
      work->message = message = "Start this task while Blender is in the foreground";
      return work->token;
    }
  }
  if (!supported() || (needs_gpu && !gpu_supported())) {
    const std::string reason = needs_gpu ?
                                   "Background GPU rendering is unavailable on this device" :
                                   "Background processing requires iPadOS 26 or later";
    submission_failed(state, work, reason);
    message = work->message;
    return work->token;
  }

  if (@available(iOS 26.0, *)) {
    /* Only the permitted plist entry is a wildcard. Register each concrete request exactly once.
     * Continued-task registrations are allowed after applicationDidFinishLaunching. Capture a
     * weak State so the scheduler's retained registration cannot keep renderer resources alive. */
    std::weak_ptr<State> weak_state = state;
    std::weak_ptr<Work> weak_work = work;
    const BOOL registered = [BGTaskScheduler.sharedScheduler
        registerForTaskWithIdentifier:work->identifier
                           usingQueue:state->queue
                        launchHandler:^(BGTask *task) {
                          auto state = weak_state.lock();
                          auto work = weak_work.lock();
                          if (!state || !work ||
                              ![task isKindOfClass:BGContinuedProcessingTask.class]) {
                            [task setTaskCompletedWithSuccess:NO];
                            return;
                          }
                          task.expirationHandler = ^{
                            auto state = weak_state.lock();
                            auto work = weak_work.lock();
                            if (state && work) {
                              std::lock_guard lock(state->mutex);
                              if (!work->finished) {
                                cancel_work(*work, "iPadOS or the user cancelled this task");
                              }
                            }
                          };
                          bool reject;
                          {
                            std::lock_guard lock(state->mutex);
                            reject = work->finished || work->cancelled;
                            if (!reject) {
                              BGContinuedProcessingTask *continued = (BGContinuedProcessingTask *)
                                  task;
                              continued.progress.totalUnitCount = 10000;
                              continued.progress.completedUnitCount = work->completed;
                              work->task = task;
                              work->granted = true;
                              work->message.clear();
                            }
                          }
                          if (reject) {
                            task.expirationHandler = nil;
                            [task setTaskCompletedWithSuccess:NO];
                          }
                        }];
    if (!registered) {
      message = "The render task identifier is missing from Signing & Capabilities configuration";
      submission_failed(state, work, message);
      return work->token;
    }
    BGContinuedProcessingTaskRequest *request = [[BGContinuedProcessingTaskRequest alloc]
        initWithIdentifier:work->identifier
                     title:work->title
                  subtitle:NSLocalizedString(@"Processing", nil)];
    /* A queued request could start after its scene and RenderJob have been freed. Keep the
     * foreground render usable when the system cannot grant immediate background execution. */
    request.strategy = BGContinuedProcessingTaskRequestSubmissionStrategyFail;
    request.requiredResources = needs_gpu ? BGContinuedProcessingTaskRequestResourcesGPU :
                                            BGContinuedProcessingTaskRequestResourcesDefault;
    {
      std::lock_guard lock(state->mutex);
      work->submitted = true;
    }
    dispatch_async(state->queue, ^{
      {
        std::lock_guard lock(state->mutex);
        if (work->finished || work->cancelled) {
          return;
        }
      }
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 270000
      if (@available(iOS 27.0, *)) {
        [BGTaskScheduler.sharedScheduler
            submitTaskRequest:request
            completionHandler:^(NSError *error) {
              if (error) {
                submission_failed(state, work, error_message(error));
              }
              else {
                bool cancel;
                {
                  std::lock_guard lock(state->mutex);
                  cancel = work->finished || work->cancelled;
                }
                if (cancel) {
                  [BGTaskScheduler.sharedScheduler
                      cancelTaskRequestWithIdentifier:work->identifier];
                }
              }
            }];
      }
      else
#endif
      {
        NSError *error = nil;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (![BGTaskScheduler.sharedScheduler submitTaskRequest:request error:&error]) {
          submission_failed(state, work, error_message(error));
        }
#pragma clang diagnostic pop
      }
    });
  }
  return work->token;
}

void GHOST_BackgroundTaskIOS::progress(Token token, float fraction)
{
  if (!std::isfinite(fraction)) {
    return;
  }
  auto state = impl_->state;
  std::lock_guard lock(state->mutex);
  const auto work = find_work(*state, token);
  if (!work || work->token != token || work->finished || work->cancelled) {
    return;
  }
  /* Never claim completion before the renderer has finished writing and draining its GPU work. */
  int64_t completed = int64_t(std::clamp(fraction, 0.0f, 0.9999f) * 10000);
  if (completed <= work->completed) {
    return;
  }
  work->completed = completed;
  if (@available(iOS 26.0, *)) {
    if (work->task) {
      ((BGContinuedProcessingTask *)work->task).progress.completedUnitCount = completed;
    }
  }
}

bool GHOST_BackgroundTaskIOS::shouldCancel(Token token) const
{
  if (!token) {
    return false;
  }
  auto state = impl_->state;
  std::lock_guard lock(state->mutex);
  const auto work = find_work(*state, token);
  return !work || work->cancelled;
}

void GHOST_BackgroundTaskIOS::finish(Token token, bool success)
{
  auto state = impl_->state;
  std::shared_ptr<Work> work;
  {
    std::lock_guard lock(state->mutex);
    work = find_work(*state, token);
    if (!work || work->token != token || work->finished) {
      return;
    }
    success = success && !work->cancelled;
    work->finished = true;
    state->last.state = success ? "completed" : "cancelled";
    state->last.message = work->message;
    state->last.progress = success ? 1.0f : float(work->completed) / 10000;
    state->last.cancelled = !success;
    state->works.erase(token);
  }
  dispatch_async(state->queue, ^{
    if (work->task) {
      if (@available(iOS 26.0, *)) {
        if (success) {
          ((BGContinuedProcessingTask *)work->task).progress.completedUnitCount = 10000;
        }
      }
      work->task.expirationHandler = nil;
      [work->task setTaskCompletedWithSuccess:success];
      work->task = nil;
    }
    else if (work->submitted) {
      [BGTaskScheduler.sharedScheduler cancelTaskRequestWithIdentifier:work->identifier];
    }
  });
}

void GHOST_BackgroundTaskIOS::setForeground(bool foreground)
{
  auto state = impl_->state;
  std::lock_guard lock(state->mutex);
  state->foreground = foreground;
  if (!foreground) {
    for (auto &[token, work] : state->works) {
      if (!work->granted) {
        cancel_work(*work, "Background execution was not granted. Keep Blender open to finish");
      }
    }
  }
}

GHOST_BackgroundTaskIOS::Token GHOST_BackgroundTaskIOS::currentToken()
{
  return current_token;
}

GHOST_BackgroundTaskIOS::Scope::Scope(Token token) : previous_(current_token)
{
  current_token = token;
}

GHOST_BackgroundTaskIOS::Scope::~Scope()
{
  current_token = previous_;
}

bool GHOST_BackgroundTaskIOS::canSubmitGPU(Token token) const
{
  auto state = impl_->state;
  std::lock_guard lock(state->mutex);
  if (!token) {
    return state->foreground;
  }
  const auto work = find_work(*state, token);
  return work && !work->cancelled && !work->finished &&
         (state->foreground || (work->granted && work->needs_gpu));
}

static GHOST_BackgroundTaskIOS::Status work_status(const State &state, const Work &work)
{
  GHOST_BackgroundTaskIOS::Status result;
  result.token = work.token;
  result.title = work.title.UTF8String ? work.title.UTF8String : "";
  result.supported = supported();
  result.gpu_supported = gpu_supported();
  result.foreground = state.foreground;
  result.running = true;
  result.gpu_granted = work.granted && work.needs_gpu && !work.cancelled;
  result.cancelled = work.cancelled;
  result.progress = float(work.completed) / 10000;
  result.message = work.message;
  result.state = work.cancelled ? "cancelling" :
                 work.granted   ? "background_ready" :
                 work.submitted ? "requesting" :
                                  "foreground_only";
  return result;
}

std::vector<GHOST_BackgroundTaskIOS::Status> GHOST_BackgroundTaskIOS::tasks() const
{
  auto state = impl_->state;
  std::lock_guard lock(state->mutex);
  std::vector<Status> result;
  for (const auto &[token, work] : state->works) {
    result.push_back(work_status(*state, *work));
  }
  return result;
}

GHOST_BackgroundTaskIOS::Status GHOST_BackgroundTaskIOS::status() const
{
  auto state = impl_->state;
  std::lock_guard lock(state->mutex);
  Status result = state->last;
  result.supported = supported();
  result.gpu_supported = gpu_supported();
  result.foreground = state->foreground;
  if (!state->works.empty()) {
    result = work_status(*state, *state->works.begin()->second);
    if (state->works.size() > 1) {
      result.token = 0;
      result.title = "Blender Tasks";
      result.progress = 0.0f;
      result.gpu_granted = false;
      result.cancelled = true;
      result.state = "running";
      result.message.clear();
      for (const auto &[token, work] : state->works) {
        result.progress += float(work->completed) / 10000 / state->works.size();
        result.gpu_granted |= work->granted && work->needs_gpu && !work->cancelled;
        result.cancelled &= work->cancelled;
      }
    }
  }
  else if (result.state.empty()) {
    result.state = "idle";
  }
  return result;
}
