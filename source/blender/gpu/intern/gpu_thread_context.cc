/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#include <atomic>

#include "BLI_mutex.hh"
#include "BLI_stack.hh"
#include "BLI_threads.hh"
#include "BLI_utildefines.hh"
#include "BLI_vector.hh"

#include "GHOST_IContext.hh"

#include "GPU_context.hh"
#include "GPU_init_exit.hh"
#include "GPU_thread_context.hh"

#include "gpu_backend.hh"
#include "gpu_context_private.hh"
#include "gpu_private.hh"
#include "gpu_shader_private.hh"

namespace blender::gpu {

struct ThreadContexts {
  Vector<GPUSecondaryContextData> contexts;
  /** Contexts that are not assigned to a thread. */
  Stack<GPUSecondaryContextData> unassigned;
};

/* Threads can exit after the contexts have been freed, so these variables must not depend on the
 * contexts or on static destruction order. */
static Mutex mutex;
/** Guarded by #mutex. */
static ThreadContexts *thread_contexts = nullptr;
/**
 * Incremented when the contexts are freed. Threads keep their #assigned_context after #GPU_exit,
 * and the GPU module can be initialized again in the same process (by the GPU tests for every test
 * suite, and by the animation player when files are dropped onto it). Old contexts must then
 * neither be used nor given back.
 */
static std::atomic<int> contexts_generation = 0;
/** Number of scopes that activated the context assigned to their thread. */
static std::atomic<int> active_scopes = 0;

struct AssignedContext {
  GPUSecondaryContextData data;
  int generation = 0;

  /** Give the context back when the thread exits. This doesn't use the GPU. */
  ~AssignedContext()
  {
    if (data.gpu_context == nullptr) {
      return;
    }
    std::scoped_lock lock(mutex);
    if (thread_contexts && generation == contexts_generation) {
      thread_contexts->unassigned.push(data);
    }
  }
};

static thread_local AssignedContext assigned_context;

void GPU_thread_contexts_ensure(const int count)
{
  BLI_assert(BLI_thread_is_main());
  BLI_assert(GPU_is_init());
  /* OpenGL already has a context for every window, and allocating many more can fail. */
  if (!ELEM(GPU_backend_get_type(), GPU_BACKEND_METAL, GPU_BACKEND_VULKAN)) {
    return;
  }
  if (thread_contexts == nullptr) {
    std::scoped_lock lock(mutex);
    thread_contexts = MEM_new<ThreadContexts>(__func__);
  }
  /* Only the main thread changes the context list, so it can be read without the lock. */
  while (thread_contexts->contexts.size() < count) {
    const GPUSecondaryContextData data = GPU_create_secondary_context();
    std::scoped_lock lock(mutex);
    thread_contexts->contexts.append(data);
    thread_contexts->unassigned.push(data);
  }
}

/** Get the context assigned to the current thread, assigning one when necessary. */
static const GPUSecondaryContextData *thread_context_ensure()
{
  AssignedContext &assigned = assigned_context;
  if (assigned.data.gpu_context && assigned.generation == contexts_generation) {
    return &assigned.data;
  }
  std::scoped_lock lock(mutex);
  if (thread_contexts == nullptr || thread_contexts->unassigned.is_empty()) {
    return nullptr;
  }
  assigned.data = thread_contexts->unassigned.pop();
  assigned.generation = contexts_generation;
  return &assigned.data;
}

ThreadContextScope::ThreadContextScope()
{
  if (GPU_context_active_get()) {
    GPU_render_begin();
    is_active_ = true;
    return;
  }
  const GPUSecondaryContextData *context = thread_context_ensure();
  if (context == nullptr) {
    return;
  }
  previous_ghost_context_ = GHOST_IContext::getActiveDrawingContext();
  /* Same as #GPU_render_begin, but the render boundary has to include the activation (for the
   * Metal autorelease pool) while the printf buffer belongs to the activated context. */
  GPUBackend::get()->render_begin();
  GPU_activate_secondary_context(*context);
  printf_begin(Context::get());
  active_scopes++;
  is_active_ = true;
  activated_context_ = true;
}

ThreadContextScope::~ThreadContextScope()
{
  if (!is_active_) {
    return;
  }
  if (!activated_context_) {
    GPU_render_end();
    return;
  }
  const GPUSecondaryContextData &context = assigned_context.data;
  BLI_assert(GPU_context_active_get() == context.gpu_context);
  printf_end(Context::get());
  GPU_deactivate_secondary_context(context);
  if (previous_ghost_context_) {
    previous_ghost_context_->activateDrawingContext();
  }
  GPUBackend::get()->render_end();
  active_scopes--;
}

}  // namespace blender::gpu

namespace blender {

void gpu_thread_contexts_free()
{
  using namespace gpu;
  BLI_assert(BLI_thread_is_main());
  BLI_assert(active_scopes == 0);
  ThreadContexts *contexts;
  {
    std::scoped_lock lock(mutex);
    contexts = std::exchange(thread_contexts, nullptr);
    contexts_generation++;
  }
  if (contexts == nullptr) {
    return;
  }
  for (GPUSecondaryContextData &data : contexts->contexts) {
    GPU_destroy_secondary_context(data);
  }
  MEM_delete(contexts);
}

}  // namespace blender
