/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd_stage_eval.hh"

namespace blender::io::usd {

namespace {

StageMetadata make_metadata(const double tcps, const double start, const double end)
{
  StageMetadata metadata;
  metadata.time_codes_per_second = tcps;
  metadata.start_time_code = start;
  metadata.end_time_code = end;
  metadata.has_authored_time_range = true;
  return metadata;
}

}  // namespace

TEST(usd_time_code_mapping, frame_mode_applies_offset_and_speed)
{
  TimeMappingParams params;
  params.offset = 4.0;
  params.speed = 2.0;
  EXPECT_DOUBLE_EQ(
      time_code_for_frame(3.0, 24.0, make_metadata(24.0, 1.0, 100.0), params).GetValue(), 10.0);
}

TEST(usd_time_code_mapping, seconds_mode_preserves_seconds_across_fps_mismatch)
{
  TimeMappingParams params;
  params.mode = TimeMappingMode::Seconds;
  EXPECT_DOUBLE_EQ(
      time_code_for_frame(12.0, 24.0, make_metadata(48.0, 1.0, 100.0), params).GetValue(), 24.0);
}

TEST(usd_time_code_mapping, seconds_mode_is_one_to_one_for_matching_fps)
{
  TimeMappingParams params;
  params.mode = TimeMappingMode::Seconds;
  EXPECT_DOUBLE_EQ(
      time_code_for_frame(12.0, 24.0, make_metadata(24.0, 1.0, 100.0), params).GetValue(), 12.0);
}

TEST(usd_time_code_mapping, override_frame_replaces_scene_frame)
{
  TimeMappingParams params;
  params.mode = TimeMappingMode::Seconds;
  params.use_override = true;
  params.override_frame = 10.0;
  params.offset = 100.0;
  params.speed = 3.0;
  /* The override is the mapped frame: offset and speed are skipped, the seconds conversion
   * (48 / 24) still applies. */
  EXPECT_DOUBLE_EQ(
      time_code_for_frame(2.0, 24.0, make_metadata(48.0, 1.0, 1000.0), params).GetValue(), 20.0);
}

TEST(usd_time_code_mapping, authored_range_clamps_before_and_after)
{
  const TimeMappingParams params;
  const StageMetadata metadata = make_metadata(24.0, 5.0, 10.0);
  EXPECT_DOUBLE_EQ(time_code_for_frame(1.0, 24.0, metadata, params).GetValue(), 5.0);
  EXPECT_DOUBLE_EQ(time_code_for_frame(12.0, 24.0, metadata, params).GetValue(), 10.0);
}

TEST(usd_time_code_mapping, stage_without_range_is_not_clamped)
{
  const TimeMappingParams params;
  EXPECT_DOUBLE_EQ(time_code_for_frame(-500.5, 24.0, StageMetadata(), params).GetValue(), -500.5);
  EXPECT_DOUBLE_EQ(time_code_for_frame(5000.0, 24.0, StageMetadata(), params).GetValue(), 5000.0);
}

}  // namespace blender::io::usd
