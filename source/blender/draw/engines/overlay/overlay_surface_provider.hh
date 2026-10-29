/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup overlay
 *
 * External surface providers let render engines that draw geometry outside of the depsgraph
 * (e.g. USD Direct) contribute to the overlay depth pre-pass. The overlay engine rebuilds the
 * viewport depth from a depsgraph-object-only pre-pass whenever it cannot trust the render
 * engine's depth (for example when viewport resolution scaling is active, which is the default on
 * hiDPI displays). Without a hook here, external geometry is missing from that rebuilt depth and
 * depth-tested overlays such as the floor grid draw on top of it.
 */

#pragma once

#include "BLI_math_matrix_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_vector.hh"

#include "draw_handle.hh"
#include "draw_pass.hh"

struct Scene;

namespace blender::draw {
class Manager;
}

namespace blender::draw::overlay {

using namespace blender::draw;

struct ExternalBoundsContext {
  virtual void add_box(const float4x4 &object_to_world, const float4 &color) = 0;
  virtual ~ExternalBoundsContext() = default;
};

/**
 * Lets a #SurfaceProvider submit selectable geometry into the overlay selection pre-pass without
 * depending on the overlay/select engine internals. The provider supplies an already-encoded
 * `object_id | (sub_object_id << 16)` selection id per draw; the implementation registers it with
 * the selection-id map and records a draw using the conservative depth shader so a GPU pick can
 * resolve back to the provider's id. Used only while drawing for selection; in display mode the
 * provider uses #SurfaceProvider::sync_depth_prepass instead.
 */
struct SurfaceSelectionContext {
  /**
   * Append a selection draw for \a batch at \a handle, tagged with the caller's encoded
   * \a select_id. The implementation owns the shader and expanded-draw details.
   */
  virtual void draw(draw::Batch *batch, const ResourceHandleRange &handle, uint32_t select_id) = 0;
  virtual ~SurfaceSelectionContext() = default;
};

/**
 * Lets a #SurfaceProvider submit its currently-selected geometry into the overlay's selection
 * outline pass without depending on the overlay engine internals. The provider supplies a batch
 * and a world-space transform per highlighted draw; the implementation registers the resource
 * handle and records the draw with the outline pre-pass shader so the selected geometry gets the
 * standard selection outline. Used only in display mode (never while drawing for selection).
 */
struct SurfaceHighlightContext {
  /**
   * Append a highlight draw for \a batch placed at \a transform, using the active-object outline
   * color when \a is_active. The implementation owns the resource-handle registration and shader.
   */
  virtual void draw(draw::Batch *batch, const float4x4 &transform, bool is_active) = 0;
  virtual ~SurfaceHighlightContext() = default;
};

/**
 * Implemented by external engines that want their geometry present in the overlay depth
 * pre-pass. Called during the overlay engine's end-sync, before the shared draw #Manager
 * finishes its sync, so providers may register resource handles and append draws.
 */
struct SurfaceProvider {
  /**
   * Append depth-only draws for \a scene into \a depth_ps. Use \a manager to register the
   * resource handles for the submitted batches. \a depth_ps is the overlay's mesh depth
   * pre-pass sub (uses the `overlay_depth_mesh` shader, which only needs a `pos` attribute and
   * the model matrix from the resource handle).
   */
  virtual void sync_depth_prepass(Manager &manager,
                                  const Scene *scene,
                                  PassMain::Sub &depth_ps) = 0;
  /**
   * Append selectable geometry for \a scene into the overlay selection pre-pass. Called only while
   * drawing for selection. The provider submits its draws through \a selection_context, which owns
   * the selection-id registration and conservative draw details. Default: not selectable.
   */
  virtual void sync_selection_prepass(Manager & /*manager*/,
                                      const Scene * /*scene*/,
                                      SurfaceSelectionContext & /*selection_context*/)
  {
  }
  /**
   * Append the provider's currently-selected geometry for \a scene into the overlay selection
   * outline pass. Called only in display mode (not while drawing for selection). The provider
   * submits its highlighted draws through \a highlight_context, which owns the resource-handle
   * registration and outline draw details. Default: nothing highlighted.
   */
  virtual void sync_selection_highlight(Manager & /*manager*/,
                                        const Scene * /*scene*/,
                                        SurfaceHighlightContext & /*highlight_context*/)
  {
  }
  virtual void sync_bounds(Manager & /*manager*/,
                           const Scene * /*scene*/,
                           ExternalBoundsContext & /*bounds_context*/)
  {
  }
  virtual ~SurfaceProvider() = default;
};

void register_surface_provider(SurfaceProvider *provider);
void unregister_surface_provider(SurfaceProvider *provider);
Vector<SurfaceProvider *> surface_providers_snapshot();

}  // namespace blender::draw::overlay
