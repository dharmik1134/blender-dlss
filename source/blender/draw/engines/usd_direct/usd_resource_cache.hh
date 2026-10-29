/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <string>

#include "BLI_function_ref.hh"
#include "BLI_string_ref.hh"

#include "usd_geometry_processor.hh"

#include "../../../io/usd/usd_stage_eval.hh"

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>

namespace blender::draw::usd_direct {

/**
 * Normalize a stage filepath to the same absolute form used as the stage-cache and
 * geometry-cache key. Shared so the per-stage static-analysis cache keys in lockstep with the
 * stage cache.
 */
std::string usd_normalized_stage_filepath(StringRef absolute_stage_filepath);

/**
 * One user of the shared io/usd stage cache. Acquiring opens the stage on first use; the
 * destructor releases the user. The first lease for a path also pins the stage until
 * #usd_stage_invalidate or #usd_stage_cache_clear, so the conversion jobs, which take a lease per
 * frame, do not re-parse a large `.usda` stage each time.
 *
 * Safe to create on worker threads (the conversion jobs open stages off the main thread).
 */
class UsdStageLease {
 public:
  UsdStageLease() = default;
  /** Acquire the stage for \a absolute_stage_filepath, normalized to the cache key form. */
  explicit UsdStageLease(StringRef absolute_stage_filepath);
  UsdStageLease(UsdStageLease &&other);
  UsdStageLease &operator=(UsdStageLease &&other);
  UsdStageLease(const UsdStageLease &) = delete;
  UsdStageLease &operator=(const UsdStageLease &) = delete;
  ~UsdStageLease();

  /** Null when the file is missing or cannot be parsed, see #status. */
  const pxr::UsdStageRefPtr &stage() const
  {
    return stage_;
  }
  io::usd::StageOpenStatus status() const
  {
    return status_;
  }

 private:
  pxr::UsdStageRefPtr stage_;
  io::usd::StageOpenStatus status_ = io::usd::StageOpenStatus::Missing;
};

/**
 * Refresh the stage for \a absolute_stage_filepath after an on-disk edit: reload it in place for
 * current holders, make the next acquire open a fresh stage, and drop its static-analysis entry.
 */
void usd_stage_invalidate(StringRef absolute_stage_filepath);

/** Drop every cached stage and static-analysis entry. For shutdown and tests. */
void usd_stage_cache_clear();

struct GeometryCacheKey {
  std::string absolute_stage_filepath;
  std::string prim_path_filter;
  pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default();
  std::string prim_path;

  GeometryCacheKey() = default;
  GeometryCacheKey(StringRef stage_filepath,
                   StringRef blend_basepath,
                   StringRef prim_path_filter,
                   pxr::UsdTimeCode time_code,
                   StringRef prim_path);

  uint64_t hash() const;

  friend bool operator==(const GeometryCacheKey &a, const GeometryCacheKey &b)
  {
    return a.absolute_stage_filepath == b.absolute_stage_filepath &&
           a.prim_path_filter == b.prim_path_filter && a.time_code == b.time_code &&
           a.prim_path == b.prim_path;
  }

  friend bool operator!=(const GeometryCacheKey &a, const GeometryCacheKey &b)
  {
    return !(a == b);
  }
};

/**
 * Raw live-change input handed to the dirty-scope classifier.
 *
 * Carries whatever a notice source (USD `TfNotice`, file-watch poll, or manual refresh) could
 * extract about a change. A file-watch poll only knows the affected stage filepath, so every
 * optional field is left empty and the classifier falls back to a bounded stage-level scope. A
 * finer source can populate the optional prim/material/time fields to drive a narrower scope.
 */
struct DirtyNotice {
  /* Resolved absolute stage filepath whose composed data changed. Required. */
  std::string absolute_stage_filepath;
  /* Prim-path filter the affected scene loaded with, when known. Empty means "any filter". */
  std::string prim_path_filter;
  /* Source prim path that changed, when a notice can localize it. Empty means "any prim". */
  std::string source_prim_path;
  /* Material prim path that changed, when known. Empty means "no specific material". */
  std::string material_path;
  /* Sampled USD time code that changed, when a notice can localize it. */
  pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default();
  bool has_time_code = false;

  /* Change-kind hints a localized notice source can populate. Ignored for non-localized notices,
   * which the classifier widens to cover every kind. */
  bool affects_geometry = false;
  bool affects_transform = false;
  bool affects_visibility = false;
  bool affects_purpose = false;
  bool affects_material = false;
  bool affects_time_samples = false;
  bool affects_asset = false;

  /* Whether the notice source could localize the change below stage granularity. A bare
   * file-watch poll cannot, so this stays false and the classifier widens to the whole stage. */
  bool localized = false;
};

/**
 * Narrowed dirty scope produced by classifying a #DirtyNotice.
 *
 * Describes both which cache dimensions a change touched and the narrowest practical cache filter
 * to invalidate. An empty optional filter field matches "any value" for that dimension.
 */
struct DirtyScope {
  std::string absolute_stage_filepath;
  std::string prim_path_filter;
  std::string source_prim_path;
  std::string material_path;
  pxr::UsdTimeCode time_code = pxr::UsdTimeCode::Default();
  bool has_time_code = false;

  /* Change-kind classification. Drives which caches are invalidated. */
  bool affects_geometry = false;
  bool affects_transform = false;
  bool affects_visibility = false;
  bool affects_purpose = false;
  bool affects_material = false;
  bool affects_time_samples = false;
  bool affects_asset = false;

  /* False when the notice lacked enough information to localize and a bounded stage-level
   * invalidation is required. */
  bool localized = false;

  /* Whether any geometry-affecting dimension changed (geometry, transform, visibility, purpose,
   * time samples, or asset-backed payload data). */
  bool affects_geometry_cache() const
  {
    return affects_geometry || affects_transform || affects_visibility || affects_purpose ||
           affects_time_samples || affects_asset;
  }

  /* Whether material/texture cache entries should be invalidated. */
  bool affects_material_cache() const
  {
    return affects_material || affects_asset;
  }
};

/**
 * Classify a raw dirty notice into the narrowest practical dirty scope.
 *
 * Small and inspectable: a notice that cannot be localized (typical file-watch poll, or a
 * payload/reference/asset-resolver change) is widened to a bounded stage-level scope covering all
 * change kinds. A localized notice carries through its prim-path filter, source prim, time code,
 * and material path so callers can invalidate only the affected entries.
 */
DirtyScope classify_dirty_notice(const DirtyNotice &notice);

struct GeometryCacheStats {
  int total_entries = 0;
  int live_entries = 0;
  int unreferenced_entries = 0;
  int active_references = 0;
};

static constexpr int geometry_cache_stale_frame_threshold = 60;

/* Main thread only. */
GeometryData *geometry_cache_acquire(const GeometryCacheKey &key,
                                     FunctionRef<GeometryData *()> create_fn);
/* Moves one active reference to `new_key` while preserving an unreferenced clone at `old_key`.
 * Returns an existing `new_key` entry on cache hit, or the moved old geometry on cache miss.
 * nullptr means no cache state changed. */
GeometryData *geometry_cache_rekey_reference_and_stash_old(
    const GeometryCacheKey &old_key,
    const GeometryCacheKey &new_key,
    FunctionRef<GeometryData *(const GeometryData &)> copy_old_fn,
    bool &r_moved_old_geometry);
GeometryData *geometry_cache_replace(const GeometryCacheKey &key,
                                     FunctionRef<GeometryData *()> create_fn);
void geometry_cache_release(const GeometryCacheKey &key);
void geometry_cache_mark_used(const GeometryCacheKey &key, int current_frame);
int geometry_cache_evict_stale(int current_frame);
void geometry_cache_invalidate_stage(StringRef absolute_stage_filepath);
void cache_invalidate_stage(const std::string &stage_path);

/**
 * Invalidate geometry cache entries matching a classified dirty scope.
 *
 * Only unreferenced entries are dropped; live scene references survive so unrelated scenes keep
 * drawing. The scope filters by absolute stage filepath and, when present, by prim-path filter,
 * USD time code, and source prim path. An empty filter field matches any value, so a non-localized
 * scope reduces to a stage-level invalidation. Returns the number of entries removed. No-op when
 * the scope does not affect geometry-cache dimensions.
 */
int geometry_cache_invalidate_scope(const DirtyScope &scope);

GeometryCacheStats geometry_cache_stats_for_tests();

/**
 * Free every geometry-cache entry (CPU mesh arrays and any GPU batches) and the per-stage
 * static-analysis cache. Called at process shutdown and by tests for isolation; the caller must be
 * on the main thread with a GPU context active when cached batches need releasing.
 */
void geometry_cache_clear();
void geometry_cache_clear_for_tests();

}  // namespace blender::draw::usd_direct
