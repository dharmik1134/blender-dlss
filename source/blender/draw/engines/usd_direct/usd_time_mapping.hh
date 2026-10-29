/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "DNA_collection_types.h"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"
#include "DNA_usd_types.h"

#include "../../../io/usd/usd_stage_eval.hh"

#ifdef WITH_USD
#  include <pxr/usd/usd/stage.h>
#  include <pxr/usd/usd/timeCode.h>
#endif

namespace blender::draw::usd_direct {

struct USDTimeMappingConfig {
  short mode = USD_TIME_MAPPING_MODE_FRAME;
  short flag = 0;
  float frame_offset = 0.0f;
  float speed = 1.0f;
  float override_frame = 0.0f;
  double blender_fps = 24.0;

  bool operator==(const USDTimeMappingConfig &other) const
  {
    return mode == other.mode && flag == other.flag && frame_offset == other.frame_offset &&
           speed == other.speed && override_frame == other.override_frame &&
           blender_fps == other.blender_fps;
  }

  bool operator!=(const USDTimeMappingConfig &other) const
  {
    return !(*this == other);
  }
};

using USDStageTimeMetadata = io::usd::StageMetadata;

inline USDTimeMappingConfig usd_time_mapping_config_from_mapping(const USDTimeMapping &mapping,
                                                                 const double blender_fps)
{
  USDTimeMappingConfig config;
  config.mode = mapping.mode;
  config.flag = mapping.flag;
  config.frame_offset = mapping.frame_offset;
  config.speed = mapping.speed;
  config.override_frame = mapping.override_frame;
  config.blender_fps = blender_fps;
  return config;
}

/** Time mapping of a placement that has no host object: the importer's own settings. */
inline USDTimeMappingConfig usd_time_mapping_config_for_importer(const CollectionImport *importer,
                                                                 const double blender_fps)
{
  if (importer == nullptr) {
    return usd_time_mapping_config_from_mapping(USDTimeMapping(), blender_fps);
  }
  return usd_time_mapping_config_from_mapping(importer->time_mapping, blender_fps);
}

inline USDTimeMappingConfig usd_time_mapping_config_for_collection_instance(
    const CollectionImport *importer, const Object *host_object, const double blender_fps)
{
  USDTimeMapping mapping;
  if (importer != nullptr) {
    mapping.mode = importer->time_mapping.mode;
  }
  if (host_object != nullptr) {
    mapping.flag = host_object->usd_time_mapping.flag;
    mapping.frame_offset = host_object->usd_time_mapping.frame_offset;
    mapping.speed = host_object->usd_time_mapping.speed;
    mapping.override_frame = host_object->usd_time_mapping.override_frame;
  }
  return usd_time_mapping_config_from_mapping(mapping, blender_fps);
}

inline io::usd::TimeMappingParams usd_time_mapping_params(const USDTimeMappingConfig &config)
{
  io::usd::TimeMappingParams params;
  params.mode = config.mode == USD_TIME_MAPPING_MODE_SECONDS ? io::usd::TimeMappingMode::Seconds :
                                                               io::usd::TimeMappingMode::Frame;
  params.offset = double(config.frame_offset);
  params.speed = double(config.speed);
  params.use_override = (config.flag & USD_TIME_MAPPING_USE_OVERRIDE) != 0;
  params.override_frame = double(config.override_frame);
  return params;
}

#ifdef WITH_USD
inline pxr::UsdTimeCode usd_time_code_for_frame(const USDStageTimeMetadata &metadata,
                                                const USDTimeMappingConfig &mapping_config,
                                                const double scene_frame)
{
  return io::usd::time_code_for_frame(
      scene_frame, mapping_config.blender_fps, metadata, usd_time_mapping_params(mapping_config));
}

inline pxr::UsdTimeCode usd_time_code_for_frame(const pxr::UsdStageRefPtr &stage,
                                                const USDTimeMappingConfig &mapping_config,
                                                const double scene_frame)
{
  return usd_time_code_for_frame(io::usd::read_stage_metadata(stage), mapping_config, scene_frame);
}
#endif

}  // namespace blender::draw::usd_direct
