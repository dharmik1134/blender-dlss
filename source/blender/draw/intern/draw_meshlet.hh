/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw
 */

#pragma once

#include <memory>

#include "BLI_math_vector.hh"
#include "BLI_span.hh"
#include "GPU_batch.hh"
#include "MEM_guardedalloc.h"
#include "draw_shader_shared.hh"

namespace blender::draw {

/**
 * Wrapper around a #gpu::Batch, owning or borrowing it including drawing ranges.
 */
struct Batch {
 private:
  friend class Manager;

  /** GPU batch wrapped by this draw-batch. */
  gpu::Batch *gpu_batch_ = nullptr;
  /** Whether the batch is owned by this draw-batch and discarded on destruction. */
  bool owns_batch_ = false;
  /**
   * When not #GPU_PRIM_NONE, this draw-batch is procedural: no #gpu::Batch is stored and the batch
   * is resolved from the active GPU context on every access (see #gpu_batch()).
   */
  GPUPrimType batch_prim_ = GPU_PRIM_NONE;

  /** Bounds and draw range of the whole batch, or of the whole procedural primitive. */
  DrawMeshlet meshlet_;
  /**
   * Meshlets covering #batch_. Empty until a mesh carries more than one, in which case this
   * spans them and #meshlet_ is unused. Reserved for meshlet splitting.
   */
  Span<DrawMeshlet> meshlets_;
  /**
   * The manager `sync_counter_` of the sync in which #meshlets() was last registered; 0 = never
   * registered. Per-manager stamping keeps a mesh registered once per manager, even when several
   * managers (viewports) draw it.
   */
  uint meshlet_registered_sync_ = 0;
  /**
   * First #MeshletID of the registered meshlets. Valid while #meshlet_registered_sync_ matches
   * the manager's current sync counter.
   */
  MeshletID meshlet_id_ = 0;
  /**
   * The last (batch, resource) pair registered into the instance buffer, and its first
   * `MeshletInstance` index. Valid while #meshlet_registered_sync_ matches the manager's sync
   * counter; used to skip re-appending the same pair when a batch is registered for a resource
   * more than once (e.g. several prototypes compacting into one group).
   */
  uint meshlet_instance_res_ = 0;
  MeshletID meshlet_instance_first_ = 0;

 public:
  MEM_CXX_CLASS_ALLOC_FUNCS("Batch")

  /**
   * Wraps \a batch. Takes ownership by default; pass `owns_batch = false` for batches owned by
   * other data (motion paths) that must outlive every command referencing them.
   *
   * Prefills #meshlet_ from the batch's draw parameters and encodes \a bounding_sphere into
   * #meshlet_.packed_bounds.
   */
  Batch(gpu::Batch *batch, bool owns_batch = true, float4 bounding_sphere = float4(0.0f));
  /**
   * Creates a procedural draw-batch.
   *
   * The underlying batch is resolved from the active GPU context on access (see #gpu_batch()), so
   * the same draw-batch can be safely shared across threads and contexts.
   *
   * The procedural batch is a per-context dummy whose draw count is supplied per call, not by
   * the batch, so #meshlet_ is left empty.
   *
   * \a batch_prim must not be #GPU_PRIM_NONE, which is reserved as the sentinel for regular
   * (non-procedural) draw-batches.
   */
  explicit Batch(GPUPrimType batch_prim);

  ~Batch()
  {
    if (owns_batch_) {
      GPU_BATCH_DISCARD_SAFE(gpu_batch_);
    }
    gpu_batch_ = nullptr;
  }

  Batch(const Batch &) = delete;
  Batch &operator=(const Batch &) = delete;
  Batch(Batch &&) = delete;
  Batch &operator=(Batch &&) = delete;

  /**
   * Resolve the underlying #gpu::Batch.
   *
   * For procedural batches this fetches the #gpu::Batch from the active GPU context, so the result
   * follows context and thread switches. For regular draw-batches it returns the wrapped batch.
   */
  gpu::Batch *gpu_batch() const;
  /** Meshlets of this mesh. Never empty for a mesh with geometry. */
  Span<DrawMeshlet> meshlets() const
  {
    return meshlets_.is_empty() ? Span<DrawMeshlet>(&meshlet_, 1) : meshlets_;
  }

  /**
   * (Re)fill #meshlet_ from #gpu_batch()'s draw parameters.
   *
   * \a bounding_sphere is in object space. Its encoding into #meshlet_.packed_bounds is a full
   * AABB at 5 bits per axis-value quantized against the object's own bounds; see
   * `draw::DrawMeshlet`.
   *
   * The batch may be in the `DRW_batch_request` state (no geometry yet); the meshlet is then
   * left empty, and the cache owner calls this again after the batch has been filled.
   */
  void meshlet_resync(float4 bounding_sphere);

  static inline void clear(Batch *batch)
  {
    if (batch) {
      BLI_assert(batch->owns_batch_);
      GPU_BATCH_CLEAR_SAFE(batch->gpu_batch_);
      batch->meshlet_ = DrawMeshlet();
    }
  }
};

using BatchPtr = std::unique_ptr<Batch>;

/**
 * Create a #BatchPtr that takes ownership of \a batch.
 */
inline BatchPtr make_batch(gpu::Batch *batch)
{
  return std::make_unique<Batch>(batch);
}

/**
 * Create a #BatchPtr that borrows \a batch.
 *
 * Use this for batches that are not owned by the draw system but that need a #Batch to outlive
 * the command recording, e.g. motion path batches.
 */
inline BatchPtr make_batch_borrowed(gpu::Batch *batch)
{
  return std::make_unique<Batch>(batch, /*owns_batch=*/false);
}

}  // namespace blender::draw
