/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd_stage_eval.hh"

#include <pxr/usd/usd/prim.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace blender::io::usd {

class usd_stage_cache : public testing::Test {
 protected:
  std::filesystem::path dir_;

  void SetUp() override
  {
    const auto *info = testing::UnitTest::GetInstance()->current_test_info();
    dir_ = std::filesystem::temp_directory_path() /
           (std::string("usd_stage_cache_") + info->name());
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    stage_cache_clear();
  }

  void TearDown() override
  {
    stage_cache_clear();
    std::filesystem::remove_all(dir_);
  }

  static void write_file(const std::string &path, const std::string &content)
  {
    std::ofstream(path) << content;
  }

  std::string make_stage_file(const char *prim_name)
  {
    const std::string path = (dir_ / "stage.usda").string();
    write_file(path, std::string("#usda 1.0\ndef Xform \"") + prim_name + "\"\n{\n}\n");
    return path;
  }
};

TEST_F(usd_stage_cache, acquire_returns_same_stage_for_same_path)
{
  const std::string path = make_stage_file("A");
  StageAcquireResult first = stage_cache_acquire(path);
  StageAcquireResult second = stage_cache_acquire(path);
  ASSERT_EQ(first.status, StageOpenStatus::Ok);
  ASSERT_EQ(second.status, StageOpenStatus::Ok);

  /* An in-memory edit through one handle is visible through the other. */
  first.stage->DefinePrim(pxr::SdfPath("/Edited"));
  EXPECT_TRUE(second.stage->GetPrimAtPath(pxr::SdfPath("/Edited")));
}

TEST_F(usd_stage_cache, release_of_last_user_drops_entry)
{
  const std::string path = make_stage_file("A");
  StageAcquireResult first = stage_cache_acquire(path);
  StageAcquireResult second = stage_cache_acquire(path);
  first.stage->DefinePrim(pxr::SdfPath("/Edited"));

  stage_cache_release(first.stage);
  StageAcquireResult third = stage_cache_acquire(path);
  EXPECT_TRUE(third.stage->GetPrimAtPath(pxr::SdfPath("/Edited")))
      << "entry must survive while a user remains";
  stage_cache_release(third.stage);
  stage_cache_release(second.stage);
  /* USD shares layers between live stages, so drop every reference to the old stage. */
  first.stage = pxr::UsdStageRefPtr();
  second.stage = pxr::UsdStageRefPtr();
  third.stage = pxr::UsdStageRefPtr();

  StageAcquireResult fresh = stage_cache_acquire(path);
  ASSERT_EQ(fresh.status, StageOpenStatus::Ok);
  EXPECT_FALSE(fresh.stage->GetPrimAtPath(pxr::SdfPath("/Edited")));
  EXPECT_TRUE(fresh.stage->GetPrimAtPath(pxr::SdfPath("/A")));
}

TEST_F(usd_stage_cache, reload_picks_up_file_change)
{
  const std::string path = make_stage_file("A");
  StageAcquireResult result = stage_cache_acquire(path);
  ASSERT_EQ(result.status, StageOpenStatus::Ok);
  EXPECT_TRUE(result.stage->GetPrimAtPath(pxr::SdfPath("/A")));

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  make_stage_file("B");
  stage_cache_reload(path);

  EXPECT_TRUE(result.stage->GetPrimAtPath(pxr::SdfPath("/B")));
  EXPECT_FALSE(result.stage->GetPrimAtPath(pxr::SdfPath("/A")));

  /* The entry is kept: another acquire still shares the reloaded stage. */
  StageAcquireResult again = stage_cache_acquire(path);
  EXPECT_TRUE(again.stage->GetPrimAtPath(pxr::SdfPath("/B")));
}

TEST_F(usd_stage_cache, missing_and_unparsable_files_are_distinguished)
{
  const StageAcquireResult missing = stage_cache_acquire((dir_ / "nope.usda").string());
  EXPECT_FALSE(missing.stage);
  EXPECT_EQ(missing.status, StageOpenStatus::Missing);

  const std::string bad = (dir_ / "bad.usda").string();
  write_file(bad, "this is not usd");
  const StageAcquireResult unparsable = stage_cache_acquire(bad);
  EXPECT_FALSE(unparsable.stage);
  EXPECT_EQ(unparsable.status, StageOpenStatus::Unparsable);
}

TEST_F(usd_stage_cache, concurrent_acquire_opens_once)
{
  const std::string path = make_stage_file("A");
  constexpr int thread_count = 8;
  std::vector<StageAcquireResult> results(thread_count);
  std::vector<std::thread> threads;
  for (int i = 0; i < thread_count; i++) {
    threads.emplace_back([&, i]() { results[i] = stage_cache_acquire(path); });
  }
  for (std::thread &thread : threads) {
    thread.join();
  }

  for (const StageAcquireResult &result : results) {
    ASSERT_EQ(result.status, StageOpenStatus::Ok);
  }
  /* One stage was opened and shared: an edit through one is seen by all. */
  results[0].stage->DefinePrim(pxr::SdfPath("/Edited"));
  for (const StageAcquireResult &result : results) {
    EXPECT_TRUE(result.stage->GetPrimAtPath(pxr::SdfPath("/Edited")));
  }
}

}  // namespace blender::io::usd
