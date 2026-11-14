/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_eval.hh"

#include <algorithm>

namespace blender::io::usd {

pxr::UsdTimeCode time_code_for_frame(const double scene_frame,
                                     const double scene_fps,
                                     const StageMetadata &metadata,
                                     const TimeMappingParams &params)
{
  double time_code = params.use_override ? params.override_frame :
                                           scene_frame * params.speed + params.offset;

  if (params.mode == TimeMappingMode::Seconds && scene_fps > 0.0) {
    const double stage_fps = metadata.time_codes_per_second > 0.0 ?
                                 metadata.time_codes_per_second :
                                 scene_fps;
    time_code *= stage_fps / scene_fps;
  }

  if (metadata.has_authored_time_range && metadata.start_time_code <= metadata.end_time_code) {
    time_code = std::clamp(time_code, metadata.start_time_code, metadata.end_time_code);
  }
  return pxr::UsdTimeCode(time_code);
}

}  // namespace blender::io::usd
