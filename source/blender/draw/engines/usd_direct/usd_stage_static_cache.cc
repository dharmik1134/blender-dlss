/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_static_cache.hh"

#include "usd_resource_cache.hh"

#include "BLI_map.hh"

#include <mutex>
#include <string>

namespace blender::draw::usd_direct {

namespace {

static std::mutex &static_cache_mutex()
{
  static std::mutex mutex;
  return mutex;
}

/* The payload is heap-owned so the reference handed back from `acquire` stays valid across later
 * inserts of other stages (a `blender::Map` value can be relocated when the map rehashes). The map
 * owns the pointer and frees it on invalidate/clear, so the const references read by worker
 * threads keep stable addresses. */
static Map<std::string, StageStaticData *> &static_cache_entries()
{
  static Map<std::string, StageStaticData *> entries;
  return entries;
}

}  // namespace

StageStaticData &usd_stage_static_cache_acquire(const StringRef absolute_filepath)
{
  /* Key by the same normalized absolute filepath as the stage cache so the two never diverge. */
  const std::string path = usd_normalized_stage_filepath(absolute_filepath);

  std::lock_guard<std::mutex> lock(static_cache_mutex());
  StageStaticData *&data = static_cache_entries().lookup_or_add_cb(
      path, []() { return new StageStaticData(); });
  return *data;
}

void usd_stage_static_cache_invalidate(const StringRef absolute_filepath)
{
  const std::string path = usd_normalized_stage_filepath(absolute_filepath);

  std::lock_guard<std::mutex> lock(static_cache_mutex());
  if (StageStaticData **data = static_cache_entries().lookup_ptr(path)) {
    delete *data;
    static_cache_entries().remove(path);
  }
}

void usd_stage_static_cache_clear()
{
  std::lock_guard<std::mutex> lock(static_cache_mutex());
  for (StageStaticData *data : static_cache_entries().values()) {
    delete data;
  }
  static_cache_entries().clear();
}

int usd_stage_static_cache_size_for_tests()
{
  std::lock_guard<std::mutex> lock(static_cache_mutex());
  return int(static_cache_entries().size());
}

}  // namespace blender::draw::usd_direct
