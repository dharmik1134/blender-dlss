/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 *
 * GPU contexts for general worker threads, like the threads of the task scheduler. A thread is
 * assigned a context the first time it needs one and keeps it until it exits, so later GPU work on
 * that thread doesn't have to find a context again. The context is only active on the thread
 * while a #ThreadContextScope exists.
 *
 * The contexts are created in advance on the main thread with #GPU_thread_contexts_ensure, and
 * freed by #GPU_exit. Before that, the code using them has to be stopped: no new scopes may be
 * started and all existing scopes have to be finished. Threads that still have a context assigned
 * may exit afterwards, they don't use the freed context anymore.
 *
 * Only the Metal and Vulkan back-ends are supported.
 */

#pragma once

#include "BLI_utility_mixins.hh"

class GHOST_IContext;

namespace blender::gpu {

/**
 * Make sure that at least \a count contexts exist for #ThreadContextScope. Every thread that uses
 * GPU contexts keeps one, so a context is only guaranteed when there are as many contexts as such
 * threads. Must be called on the main thread after #GPU_init.
 */
void GPU_thread_contexts_ensure(int count);

/**
 * Make a GPU context active on the current thread while the scope exists:
 * - When a context is already active on the thread, it is used as is. This happens in nested
 *   scopes and on threads that are drawing or rendering.
 * - Otherwise the context assigned to the thread is activated and the previously active GHOST
 *   context is restored afterwards.
 * - When the thread has no context yet and all contexts are assigned, the scope is not active and
 *   the caller has to do the work without the GPU. It never waits for a context.
 *
 * Ending the scope deactivates the context, which hands the recorded commands to the back-end but
 * doesn't guarantee that the GPU has executed them. Metal commits the command buffer (this can
 * wait for the GPU when debugging it or when too many command buffers are in flight). Vulkan
 * queues the render graph and submits it to the device later, together with other work. GPU work
 * that other threads record afterwards is ordered after it. A context that was already active
 * isn't deactivated by the scope, so use #GPU_flush before other threads use the results.
 *
 * Unrelated tasks must not run on the thread while the scope is active, because they would use
 * and change the state of the active context. When code in the scope spawns tasks and waits for
 * them, the whole region that spawns and waits has to be isolated with #threading::isolate_task.
 * Isolating only the wait isn't enough.
 */
class ThreadContextScope : NonCopyable, NonMovable {
 private:
  GHOST_IContext *previous_ghost_context_ = nullptr;
  bool is_active_ = false;
  /** True if this scope activated the context assigned to the thread. */
  bool activated_context_ = false;

 public:
  ThreadContextScope();
  ~ThreadContextScope();

  bool is_active() const
  {
    return is_active_;
  }
};

}  // namespace blender::gpu
