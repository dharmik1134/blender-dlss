/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd.hh"
#include "usd_api_modifier.hh"
#include "usd_stage_eval.hh"

#include "DNA_object_types.h"

#include "BKE_object.hh"

#include "intern/usd_reader_xform.hh"

#include <filesystem>
#include <fstream>
#include <string>

namespace blender::io::usd {

class usd_cache_handle : public testing::Test {
 protected:
  std::filesystem::path dir_;

  void SetUp() override
  {
    const auto *info = testing::UnitTest::GetInstance()->current_test_info();
    dir_ = std::filesystem::temp_directory_path() /
           (std::string("usd_cache_handle_") + info->name());
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    stage_cache_clear();
  }

  void TearDown() override
  {
    stage_cache_clear();
    std::filesystem::remove_all(dir_);
  }

  /** A centimetre stage with one Xform translated by 100 units along X. */
  std::string make_centimetre_stage()
  {
    const std::string path = (dir_ / "stage.usda").string();
    std::ofstream(path) << "#usda 1.0\n"
                           "(\n"
                           "    metersPerUnit = 0.01\n"
                           "    upAxis = \"Z\"\n"
                           ")\n"
                           "def Xform \"Root\"\n"
                           "{\n"
                           "    double3 xformOp:translate = (100, 0, 0)\n"
                           "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                           "}\n";
    return path;
  }

  /** Read the Root prim through a cache reader and return the resulting X location. */
  float read_root_location_x(const USDImportParams *params)
  {
    const std::string path = make_centimetre_stage();
    CacheArchiveHandle *handle = USD_create_handle(nullptr, path.c_str(), nullptr, params);
    EXPECT_NE(handle, nullptr);

    Object ob;
    CacheReader *reader = CacheReader_open_usd_object(handle, nullptr, &ob, "/Root");
    EXPECT_NE(reader, nullptr);

    reinterpret_cast<USDXformReader *>(reader)->read_object_data(nullptr, 0.0);
    const float x = ob.loc[0];

    USD_CacheReader_free(reader);
    USD_free_handle(handle);
    return x;
  }
};

TEST_F(usd_cache_handle, reader_uses_supplied_import_params)
{
  USDImportParams params{};
  params.scale = 1.0f;
  params.apply_unit_conversion_scale = true;

  EXPECT_NEAR(read_root_location_x(&params), 1.0f, 1e-5f);
}

TEST_F(usd_cache_handle, null_params_match_previous_defaults)
{
  EXPECT_NEAR(read_root_location_x(nullptr), 100.0f, 1e-4f);
}

}  // namespace blender::io::usd
