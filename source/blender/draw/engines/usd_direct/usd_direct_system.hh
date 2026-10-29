/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "BLI_hash.hh"
#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_set.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

#include "usd_time_mapping.hh"

struct ThreadQueue;

namespace blender {
struct bContext;
struct Collection;
struct Main;
struct Scene;
struct wmWindowManager;
}  // namespace blender

namespace blender::draw::usd_direct {

class USDDirectDraw;
class USDGeometryProcessor;
class USDStageReader;
struct GeometryData;
struct DirtyScope;

/* Copied from scene settings when scheduling; immutable for the worker. */
struct USDConversionSettings {
  std::string stage_filepath;
  std::string stage_prim_path;
  double scene_frame = 0.0;
  USDTimeMappingConfig time_mapping;
  int purpose_bits = 0;
  int draw_mode = 0;
  bool enabled = false;
  bool auto_update = false;

  bool operator==(const USDConversionSettings &other) const
  {
    return stage_filepath == other.stage_filepath && stage_prim_path == other.stage_prim_path &&
           scene_frame == other.scene_frame && time_mapping == other.time_mapping &&
           purpose_bits == other.purpose_bits && draw_mode == other.draw_mode &&
           enabled == other.enabled && auto_update == other.auto_update;
  }

  bool operator!=(const USDConversionSettings &other) const
  {
    return !(*this == other);
  }
};

/** Identifies a USD source: the Collection whose importer references the stage. */
struct USDSourceKey {
  const Collection *collection = nullptr;

  uint64_t hash() const
  {
    return get_default_hash(collection);
  }

  bool operator==(const USDSourceKey &other) const
  {
    return collection == other.collection;
  }

  bool operator!=(const USDSourceKey &other) const
  {
    return !(*this == other);
  }
};

/** A source as loaded for one scene; the unit that jobs and pending requests are tracked by. */
struct USDJobKey {
  Scene *scene = nullptr;
  USDSourceKey source;

  uint64_t hash() const
  {
    return get_default_hash(scene, source);
  }

  bool operator==(const USDJobKey &other) const
  {
    return scene == other.scene && source == other.source;
  }
};

/** A prim subtree a targeted job loads, and the time code it samples it at. */
struct USDTargetPrim {
  std::string prim_path;
  double time_code = 0.0;

  bool operator==(const USDTargetPrim &other) const
  {
    return prim_path == other.prim_path && time_code == other.time_code;
  }
};

/** Conversion settings of a source: its Collection importer. */
USDConversionSettings conversion_settings_for_source(Scene *scene, const USDSourceKey &source);

enum class USDJobRequestSource {
  Manual,
  AutoRefresh,
};

/** Load status of a source, from its importer runtime. */
int usd_source_load_state(const Scene *scene, const USDSourceKey &source);
int usd_source_error_state(const Scene *scene, const USDSourceKey &source);

/* Singleton owner for USD Direct draw providers and WM job state. */
class USDDirectSystem {
 public:
  /**
   * Access the global singleton instance.
   * Must be called from the main thread before any worker access.
   * Initialize at Blender startup, not lazily.
   */
  static USDDirectSystem &get_instance();

  /**
   * Initialize the system at Blender startup.
   * Should be called once during application initialization.
   */
  static void initialize();

  /**
   * Shutdown the system and cleanup all resources.
   * The window manager is needed while jobs can still be active, so callbacks finish before
   * provider and reader teardown.
   */
  static void shutdown(wmWindowManager *wm = nullptr);

  /**
   * Free the process-wide USD Direct caches (stage, per-stage static analysis, geometry, and
   * material). Safe to call whether or not the system was ever initialized: the depsgraph-driven
   * background-load path populates these caches without constructing the singleton, so they must
   * be released at exit independently of #shutdown to avoid being reported as unfreed memory.
   * Must run on the main thread, and (when cached GPU batches/textures exist) with a GPU context
   * active.
   */
  static void free_process_caches();

  USDDirectDraw *get_provider() const
  {
    return provider_;
  }

  USDGeometryProcessor *get_processor() const
  {
    return processor_;
  }

  /* Shared by WM jobs. USD Direct jobs use one WM job type, which serializes worker
   * load_stage*() calls; shutdown kills active jobs before deleting the reader. */
  USDStageReader *get_reader() const
  {
    return reader_;
  }

  /**
   * Stop all USD Direct WM jobs and drop pending requests.
   */
  void kill_all_jobs(wmWindowManager *wm);

  /**
   * Stop all USD Direct WM jobs and release every scene's records, requests, watches and dirty
   * state. For when the scenes are freed without the per-scene free hook (file read).
   */
  void clear_all_scene_data(wmWindowManager *wm);

  /**
   * Stop USD Direct WM jobs for every source of a scene and drop its pending requests.
   */
  void kill_jobs_for_scene(wmWindowManager *wm, Scene *scene);

  /**
   * Stop the WM job of a single source and drop its pending request. Other sources of the scene
   * are left alone.
   */
  void kill_jobs_for_source(wmWindowManager *wm, Scene *scene, const USDSourceKey &source_key);

  /**
   * Schedule a background conversion job for a source of the given scene.
   * Cancels any existing job for the same source and clears only that source's records before
   * starting a new one. Main thread only.
   *
   * \param wm: Window manager (for job scheduling)
   * \param scene: Scene the source is shown in
   * \param source_key: Source to load
   */
  void schedule_conversion(wmWindowManager *wm,
                           Scene *scene,
                           const USDSourceKey &source_key,
                           bool invalidate_stage_cache = false,
                           USDJobRequestSource source = USDJobRequestSource::Manual);

  /**
   * Clear all geometry data for a specific scene.
   * Main thread only (GPU resource cleanup).
   */
  void clear_scene_data(Scene *scene);

  /**
   * Clear the geometry, status, pending request and watch of one source of a scene. Other sources
   * are left alone. Main thread only.
   */
  void clear_source_data(Scene *scene, const USDSourceKey &source);

  /**
   * Request a job to be scheduled for the given scene.
   * Sets a pending flag that will be checked during next sync_and_draw.
   * Safe to call from RNA callbacks (no context needed).
   */
  void request_job_for_scene(Scene *scene,
                             const USDSourceKey &source_key,
                             bool invalidate_stage_cache = false,
                             const char *reason = "unspecified",
                             USDJobRequestSource source = USDJobRequestSource::Manual);

  /**
   * Request a targeted conversion job for one structurally animated prim subtree.
   *
   * Unlike #request_job_for_scene, this keeps the scene cache live and streams the converted
   * prim subset back into the records of the source that are mapped to \a time_code. The job
   * samples the prim at \a time_code. Main thread only.
   */
  void request_job_for_prim(Scene *scene,
                            const USDSourceKey &source_key,
                            StringRef prim_path,
                            double time_code,
                            bool invalidate_stage_cache = false,
                            const char *reason = "unspecified",
                            USDJobRequestSource source = USDJobRequestSource::Manual);

  /**
   * Check whether a conversion job is currently active for this source.
   * Main thread only.
   */
  bool has_active_job(Scene *scene, const USDSourceKey &source_key) const;

  /**
   * Clear active-job tracking for a source after its WM job has finished or been freed.
   * Main thread only.
   */
  void finish_job_for_source(Scene *scene, const USDSourceKey &source_key);

  /**
   * Request jobs for already-enabled USD background scenes after file load/startup.
   * Runtime GPU caches are not saved in blend files, so enabled scenes need a fresh
   * background conversion even if their saved load state says they were loaded.
   */
  void request_initial_scene_jobs(Main *bmain, wmWindowManager *wm);

  /**
   * Check if a scene has a pending job request.
   * Used by sync_and_draw to schedule deferred jobs.
   */
  bool has_pending_job_request(Scene *scene, const USDSourceKey &source_key) const;

  /** Test/debug helpers for inspecting whether a queued request is targeted. */
  bool pending_job_request_is_targeted(Scene *scene, const USDSourceKey &source_key) const;
  Vector<std::string> pending_job_request_prim_paths(Scene *scene,
                                                     const USDSourceKey &source_key) const;
  /** The time codes a queued targeted request samples \a prim_path at. */
  Vector<double> pending_job_request_time_codes(Scene *scene,
                                                const USDSourceKey &source_key,
                                                StringRef prim_path) const;

  /**
   * Process pending job requests and schedule jobs.
   * Called from sync_and_draw when window manager is available.
   * Main thread only.
   */
  void process_pending_jobs(wmWindowManager *wm);

  /**
   * Start live change tracking for a source of a scene.
   *
   * Only registers when the source is enabled, has auto-update on and a resolvable stage filepath;
   * otherwise any watch of the source is removed. Captures the resolved stage filepath, root prim,
   * time/purpose/draw-mode identity, and the current on-disk modification time so later polls can
   * detect reload-relevant changes. A re-register with different identity replaces the previous
   * record. Main thread only.
   */
  void register_live_watch(Scene *scene, const USDSourceKey &source_key);

  /**
   * Tear down live change tracking for a source.
   * Safe to call when no watch is registered. Main thread only.
   */
  void unregister_live_watch(Scene *scene, const USDSourceKey &source_key);

  /** Tear down the live change tracking of every source of a scene. Main thread only. */
  void unregister_live_watches_for_scene(Scene *scene);

  /**
   * Whether a source currently has a live watch registered.
   * Main thread only.
   */
  bool has_live_watch(Scene *scene, const USDSourceKey &source_key) const;

  /**
   * Poll all registered live watches for reload-relevant file changes.
   *
   * Signal collection only and debounced: when a watched stage's on-disk modification time
   * changes, the change is held in a per-source debounce window. Only once the file has been
   * stable (and readable) for the debounce interval is the source recorded as pending dirty for
   * later main-thread classification. A still-changing or unreadable (mid-save, locked,
   * partially written) file keeps extending the window so rapid successive writes coalesce into a
   * single rebuild. A watched file that stays missing past the debounce window flips a
   * previously-loaded scene to a recoverable missing-file state rather than leaving stale loaded
   * reporting in place. Does not mutate USD composition, GPU resources, or cache ownership. Main
   * thread only.
   *
   * Sources on the same file share one modification-time query and are all marked dirty.
   *
   * \return Number of sources newly recorded as pending dirty by this poll.
   */
  int poll_live_watches();

  /**
   * Time-driven core of #poll_live_watches, taking an explicit wall-clock time in seconds so the
   * debounce behavior is deterministically testable. #poll_live_watches forwards the current time.
   * Main thread only.
   */
  int poll_live_watches(double now_seconds);

  /**
   * Debounce window, in seconds, that a watched stage must remain stable and readable before a
   * detected on-disk change is promoted to a pending dirty scene. Lets rapid successive writes and
   * partial saves coalesce into a single conversion rebuild instead of unbounded job churn.
   */
  double live_refresh_debounce_seconds() const
  {
    return live_refresh_debounce_seconds_;
  }

  /**
   * Override the live-refresh debounce window. Intended for tests that drive #poll_live_watches
   * with explicit times. Main thread only.
   */
  void set_live_refresh_debounce_seconds(double seconds)
  {
    live_refresh_debounce_seconds_ = seconds < 0.0 ? 0.0 : seconds;
  }

  /**
   * Whether a source has been recorded as pending dirty by live-watch polling.
   * Main thread only.
   */
  bool has_pending_dirty_scene(Scene *scene, const USDSourceKey &source_key) const;

  /**
   * Hand off and clear the set of sources recorded as pending dirty by live-watch polling.
   * The caller classifies and acts on this pending state on the main thread.
   * Main thread only.
   */
  Vector<USDJobKey> take_pending_dirty_scenes();

  /**
   * Classify pending live-watch dirty sources and act on them on the main thread.
   *
   * For each source flagged dirty by polling, drops its own records, builds a #DirtyNotice from
   * its resolved settings, classifies it into the narrowest practical #DirtyScope, invalidates
   * only the affected shared geometry/material cache entries, and re-requests an auto-refresh
   * conversion of that source so its draw output is rebuilt. Other sources, stages, time samples,
   * and prim filters are left untouched. Main thread only.
   *
   * \return Number of sources processed.
   */
  int process_pending_dirty_scenes();

  /**
   * Build, classify, and apply a dirty scope for the resolved stage of a single source.
   *
   * Invalidates the affected geometry and/or material cache entries for the source's stage in the
   * narrowest practical scope. Does not schedule a job. Main thread only.
   *
   * \return The classified dirty scope that was applied.
   */
  DirtyScope invalidate_dirty_scene(Scene *scene, const USDSourceKey &source_key);

  static bool is_initialized();

  /** Test-only: whether a WM job owner token exists for a source of a scene. */
  bool debug_has_job_owner(Scene *scene, const USDSourceKey &source_key) const
  {
    return job_owners_.contains({scene, source_key});
  }

  /** Test-only: the WM job owner token of a source of a scene. */
  const void *debug_job_owner(Scene *scene, const USDSourceKey &source_key)
  {
    return job_owner({scene, source_key});
  }

  struct Stats {
    std::atomic<size_t> chunks_processed = 0;
    std::atomic<size_t> jobs_spawned = 0;
    std::atomic<double> total_conversion_time_ms = 0.0;
  };

  struct StatsSnapshot {
    size_t chunks_processed;
    size_t jobs_spawned;
    double total_conversion_time_ms;
  };

  StatsSnapshot get_stats() const
  {
    return {stats_.chunks_processed.load(),
            stats_.jobs_spawned.load(),
            stats_.total_conversion_time_ms.load()};
  }

  void increment_chunks_processed()
  {
    stats_.chunks_processed.fetch_add(1, std::memory_order_relaxed);
  }

  void increment_jobs_spawned()
  {
    stats_.jobs_spawned.fetch_add(1, std::memory_order_relaxed);
  }

  void add_conversion_time(double time_ms)
  {
    double current = stats_.total_conversion_time_ms.load(std::memory_order_relaxed);
    while (!stats_.total_conversion_time_ms.compare_exchange_weak(
        current, current + time_ms, std::memory_order_relaxed))
    {
    }
  }

 private:
  USDDirectSystem();
  ~USDDirectSystem();

  USDDirectSystem(const USDDirectSystem &) = delete;
  USDDirectSystem &operator=(const USDDirectSystem &) = delete;

  USDDirectDraw *provider_ = nullptr;
  USDGeometryProcessor *processor_ = nullptr;
  USDStageReader *reader_ = nullptr;

  struct PendingJobRequest {
    USDConversionSettings settings;
    Vector<USDTargetPrim> targets;
    bool invalidate_stage_cache = false;
    USDJobRequestSource source = USDJobRequestSource::Manual;
  };

  /* Pending job requests from RNA callbacks (deferred until sync_and_draw has context).
   * Main thread only - no locking needed. */
  Map<USDJobKey, PendingJobRequest> pending_job_requests_;

  /* Sources with a WM conversion job already running. This prevents startup/draw lazy requests
   * from queuing a duplicate job while the first load is still publishing chunks. */
  Set<USDJobKey> active_job_keys_;
  Map<USDJobKey, USDConversionSettings> active_job_settings_;
  Map<USDJobKey, PendingJobRequest> active_job_requests_;

  /* WM job owner tokens, one per scene and source, so jobs of different scenes showing one source
   * never share or kill each other's job. Allocated on first use; freed once their job is killed.
   */
  Map<USDJobKey, int *> job_owners_;
  const void *job_owner(const USDJobKey &key);
  void kill_job_and_release_owner(wmWindowManager *wm, const USDJobKey &key);

  /* Drop pending and active tracking of one source, or of every source of a scene. */
  void remove_job_state(const USDJobKey &key);
  void remove_scene_job_state(const Scene *scene);

  /* Live change tracking for opened stages. Keyed by source, identified by the resolved stage
   * filepath, root prim filter, and active time/purpose/draw-mode settings. Records the last
   * observed on-disk modification time so polling can detect reload-relevant changes. Worker
   * contexts never touch this; it is owned and mutated on the main thread only. */
  struct LiveWatchRecord {
    std::string stage_filepath;
    std::string stage_prim_path;
    double scene_frame = 0.0;
    USDTimeMappingConfig time_mapping;
    int purpose_bits = 0;
    int draw_mode = 0;
    int64_t last_mtime = 0;
    bool mtime_valid = false;

    /* Debounce state: a detected on-disk change is held here until the file has been stable and
     * readable for the debounce window, at which point the scene is promoted to pending dirty.
     * Rapid successive writes keep refreshing #change_observed_seconds so they coalesce into one
     * rebuild instead of churning a job per intermediate write. */
    bool change_pending = false;
    double change_observed_seconds = 0.0;

    /* When the watched file becomes unreadable, the moment it was first seen missing and whether a
     * recoverable missing-file state has already been reported. Used to flip a previously-loaded
     * scene to a recoverable state after a sustained absence (rather than reporting stale loaded
     * data) while ignoring the transient disappearance of an in-progress save. */
    bool missing_pending = false;
    double missing_observed_seconds = 0.0;
    bool missing_reported = false;

    bool same_identity(const LiveWatchRecord &other) const
    {
      return stage_filepath == other.stage_filepath && stage_prim_path == other.stage_prim_path &&
             scene_frame == other.scene_frame && time_mapping == other.time_mapping &&
             purpose_bits == other.purpose_bits && draw_mode == other.draw_mode;
    }
  };
  Map<USDJobKey, LiveWatchRecord> live_watches_;

  /* Sources flagged dirty by live-watch polling, awaiting main-thread classification.
   * Signal collection only. */
  Set<USDJobKey> pending_dirty_scenes_;

  /* Debounce window for promoting a detected live change to a pending dirty scene. Default chosen
   * to absorb a multi-step or slow save (DCC apps often write a stage in several flushes) without
   * a perceptible refresh delay. Tests override this to drive deterministic timing. */
  double live_refresh_debounce_seconds_ = 0.2;

  /* Statistics for debugging and profiling. */
  Stats stats_;

  /* Singleton management */
  static USDDirectSystem *instance_;
  static bool initialized_;
};

}  // namespace blender::draw::usd_direct
