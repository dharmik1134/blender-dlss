/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <string>

#include "BLI_map.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include "usd_stage_reader.hh"

#ifdef WITH_USD

#  include "../../../io/usd/usd_stage_eval.hh"

#  include <pxr/usd/sdf/path.h>
#endif

namespace blender::draw::usd_direct {

/**
 * Process-wide, thread-safe, absolute-filepath-keyed cache of frame-invariant per-stage
 * static-analysis products.
 *
 * Co-located with the already-shipped stage cache (`UsdStageLease` in `usd_resource_cache`)
 * and invalidated in lockstep with it: `cache_invalidate_stage` drops the matching static
 * entry, and `usd_stage_cache_clear` clears the whole static cache, so cached static data never
 * outlives a stage edit/`Reload`.
 *
 * `StageStaticData` holds the per-stage frame-invariant derived data (converted meshes,
 * skel tables, cached bounds, and so on) that per-frame extraction reuses instead of recomputing.
 *
 * Thread-safety contract: the map is mutex-guarded. Per-prim sub-entries inside `StageStaticData`
 * are built once during the single-threaded extraction pass, before the `parallel_for` over
 * skeletons. The cache map must NOT be mutated (no `acquire`/insert) concurrently with a parallel
 * read section for the same stage. Readers in the parallel section take only `const
 * StageStaticData &` (shared/read access), so the const references handed to worker threads stay
 * valid.
 */
struct StageStaticData {
  /* Per-source-prim cache of the converted `MeshData` groups for prims whose
   * geometry is frame-invariant (fully-static or xform-only). Keyed by the
   * source mesh prim path, before per-material group chunking renames the copies. A prim that
   * splits across material subsets stores all of its groups in the value vector, in extraction
   * order.
   *
   * On a cache hit the caller re-uses these copies instead of re-reading points, re-expanding
   * primvars, and re-converting. Fully-static prims adopt the copies verbatim; xform-only prims
   * adopt the cached geometry and overwrite only the per-frame world transform.
   *
   * Built once during the single-threaded extraction pass and read-only thereafter, matching the
   * thread-safety contract below.
   */
  Map<std::string, Vector<MeshData>> static_meshes;

  /**
   * Look up the cached static-mesh groups for `source_prim_path`, or nullptr if not cached yet.
   */
  const Vector<MeshData> *static_mesh(const std::string &source_prim_path) const
  {
    return static_meshes.lookup_ptr(source_prim_path);
  }

  /**
   * Insert (overwriting any prior value) the static-mesh groups for `source_prim_path`.
   */
  void set_static_mesh(const std::string &source_prim_path, Vector<MeshData> groups)
  {
    static_meshes.add_overwrite(source_prim_path, std::move(groups));
  }

  /**
   * Frame-invariant local-space bounding box of a point-based prim whose `points` attribute does
   * not time-vary.
   *
   * Only the local box (`center` / `half_extent`, in the prim's own space) is cached. The
   * per-frame world `transform` and the later `apply_stage_transform_to_bounds` composition are
   * always applied fresh, so an xform-animated static-points prim stays correct while skipping the
   * full points read and min/max scan. Only boxes that passed the non-finite guard are ever
   * stored, so a cache hit is always valid.
   */
  struct CachedBounds {
    float3 center;
    float3 half_extent;
  };

  /**
   * Per-prim cache of the frame-invariant local-space bounding box for point-based prims drawn in
   * bounds mode whose `points` are static. Keyed by the prim path (not the mesh-group path):
   * bounds cover all `UsdGeomPointBased` prims, including ones never mesh-extracted, so this is
   * orthogonal to `static_meshes`.
   *
   * Built once during the single-threaded per-frame bounds pass (which runs before the
   * `parallel_for`) and read-only thereafter, matching the thread-safety contract below.
   */
  Map<std::string, CachedBounds> static_bounds_by_prim_path;

  /**
   * Look up the cached static local box for `prim_path`, or nullptr if not cached yet.
   */
  const CachedBounds *static_bounds(const std::string &prim_path) const
  {
    return static_bounds_by_prim_path.lookup_ptr(prim_path);
  }

  /**
   * Insert (overwriting any prior value) the static local box for `prim_path`.
   */
  void set_static_bounds(const std::string &prim_path, CachedBounds bounds)
  {
    static_bounds_by_prim_path.add_overwrite(prim_path, bounds);
  }

  /**
   * The converted chunks of a mesh whose topology is constant while its points deform, with the
   * topology they were converted from. Each chunk holds all points of the mesh in their original
   * order, so on a later frame with the same topology only the positions and the motion data of
   * the chunks need refreshing.
   */
  struct CachedDeformingMesh {
    /** One chunk per material that has faces, in conversion order. */
    Vector<MeshData> groups;
    /** Face offsets and corner vertices of the mesh the groups were converted from. */
    Vector<int> face_offsets;
    Vector<int> corner_verts;
    int verts_num = 0;
  };

  /**
   * Per-source-prim cache of the converted chunks for prims whose topology is frame-invariant but
   * whose geometry deforms (POINTS or SKEL animated, no TOPOLOGY). Keyed by the source mesh prim
   * path, like `static_meshes`.
   *
   * Built once during the single-threaded extraction pass and read-only thereafter, matching the
   * thread-safety contract below.
   */
  Map<std::string, CachedDeformingMesh> deforming_meshes;

  /**
   * Look up the cached chunks for `source_prim_path`, or nullptr if not cached yet.
   */
  const CachedDeformingMesh *deforming_mesh(const std::string &source_prim_path) const
  {
    return deforming_meshes.lookup_ptr(source_prim_path);
  }

  /**
   * Insert (overwriting any prior value) the cached chunks for `source_prim_path`.
   */
  void set_deforming_mesh(const std::string &source_prim_path, CachedDeformingMesh mesh)
  {
    deforming_meshes.add_overwrite(source_prim_path, std::move(mesh));
  }

  /**
   * Cached per-root authored time samples. The sorted/deduped union of authored
   * sample times for a subtree is frame-invariant, so the full-tree walk
   * (`gather_authored_time_samples`) is run once per requested root and reused by the motion-blur
   * neighborhood resolution. Keyed by the root prim path.
   *
   * Built once during the single-threaded extraction pass and read-only thereafter, matching the
   * thread-safety contract below.
   */
  Map<std::string, Vector<double>> authored_time_samples_by_root;

  /**
   * Look up the cached authored time samples for `root_prim_path`, or nullptr if not gathered yet.
   */
  const Vector<double> *authored_time_samples(const std::string &root_prim_path) const
  {
    return authored_time_samples_by_root.lookup_ptr(root_prim_path);
  }

  /**
   * Insert (overwriting any prior value) the authored time samples for `root_prim_path`.
   */
  void set_authored_time_samples(const std::string &root_prim_path, Vector<double> samples)
  {
    authored_time_samples_by_root.add_overwrite(root_prim_path, std::move(samples));
  }

#ifdef WITH_USD
  /**
   * The frame-invariant skeleton data of a stage subtree. `built` distinguishes "not yet
   * computed" from "computed and found no bindings", so an empty result is cached once.
   */
  struct CachedSkelContext {
    bool built = false;
    io::usd::SkelEvalContext context;
  };

  /** Per (stage, requested-root) skel context, keyed by the root prim path. */
  Map<std::string, CachedSkelContext> skel_contexts;

  /** Get-or-create the skel context for \a root_prim_path. */
  CachedSkelContext &skel_context_for_build(const std::string &root_prim_path)
  {
    return skel_contexts.lookup_or_add_default(root_prim_path);
  }
#endif
};

/**
 * Get-or-build the owned `StageStaticData` for `absolute_filepath`.
 *
 * Keyed by the same normalized absolute filepath as `usd_stage_cache`, so the two caches never
 * diverge. The payload is heap-owned, so the returned reference stays valid across later acquires
 * of other stages and is invalidated only when this stage's entry is invalidated or the cache is
 * cleared. Must not run concurrently with a parallel read section for the same stage (see the
 * thread-safety contract above).
 */
StageStaticData &usd_stage_static_cache_acquire(StringRef absolute_filepath);

/** Drop the cached static-analysis entry for `absolute_filepath`. */
void usd_stage_static_cache_invalidate(StringRef absolute_filepath);

/** Drop every cached static-analysis entry. For shutdown and tests. */
void usd_stage_static_cache_clear();

/** Number of cached static-analysis entries. For tests. */
int usd_stage_static_cache_size_for_tests();

}  // namespace blender::draw::usd_direct
