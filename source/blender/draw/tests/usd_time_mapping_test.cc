/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#if defined(WITH_USD_DIRECT_VIEWPORT) && defined(WITH_USD)

#  include "testing/testing.h"

#  include "DNA_collection_types.h"
#  include "DNA_object_types.h"
#  include "DNA_usd_types.h"

#  include "engines/usd_direct/usd_time_mapping.hh"

namespace blender::draw::usd_direct {

TEST(usd_time_mapping, collection_instance_uses_import_mode_and_empty_keyable_values)
{
  CollectionImport importer = {};
  importer.time_mapping.mode = USD_TIME_MAPPING_MODE_SECONDS;
  importer.time_mapping.frame_offset = 100.0f;
  importer.time_mapping.speed = 100.0f;

  Object host = {};
  host.usd_time_mapping.flag = USD_TIME_MAPPING_USE_OVERRIDE;
  host.usd_time_mapping.frame_offset = 3.0f;
  host.usd_time_mapping.speed = 2.0f;
  host.usd_time_mapping.override_frame = 7.0f;

  USDTimeMappingConfig config = usd_time_mapping_config_for_collection_instance(
      &importer, &host, 24.0);

  EXPECT_EQ(config.mode, USD_TIME_MAPPING_MODE_SECONDS);
  EXPECT_EQ(config.flag, USD_TIME_MAPPING_USE_OVERRIDE);
  EXPECT_FLOAT_EQ(config.frame_offset, 3.0f);
  EXPECT_FLOAT_EQ(config.speed, 2.0f);
  EXPECT_FLOAT_EQ(config.override_frame, 7.0f);
}

}  // namespace blender::draw::usd_direct

#endif
