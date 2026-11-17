/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

/** User-initiated work that may continue in the background on iPadOS 26 and later. */
class GHOST_BackgroundTaskIOS {
 public:
  using Token = uint64_t;
  struct Status {
    Token token = 0;
    std::string title;
    bool supported = false;
    bool gpu_supported = false;
    bool foreground = true;
    bool running = false;
    bool gpu_granted = false;
    bool cancelled = false;
    float progress = 0.0f;
    std::string state;
    std::string message;
  };

  static GHOST_BackgroundTaskIOS &get();
  GHOST_BackgroundTaskIOS();
  ~GHOST_BackgroundTaskIOS();
  GHOST_BackgroundTaskIOS(const GHOST_BackgroundTaskIOS &) = delete;
  GHOST_BackgroundTaskIOS &operator=(const GHOST_BackgroundTaskIOS &) = delete;

  /** Main thread, immediately before starting user-requested work. Zero means invalid invocation.
   * A task that cannot obtain background resources may still run in the foreground. */
  Token begin(const char *title, bool needs_gpu, std::string &message);
  void progress(Token token, float fraction);
  bool shouldCancel(Token token) const;
  /** Call from the worker after its final GPU operation, not from a suspended UI completion timer.
   */
  void finish(Token token, bool success);
  /** Main-thread scene transitions. Inactive but visible scenes still count as foreground. */
  void setForeground(bool foreground);
  /** Scope is a hand-off at synchronous worker entry; asynchronous GPU objects capture the token.
   */
  class Scope {
   public:
    explicit Scope(Token token);
    ~Scope();
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;

   private:
    Token previous_;
  };
  static Token currentToken();
  /** Increments on UIKit memory warnings; workers respond at their next safe allocation boundary.
   */
  static uint64_t memoryPressureGeneration();
  bool canSubmitGPU(Token token = currentToken()) const;
  std::vector<Status> tasks() const;
  Status status() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
