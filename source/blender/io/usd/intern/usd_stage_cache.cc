/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_cache.hh"

#include "BLI_fileops.hh"
#include "BLI_map.hh"
#include "BLI_mutex.hh"

#include <pxr/usd/sdf/layer.h>

#include <set>
#include <string>

namespace blender::io::usd {

namespace {

struct CacheEntry {
  pxr::UsdStageRefPtr stage;
  int users = 0;
  /* Set by invalidation while users remain; the entry is replaced on the next acquire. */
  bool stale = false;
};

struct StageCache {
  Mutex mutex;
  Map<std::string, CacheEntry> entries;
};

StageCache &cache()
{
  static StageCache instance;
  return instance;
}

}  // namespace

StageAcquireResult stage_cache_acquire(const StringRefNull absolute_filepath)
{
  StageCache &c = cache();
  const std::string path = absolute_filepath;
  std::lock_guard lock(c.mutex);

  if (CacheEntry *entry = c.entries.lookup_ptr(path)) {
    if (!entry->stale) {
      entry->users++;
      return {entry->stage, StageOpenStatus::Ok};
    }
    c.entries.remove(path);
  }

  if (!BLI_exists(path.c_str())) {
    return {pxr::UsdStageRefPtr(), StageOpenStatus::Missing};
  }
  pxr::UsdStageRefPtr stage = pxr::UsdStage::Open(path);
  if (!stage) {
    return {pxr::UsdStageRefPtr(), StageOpenStatus::Unparsable};
  }
  CacheEntry entry;
  entry.stage = stage;
  entry.users = 1;
  c.entries.add_new(path, std::move(entry));
  return {stage, StageOpenStatus::Ok};
}

void stage_cache_release(const pxr::UsdStageRefPtr &stage)
{
  if (!stage) {
    return;
  }
  StageCache &c = cache();
  std::lock_guard lock(c.mutex);
  const std::string *found = nullptr;
  for (auto item : c.entries.items()) {
    if (item.value.stage == stage) {
      found = &item.key;
      break;
    }
  }
  if (!found) {
    /* Entry already invalidated or cleared. */
    return;
  }
  const std::string key = *found;
  CacheEntry &entry = c.entries.lookup(key);
  if (--entry.users <= 0) {
    c.entries.remove(key);
  }
}

void stage_cache_reload(const StringRefNull absolute_filepath)
{
  StageCache &c = cache();
  std::lock_guard lock(c.mutex);
  if (CacheEntry *entry = c.entries.lookup_ptr(std::string(absolute_filepath))) {
    /* Force the reload: callers only get here once the file changed, and the layer modification
     * timestamp can miss quick edits (it has one-second resolution on Windows). */
    std::set<pxr::SdfLayerHandle> layers;
    for (const pxr::SdfLayerHandle &layer : entry->stage->GetUsedLayers()) {
      if (!layer->IsAnonymous()) {
        layers.insert(layer);
      }
    }
    pxr::SdfLayer::ReloadLayers(layers, true);
  }
}

void stage_cache_invalidate(const StringRefNull absolute_filepath)
{
  StageCache &c = cache();
  const std::string path = absolute_filepath;
  std::lock_guard lock(c.mutex);
  if (CacheEntry *entry = c.entries.lookup_ptr(path)) {
    if (entry->users <= 0) {
      c.entries.remove(path);
    }
    else {
      entry->stale = true;
    }
  }
}

void stage_cache_clear()
{
  StageCache &c = cache();
  std::lock_guard lock(c.mutex);
  c.entries.clear();
}

}  // namespace blender::io::usd
