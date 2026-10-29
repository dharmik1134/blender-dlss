/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup DNA
 */

#pragma once

namespace blender {

/** #USDTimeMapping.mode */
enum {
  USD_TIME_MAPPING_MODE_FRAME = 0,
  USD_TIME_MAPPING_MODE_SECONDS = 1,
};

/** #USDTimeMapping.flag */
enum {
  USD_TIME_MAPPING_USE_OVERRIDE = (1 << 0),
};

/** #CollectionImport.display_purpose */
enum {
  USD_DIRECT_PURPOSE_RENDER = (1 << 0),
  USD_DIRECT_PURPOSE_PROXY = (1 << 1),
  USD_DIRECT_PURPOSE_GUIDE = (1 << 2),
  USD_DIRECT_PURPOSE_BOUNDS = (1 << 3),
};

/** #CollectionImport.draw_mode */
enum {
  USD_DIRECT_DRAW_SOLID = 0,
  USD_DIRECT_DRAW_MATERIAL = 1,
};

/** Collection importer runtime error state. */
enum {
  USD_DIRECT_ERROR_NONE = 0,
  USD_DIRECT_ERROR_FILE_NOT_FOUND = 1,
  USD_DIRECT_ERROR_PARSE_ERROR = 2,
};

/** Collection importer runtime load state. */
enum {
  USD_DIRECT_LOAD_IDLE = 0,
  USD_DIRECT_LOAD_LOADING = 1,
  USD_DIRECT_LOAD_LOADED = 2,
};

struct USDTimeMapping {
  /** Mapping mode, one of #USD_TIME_MAPPING_MODE_*; FRAME preserves 1:1 default playback. */
  short mode = USD_TIME_MAPPING_MODE_FRAME;
  /** Option bits, including #USD_TIME_MAPPING_USE_OVERRIDE. */
  short flag = 0;
  /** Additive frame offset applied after scene-frame-to-USD-time mapping. */
  float frame_offset = 0.0f;
  /** Playback-rate multiplier; 2.0 plays the USD stage twice as fast. */
  float speed = 1.0f;
  /** Explicit USD frame/time to sample when #USD_TIME_MAPPING_USE_OVERRIDE is set. */
  float override_frame = 0.0f;
};

}  // namespace blender
