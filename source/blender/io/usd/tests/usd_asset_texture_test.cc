/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"
#include "tests/blendfile_loading_base_test.h"

#include "usd_stage_eval.hh"

#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"

#include <filesystem>
#include <fstream>

#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usdUtils/usdzPackage.h>

namespace blender::io::usd {

namespace {

class usd_asset_texture : public BlendfileLoadingBaseTest {
 protected:
  std::filesystem::path dir_;

  void SetUp() override
  {
    BlendfileLoadingBaseTest::SetUp();
    const auto *info = testing::UnitTest::GetInstance()->current_test_info();
    dir_ = std::filesystem::temp_directory_path() /
           (std::string("usd_asset_texture_") + info->name());
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
  }

  void TearDown() override
  {
    std::filesystem::remove_all(dir_);
    BlendfileLoadingBaseTest::TearDown();
  }

  std::string path(const char *name) const
  {
    return (dir_ / name).string();
  }

  void write_png(const std::string &filepath)
  {
    ImBuf *ibuf = IMB_allocImBuf(4, 2, ImBufFlags::ByteData);
    ASSERT_NE(ibuf, nullptr);
    ASSERT_TRUE(IMB_save_image(ibuf, filepath.c_str(), ImBufFlags::ByteData));
    IMB_freeImBuf(ibuf);
  }

  pxr::SdfLayerRefPtr make_layer()
  {
    std::ofstream(path("stage.usda")) << "#usda 1.0\n";
    return pxr::SdfLayer::FindOrOpen(path("stage.usda"));
  }
};

}  // namespace

TEST_F(usd_asset_texture, relative_path_resolves_against_layer_directory)
{
  std::filesystem::create_directories(dir_ / "tex");
  write_png(path("tex/a.png"));
  pxr::SdfLayerRefPtr layer = make_layer();
  ASSERT_TRUE(layer);

  const std::string resolved = resolve_texture_asset_path(pxr::SdfAssetPath("tex/a.png"), layer);
  EXPECT_FALSE(resolved.empty());
  EXPECT_TRUE(std::filesystem::equivalent(resolved, path("tex/a.png")));

  const std::string absolute = path("tex/a.png");
  EXPECT_EQ(resolve_texture_asset_path(pxr::SdfAssetPath(absolute), layer), absolute);

  EXPECT_TRUE(resolve_texture_asset_path(pxr::SdfAssetPath("tex/missing.png"), layer).empty());
}

TEST_F(usd_asset_texture, asset_identifier_resolves_and_missing_one_is_empty)
{
  write_png(path("b.png"));
  pxr::SdfLayerRefPtr layer = make_layer();
  ASSERT_TRUE(layer);

  /* A path that was already resolved at authoring time, as read from a stage input. */
  const std::string b = path("b.png");
  const std::string resolved = resolve_texture_asset_path(pxr::SdfAssetPath("./b.png", b), layer);
  EXPECT_TRUE(std::filesystem::equivalent(resolved, b));

  EXPECT_TRUE(resolve_texture_asset_path(pxr::SdfAssetPath("./nope.png"), layer).empty());
  EXPECT_TRUE(resolve_texture_asset_path(pxr::SdfAssetPath(""), layer).empty());
}

TEST_F(usd_asset_texture, package_relative_path_is_preserved)
{
  std::ofstream(path("pkg.usda")) << "#usda 1.0\n";
  ASSERT_TRUE(
      pxr::UsdUtilsCreateNewUsdzPackage(pxr::SdfAssetPath(path("pkg.usda")), path("pkg.usdz")));
  pxr::SdfLayerRefPtr layer = make_layer();
  ASSERT_TRUE(layer);

  const std::string packaged = path("pkg.usdz") + "[pkg.usda]";
  EXPECT_EQ(resolve_texture_asset_path(pxr::SdfAssetPath(packaged), layer), packaged);
}

TEST_F(usd_asset_texture, loads_pixels_from_usdz_package)
{
  write_png(path("d.png"));
  /* A usdz package holds the png when a layer references it as an asset. */
  std::ofstream(path("d.usda")) << "#usda 1.0\ndef Material \"M\"\n{\n  asset inputs:file = "
                                   "@./d.png@\n}\n";
  ASSERT_TRUE(
      pxr::UsdUtilsCreateNewUsdzPackage(pxr::SdfAssetPath(path("d.usda")), path("d.usdz")));

  ImBuf *ibuf = load_image_from_asset(path("d.usdz") + "[d.png]");
  ASSERT_NE(ibuf, nullptr);
  EXPECT_EQ(ibuf->x, 4);
  EXPECT_EQ(ibuf->y, 2);
  IMB_freeImBuf(ibuf);
}

TEST_F(usd_asset_texture, unreadable_asset_returns_null)
{
  EXPECT_EQ(load_image_from_asset(""), nullptr);
  EXPECT_EQ(load_image_from_asset(path("missing.png")), nullptr);

  std::ofstream(path("junk.png")) << "not an image";
  EXPECT_EQ(load_image_from_asset(path("junk.png")), nullptr);
}

}  // namespace blender::io::usd
