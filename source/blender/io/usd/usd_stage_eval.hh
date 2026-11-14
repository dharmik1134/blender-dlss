/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 *
 * Process-wide, reference counted cache of opened USD stages.
 */

#include "BLI_string_ref.hh"

#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/stage.h>

namespace blender::io::usd {

enum class StageOpenStatus {
  Ok,
  /** The file does not exist. */
  Missing,
  /** The file exists but USD could not open it. */
  Unparsable,
};

struct StageAcquireResult {
  pxr::UsdStageRefPtr stage;
  StageOpenStatus status = StageOpenStatus::Missing;
};

/**
 * Return the shared stage for \a absolute_filepath, opening it on first use. Every successful
 * call adds one user that must be balanced with #stage_cache_release.
 */
StageAcquireResult stage_cache_acquire(StringRefNull absolute_filepath);

/** Remove one user of \a stage. The entry is dropped when the last user releases it. */
void stage_cache_release(const pxr::UsdStageRefPtr &stage);

/** Reload the cached stage for \a absolute_filepath from disk, keeping the entry. */
void stage_cache_reload(StringRefNull absolute_filepath);

/**
 * Drop the entry for \a absolute_filepath once it is unreferenced. Later acquires open a fresh
 * stage; current users keep the old one.
 */
void stage_cache_invalidate(StringRefNull absolute_filepath);

/** Drop every entry. Current users keep their stages. */
void stage_cache_clear();

}  // namespace blender::io::usd
