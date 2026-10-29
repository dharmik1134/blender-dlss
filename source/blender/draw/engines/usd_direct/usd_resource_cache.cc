/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_resource_cache.hh"

#include "usd_stage_static_cache.hh"

#include "CLG_log.h"

#include "BLI_assert.hh"
#include "BLI_hash.hh"
#include "BLI_map.hh"
#include "BLI_mutex.hh"
#include "BLI_path_utils.hh"
#include "BLI_threads.hh"
#include "BLI_vector.hh"

#include <cstdint>
#include <mutex>

static CLG_LogRef LOG = {"draw.usd_direct"};

namespace blender::draw::usd_direct {

namespace {

struct GeometryCacheEntry {
  GeometryData *geometry = nullptr;
  int ref_count = 0;
  int last_used_frame = 0;
};

static Map<GeometryCacheKey, GeometryCacheEntry> &geometry_cache_entries()
{
  static Map<GeometryCacheKey, GeometryCacheEntry> entries;
  return entries;
}

static void discard_entry(GeometryCacheEntry &entry)
{
  delete entry.geometry;
  entry.geometry = nullptr;
  entry.ref_count = 0;
}

static bool cache_entry_is_stale(const GeometryCacheEntry &entry, const int current_frame)
{
  if (current_frame < 0 || entry.last_used_frame < 0) {
    return false;
  }
  if (current_frame < entry.last_used_frame) {
    return false;
  }

  const int64_t frame_age = int64_t(current_frame) - int64_t(entry.last_used_frame);
  return frame_age >= geometry_cache_stale_frame_threshold;
}

}  // namespace

static std::string normalized_stage_filepath(const StringRef stage_filepath,
                                             const StringRef blend_basepath)
{
  char path[FILE_MAX];
  stage_filepath.copy_bytes_truncated(path);

  char basepath[FILE_MAX];
  blend_basepath.copy_bytes_truncated(basepath);

  BLI_path_abs(path, basepath);
  if (path[0] != '\0' && !BLI_path_is_abs_from_cwd(path)) {
    BLI_path_abs_from_cwd(path);
  }

  BLI_assert_msg(path[0] == '\0' || BLI_path_is_abs_from_cwd(path),
                 "GeometryCacheKey stage filepath must be absolute");
  return std::string(path);
}

std::string usd_normalized_stage_filepath(const StringRef absolute_stage_filepath)
{
  return normalized_stage_filepath(absolute_stage_filepath, "");
}

static uint64_t hash_time_code(const pxr::UsdTimeCode time_code)
{
  if (time_code.IsDefault()) {
    return get_default_hash(uint64_t(0x1d4a11f53a69a7b7));
  }
  double time_value = time_code.GetValue();
  if (time_value == 0.0) {
    /* Canonicalize -0.0 so numeric zero time codes compare and hash identically. */
    time_value = 0.0;
  }
  return get_default_hash(uint64_t(0x517cc1b727220a95), time_value, time_code.IsPreTime());
}

static void assert_main_thread()
{
  BLI_assert_msg(BLI_thread_is_main(), "USD Direct geometry cache must mutate on main thread");
}

GeometryCacheKey::GeometryCacheKey(const StringRef stage_filepath,
                                   const StringRef blend_basepath,
                                   const StringRef prim_path_filter,
                                   const pxr::UsdTimeCode time_code,
                                   const StringRef prim_path)
    : absolute_stage_filepath(normalized_stage_filepath(stage_filepath, blend_basepath)),
      prim_path_filter(prim_path_filter),
      time_code(time_code),
      prim_path(prim_path)
{
}

uint64_t GeometryCacheKey::hash() const
{
  return get_default_hash(
      absolute_stage_filepath, prim_path_filter, hash_time_code(time_code), prim_path);
}

GeometryData *geometry_cache_acquire(const GeometryCacheKey &key,
                                     const FunctionRef<GeometryData *()> create_fn)
{
  assert_main_thread();

  Map<GeometryCacheKey, GeometryCacheEntry> &entries = geometry_cache_entries();
  if (GeometryCacheEntry *entry = entries.lookup_ptr(key)) {
    BLI_assert(entry->geometry != nullptr);
    entry->ref_count++;
    return entry->geometry;
  }

  GeometryData *geometry = create_fn ? create_fn() : nullptr;
  if (geometry == nullptr) {
    return nullptr;
  }

  GeometryCacheEntry entry;
  entry.geometry = geometry;
  entry.ref_count = 1;
  entries.add(key, entry);
  return geometry;
}

GeometryData *geometry_cache_rekey_reference_and_stash_old(
    const GeometryCacheKey &old_key,
    const GeometryCacheKey &new_key,
    const FunctionRef<GeometryData *(const GeometryData &)> copy_old_fn,
    bool &r_moved_old_geometry)
{
  assert_main_thread();
  r_moved_old_geometry = false;

  if (old_key == new_key) {
    if (GeometryCacheEntry *entry = geometry_cache_entries().lookup_ptr(old_key)) {
      return entry->geometry;
    }
    return nullptr;
  }

  Map<GeometryCacheKey, GeometryCacheEntry> &entries = geometry_cache_entries();
  GeometryCacheEntry *old_entry = entries.lookup_ptr(old_key);
  if (old_entry == nullptr || old_entry->ref_count <= 0) {
    CLOG_WARN(&LOG,
              "USD Direct geometry cache rekey ignored for unknown stage '%s', prim '%s'",
              old_key.absolute_stage_filepath.c_str(),
              old_key.prim_path.c_str());
    return nullptr;
  }

  if (GeometryCacheEntry *new_entry = entries.lookup_ptr(new_key)) {
    new_entry->ref_count++;
    old_entry->ref_count--;
    return new_entry->geometry;
  }

  if (old_entry->ref_count != 1 || !copy_old_fn) {
    return nullptr;
  }

  GeometryData *old_geometry_copy = copy_old_fn(*old_entry->geometry);
  if (old_geometry_copy == nullptr) {
    return nullptr;
  }

  GeometryCacheEntry moved_entry = entries.pop(old_key);
  entries.add(new_key, moved_entry);

  GeometryCacheEntry stashed_entry;
  stashed_entry.geometry = old_geometry_copy;
  stashed_entry.ref_count = 0;
  stashed_entry.last_used_frame = moved_entry.last_used_frame;
  entries.add(old_key, stashed_entry);

  r_moved_old_geometry = true;
  return entries.lookup_ptr(new_key)->geometry;
}

GeometryData *geometry_cache_replace(const GeometryCacheKey &key,
                                     const FunctionRef<GeometryData *()> create_fn)
{
  assert_main_thread();

  GeometryCacheEntry *entry = geometry_cache_entries().lookup_ptr(key);
  if (entry != nullptr && entry->ref_count <= 0) {
    GeometryCacheEntry dead_entry = geometry_cache_entries().pop(key);
    discard_entry(dead_entry);
    entry = nullptr;
  }
  if (entry == nullptr) {
    return geometry_cache_acquire(key, create_fn);
  }

  GeometryData *geometry = create_fn ? create_fn() : nullptr;
  if (geometry == nullptr) {
    return nullptr;
  }

  delete entry->geometry;
  entry->geometry = geometry;
  return geometry;
}

void geometry_cache_release(const GeometryCacheKey &key)
{
  assert_main_thread();

  GeometryCacheEntry *entry = geometry_cache_entries().lookup_ptr(key);
  if (entry == nullptr) {
    CLOG_WARN(&LOG,
              "USD Direct geometry cache release ignored for unknown stage '%s', prim '%s'",
              key.absolute_stage_filepath.c_str(),
              key.prim_path.c_str());
    return;
  }

  if (entry->ref_count <= 0) {
    entry->ref_count = 0;
    CLOG_WARN(&LOG,
              "USD Direct geometry cache release ignored for unreferenced stage '%s', prim '%s'",
              key.absolute_stage_filepath.c_str(),
              key.prim_path.c_str());
    return;
  }

  entry->ref_count--;
}

void geometry_cache_mark_used(const GeometryCacheKey &key, const int current_frame)
{
  assert_main_thread();
  if (current_frame < 0) {
    return;
  }
  if (GeometryCacheEntry *entry = geometry_cache_entries().lookup_ptr(key)) {
    entry->last_used_frame = current_frame;
  }
}

int geometry_cache_evict_stale(const int current_frame)
{
  assert_main_thread();

  Vector<GeometryCacheKey> keys_to_remove;
  for (const Map<GeometryCacheKey, GeometryCacheEntry>::Item item :
       geometry_cache_entries().items())
  {
    if (item.value.ref_count > 0) {
      continue;
    }
    if (!cache_entry_is_stale(item.value, current_frame)) {
      continue;
    }
    keys_to_remove.append(item.key);
  }

  for (const GeometryCacheKey &key : keys_to_remove) {
    GeometryCacheEntry entry = geometry_cache_entries().pop(key);
    CLOG_INFO(&LOG,
              "Evicting stale USD Direct geometry cache entry for stage '%s', prim '%s', "
              "filter '%s', last used frame %d, current frame %d",
              key.absolute_stage_filepath.c_str(),
              key.prim_path.c_str(),
              key.prim_path_filter.c_str(),
              entry.last_used_frame,
              current_frame);
    discard_entry(entry);
  }

  return keys_to_remove.size();
}

void geometry_cache_invalidate_stage(const StringRef absolute_stage_filepath)
{
  assert_main_thread();

  const std::string normalized_stage_path = normalized_stage_filepath(absolute_stage_filepath, "");
  Vector<GeometryCacheKey> keys_to_remove;
  for (const Map<GeometryCacheKey, GeometryCacheEntry>::Item item :
       geometry_cache_entries().items())
  {
    if (StringRef(item.key.absolute_stage_filepath) != normalized_stage_path) {
      continue;
    }
    if (item.value.ref_count > 0) {
      continue;
    }
    keys_to_remove.append(item.key);
  }

  for (const GeometryCacheKey &key : keys_to_remove) {
    GeometryCacheEntry entry = geometry_cache_entries().pop(key);
    discard_entry(entry);
  }
}

namespace {

/* One io/usd cache user per stage path, kept for the life of the process or until the stage is
 * invalidated. Opening a large ASCII `.usda` stage re-parses the whole file, and the conversion
 * jobs take short-lived leases on every frame during playback; without a long-lived user the
 * io/usd entry would be dropped and re-parsed between them. */
static Mutex &stage_pin_mutex()
{
  static Mutex mutex;
  return mutex;
}

static Map<std::string, pxr::UsdStageRefPtr> &stage_pins()
{
  static Map<std::string, pxr::UsdStageRefPtr> pins;
  return pins;
}

static void pin_stage(const std::string &path, const pxr::UsdStageRefPtr &stage)
{
  std::lock_guard lock(stage_pin_mutex());
  if (pxr::UsdStageRefPtr *pinned = stage_pins().lookup_ptr(path)) {
    if (*pinned == stage) {
      return;
    }
    io::usd::stage_cache_release(*pinned);
    stage_pins().remove(path);
  }
  const io::usd::StageAcquireResult result = io::usd::stage_cache_acquire(path);
  if (result.stage == stage) {
    stage_pins().add_new(path, stage);
  }
  else if (result.stage) {
    io::usd::stage_cache_release(result.stage);
  }
}

static void unpin_stage(const std::string &path)
{
  std::lock_guard lock(stage_pin_mutex());
  if (pxr::UsdStageRefPtr *pinned = stage_pins().lookup_ptr(path)) {
    io::usd::stage_cache_release(*pinned);
    stage_pins().remove(path);
  }
}

}  // namespace

UsdStageLease::UsdStageLease(const StringRef absolute_stage_filepath)
{
  const std::string path = normalized_stage_filepath(absolute_stage_filepath, "");
  io::usd::StageAcquireResult result = io::usd::stage_cache_acquire(path);
  stage_ = std::move(result.stage);
  status_ = result.status;
  if (stage_) {
    pin_stage(path, stage_);
  }
}

UsdStageLease::UsdStageLease(UsdStageLease &&other)
    : stage_(std::move(other.stage_)), status_(other.status_)
{
  other.stage_ = pxr::UsdStageRefPtr();
}

UsdStageLease &UsdStageLease::operator=(UsdStageLease &&other)
{
  if (this != &other) {
    io::usd::stage_cache_release(stage_);
    stage_ = std::move(other.stage_);
    status_ = other.status_;
    other.stage_ = pxr::UsdStageRefPtr();
  }
  return *this;
}

UsdStageLease::~UsdStageLease()
{
  io::usd::stage_cache_release(stage_);
}

void usd_stage_cache_clear()
{
  {
    std::lock_guard lock(stage_pin_mutex());
    for (auto item : stage_pins().items()) {
      io::usd::stage_cache_release(item.value);
    }
    stage_pins().clear();
  }
  io::usd::stage_cache_clear();
  usd_stage_static_cache_clear();
}

void usd_stage_invalidate(const StringRef absolute_stage_filepath)
{
  /* Reload refreshes the shared layers in place so current holders of the stage see the edit, and
   * the invalidation makes the next acquire open a fresh stage. The static-analysis cache must
   * not outlive either. */
  const std::string path = normalized_stage_filepath(absolute_stage_filepath, "");
  io::usd::stage_cache_reload(path);
  unpin_stage(path);
  io::usd::stage_cache_invalidate(path);
  usd_stage_static_cache_invalidate(path);
}

void cache_invalidate_stage(const std::string &stage_path)
{
  usd_stage_invalidate(stage_path);
  geometry_cache_invalidate_stage(stage_path);
}

DirtyScope classify_dirty_notice(const DirtyNotice &notice)
{
  DirtyScope scope;
  scope.absolute_stage_filepath = normalized_stage_filepath(notice.absolute_stage_filepath, "");

  if (!notice.localized) {
    /* The source could not localize the change (typical file-watch poll, or a payload/reference/
     * asset-resolver edit that recomposes the whole stage). Widen to a bounded stage-level scope
     * covering every change kind so all stale entries for this stage are rebuilt, but leave the
     * narrowing filter fields empty so only this stage path is touched. */
    scope.affects_geometry = true;
    scope.affects_transform = true;
    scope.affects_visibility = true;
    scope.affects_purpose = true;
    scope.affects_material = true;
    scope.affects_time_samples = true;
    scope.affects_asset = true;
    scope.localized = false;
    return scope;
  }

  /* Localized notice: carry through whatever narrowing the source provided. */
  scope.prim_path_filter = notice.prim_path_filter;
  scope.source_prim_path = notice.source_prim_path;
  scope.material_path = notice.material_path;
  scope.time_code = notice.time_code;
  scope.has_time_code = notice.has_time_code;
  scope.localized = true;

  /* A localized geometry/transform/visibility/purpose/time change targets the geometry cache. A
   * material-path change targets the material cache. An asset change can back either, so it is
   * conservatively routed to both. The notice carries the kind flags directly. */
  scope.affects_geometry = notice.affects_geometry;
  scope.affects_transform = notice.affects_transform;
  scope.affects_visibility = notice.affects_visibility;
  scope.affects_purpose = notice.affects_purpose;
  scope.affects_material = notice.affects_material || !notice.material_path.empty();
  scope.affects_time_samples = notice.affects_time_samples || notice.has_time_code;
  scope.affects_asset = notice.affects_asset;

  return scope;
}

int geometry_cache_invalidate_scope(const DirtyScope &scope)
{
  assert_main_thread();

  if (!scope.affects_geometry_cache()) {
    return 0;
  }

  const std::string normalized_stage_path = normalized_stage_filepath(
      scope.absolute_stage_filepath, "");

  Vector<GeometryCacheKey> keys_to_remove;
  for (const Map<GeometryCacheKey, GeometryCacheEntry>::Item item :
       geometry_cache_entries().items())
  {
    const GeometryCacheKey &key = item.key;
    if (StringRef(key.absolute_stage_filepath) != normalized_stage_path) {
      continue;
    }
    /* Empty filter fields match any value, so a non-localized scope falls back to stage level. */
    if (!scope.prim_path_filter.empty() &&
        StringRef(key.prim_path_filter) != StringRef(scope.prim_path_filter))
    {
      continue;
    }
    if (!scope.source_prim_path.empty() &&
        StringRef(key.prim_path) != StringRef(scope.source_prim_path))
    {
      continue;
    }
    if (scope.has_time_code && key.time_code != scope.time_code) {
      continue;
    }
    if (item.value.ref_count > 0) {
      continue;
    }
    keys_to_remove.append(key);
  }

  for (const GeometryCacheKey &key : keys_to_remove) {
    GeometryCacheEntry entry = geometry_cache_entries().pop(key);
    CLOG_INFO(
        &LOG,
        "Invalidating USD Direct geometry cache entry for stage '%s', prim '%s', filter '%s' "
        "in dirty scope",
        key.absolute_stage_filepath.c_str(),
        key.prim_path.c_str(),
        key.prim_path_filter.c_str());
    discard_entry(entry);
  }

  return keys_to_remove.size();
}

GeometryCacheStats geometry_cache_stats_for_tests()
{
  GeometryCacheStats stats;
  stats.total_entries = int(geometry_cache_entries().size());
  stats.live_entries = 0;
  stats.unreferenced_entries = 0;
  stats.active_references = 0;
  for (const Map<GeometryCacheKey, GeometryCacheEntry>::Item item :
       geometry_cache_entries().items())
  {
    if (item.value.ref_count > 0) {
      stats.live_entries++;
      stats.active_references += item.value.ref_count;
    }
    else {
      stats.unreferenced_entries++;
    }
  }
  return stats;
}

void geometry_cache_clear()
{
  assert_main_thread();
  for (MutableMapItem<GeometryCacheKey, GeometryCacheEntry> item :
       geometry_cache_entries().items())
  {
    discard_entry(item.value);
  }
  geometry_cache_entries().clear();
  /* The per-stage static-analysis cache is the same per-stage derived-data
   * family and outlives individual tests because it is heap-owned process-wide state. Clear it
   * alongside the geometry cache so loading static/xform meshes leaves no unfreed
   * `StageStaticData` payload for the leak detector. */
  usd_stage_static_cache_clear();
}

void geometry_cache_clear_for_tests()
{
  geometry_cache_clear();
}

}  // namespace blender::draw::usd_direct
