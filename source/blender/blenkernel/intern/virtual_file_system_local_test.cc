/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include <optional>
#include <string>

#include "BKE_virtual_file_system.hh"

#include "BLI_fileops.hh"
#include "BLI_path_utils.hh"
#include "BLI_system.hh"
#include "BLI_tempfile.hh"

#include BLI_SYSTEM_PID_H

namespace blender::vfs::tests {

class VfsLocalTest : public testing::Test {
 public:
  std::string temp_dir;

  void SetUp() override
  {
    FileSystem::init();

    char temp_dir_c[FILE_MAX];
    BLI_temp_directory_path_get(temp_dir_c);
    temp_dir = std::string(temp_dir_c) + "vfs_local_test_" + std::to_string(getpid());
    if (!BLI_exists(temp_dir.c_str())) {
      BLI_dir_create_recursive(temp_dir.c_str());
    }
  }

  void TearDown() override
  {
    if (BLI_exists(temp_dir.c_str())) {
      BLI_delete(temp_dir.c_str(), true, true);
    }
    FileSystem::exit();
  }

  std::optional<Entry> make_entry(StringRef path)
  {
    Result<Entry> result = Entry::from_path(Type::LOCAL, "", path);
    EXPECT_TRUE(result.success);
    return result.value;
  }

  std::string path_join(StringRef name) const
  {
    return temp_dir + SEP_STR + std::string(name);
  }
};

TEST_F(VfsLocalTest, entry_url_roundtrip)
{
  std::optional<Entry> entry = make_entry(temp_dir);
  ASSERT_TRUE(entry.has_value());

  const std::string url = entry->to_string();
  EXPECT_TRUE(StringRef(url).startswith("file://"));

  Result<Entry> parsed = Entry::from_url(url);
  ASSERT_TRUE(parsed.success);
  ASSERT_TRUE(parsed.value.has_value());
  EXPECT_EQ(std::string(parsed.value->path()), std::string(entry->path()));
  EXPECT_EQ(parsed.value->to_string(), url);
}

TEST_F(VfsLocalTest, entry_normalize_parent_and_join)
{
  const std::string dir = path_join("dir");
  ASSERT_TRUE(BLI_dir_create_recursive(dir.c_str()));

  const std::string file = dir + SEP_STR + "file.txt";
  ASSERT_TRUE(BLI_file_touch(file.c_str()));

  /* Redundant separators and `.` components are normalized away. */
  std::optional<Entry> normalized = make_entry(dir + SEP_STR + "." + SEP_STR);
  ASSERT_TRUE(normalized.has_value());
  EXPECT_EQ(std::string(normalized->path()), dir);

  std::optional<Entry> dir_entry = make_entry(dir);
  ASSERT_TRUE(dir_entry.has_value());

  std::optional<Entry> parent = dir_entry->parent();
  ASSERT_TRUE(parent.has_value());
  EXPECT_EQ(std::string(parent->path()), temp_dir);

  std::optional<Entry> child = dir_entry->join("child.txt");
  ASSERT_TRUE(child.has_value());
  EXPECT_EQ(std::string(child->path()), dir + SEP_STR + "child.txt");

  EXPECT_FALSE(dir_entry->join("").has_value());
  EXPECT_FALSE(dir_entry->join(".").has_value());
  EXPECT_FALSE(dir_entry->join("..").has_value());
  EXPECT_FALSE(dir_entry->join("a/b").has_value());
}

TEST_F(VfsLocalTest, stats_file_folder_and_missing)
{
  const std::string file = path_join("stats.txt");
  ASSERT_TRUE(BLI_file_touch(file.c_str()));

  std::optional<Entry> file_entry = make_entry(file);
  ASSERT_TRUE(file_entry.has_value());
  Result<Stats> file_stats = file_entry->get_stats();
  ASSERT_TRUE(file_stats.success);
  ASSERT_TRUE(file_stats.value.has_value());
  EXPECT_TRUE(file_stats.value->exists);
  EXPECT_FALSE(file_stats.value->is_folder);
  EXPECT_FALSE(file_stats.value->is_hidden);
  EXPECT_FALSE(file_stats.value->is_root);
  EXPECT_EQ(file_stats.value->size, 0);
  EXPECT_GE(file_stats.value->last_modification_time, int64_t(0));
  EXPECT_EQ(file_stats.value->name, "stats.txt");

  std::optional<Entry> dir_entry = make_entry(temp_dir);
  ASSERT_TRUE(dir_entry.has_value());
  Result<Stats> dir_stats = dir_entry->get_stats();
  ASSERT_TRUE(dir_stats.success);
  ASSERT_TRUE(dir_stats.value.has_value());
  EXPECT_TRUE(dir_stats.value->exists);
  EXPECT_TRUE(dir_stats.value->is_folder);
  EXPECT_EQ(dir_stats.value->size, 0);

  std::optional<Entry> missing = make_entry(path_join("does-not-exist.txt"));
  ASSERT_TRUE(missing.has_value());
  Result<Stats> missing_stats = missing->get_stats();
  ASSERT_TRUE(missing_stats.success);
  ASSERT_TRUE(missing_stats.value.has_value());
  EXPECT_FALSE(missing_stats.value->exists);
}

TEST_F(VfsLocalTest, stats_root)
{
#ifdef WIN32
  const std::string root = temp_dir.substr(0, 3);
#else
  const std::string root = "/";
#endif
  std::optional<Entry> entry = make_entry(root);
  ASSERT_TRUE(entry.has_value());

  Result<Stats> stats = entry->get_stats();
  ASSERT_TRUE(stats.success);
  ASSERT_TRUE(stats.value.has_value());
  EXPECT_TRUE(stats.value->is_root);
  EXPECT_FALSE(entry->parent().has_value());
}

#ifndef WIN32
TEST_F(VfsLocalTest, stats_hidden)
{
  const std::string hidden = path_join(".hidden");
  ASSERT_TRUE(BLI_file_touch(hidden.c_str()));

  std::optional<Entry> entry = make_entry(hidden);
  ASSERT_TRUE(entry.has_value());
  Result<Stats> stats = entry->get_stats();
  ASSERT_TRUE(stats.success);
  ASSERT_TRUE(stats.value.has_value());
  EXPECT_TRUE(stats.value->is_hidden);
}
#endif

TEST_F(VfsLocalTest, create_folder)
{
  const std::string dir = path_join("folder");
  std::optional<Entry> entry = make_entry(dir);
  ASSERT_TRUE(entry.has_value());

  EXPECT_TRUE(entry->create_directory(false).success);
  EXPECT_TRUE(BLI_is_dir(dir.c_str()));

  /* Creating an existing folder is not an error. */
  EXPECT_TRUE(entry->create_directory(false).success);

  /* A file in the way is an error. */
  const std::string file = path_join("file.txt");
  ASSERT_TRUE(BLI_file_touch(file.c_str()));
  std::optional<Entry> file_entry = make_entry(file);
  ASSERT_TRUE(file_entry.has_value());
  EXPECT_FALSE(file_entry->create_directory(false).success);

  /* Non-recursive creation requires an existing parent. */
  std::optional<Entry> nested = make_entry(path_join("a") + SEP_STR + "b");
  ASSERT_TRUE(nested.has_value());
  EXPECT_FALSE(nested->create_directory(false).success);

  /* Recursive creation creates all missing parents. */
  std::optional<Entry> nested_recursive = make_entry(path_join("a") + SEP_STR + "b" + SEP_STR +
                                                     "c");
  ASSERT_TRUE(nested_recursive.has_value());
  EXPECT_TRUE(nested_recursive->create_directory(true).success);
  EXPECT_TRUE(BLI_is_dir(nested_recursive->path().data()));
}

TEST_F(VfsLocalTest, delete_entry)
{
  const std::string file = path_join("delete.txt");
  ASSERT_TRUE(BLI_file_touch(file.c_str()));
  std::optional<Entry> file_entry = make_entry(file);
  ASSERT_TRUE(file_entry.has_value());

  EXPECT_TRUE(file_entry->delete_entry(false).success);
  EXPECT_FALSE(BLI_exists(file.c_str()));

  /* Deleting a missing path is an error. */
  EXPECT_FALSE(file_entry->delete_entry(false).success);

  /* Empty directory. */
  const std::string empty_dir = path_join("empty_dir");
  std::optional<Entry> empty_entry = make_entry(empty_dir);
  ASSERT_TRUE(empty_entry.has_value());
  ASSERT_TRUE(empty_entry->create_directory(false).success);
  EXPECT_TRUE(empty_entry->delete_entry(false).success);
  EXPECT_FALSE(BLI_exists(empty_dir.c_str()));

  /* Non-empty directory without `recursive` fails. */
  const std::string dir = path_join("dir");
  ASSERT_TRUE(BLI_dir_create_recursive(dir.c_str()));
  ASSERT_TRUE(BLI_file_touch((dir + SEP_STR + "inside.txt").c_str()));
  std::optional<Entry> dir_entry = make_entry(dir);
  ASSERT_TRUE(dir_entry.has_value());
  EXPECT_FALSE(dir_entry->delete_entry(false).success);
  EXPECT_TRUE(BLI_exists(dir.c_str()));

  /* Non-empty directory with `recursive` succeeds. */
  EXPECT_TRUE(dir_entry->delete_entry(true).success);
  EXPECT_FALSE(BLI_exists(dir.c_str()));
}

TEST_F(VfsLocalTest, rename_entry)
{
  const std::string src = path_join("src.txt");
  const std::string dst = path_join("dst.txt");
  ASSERT_TRUE(BLI_file_touch(src.c_str()));

  std::optional<Entry> src_entry = make_entry(src);
  std::optional<Entry> dst_entry = make_entry(dst);
  ASSERT_TRUE(src_entry.has_value());
  ASSERT_TRUE(dst_entry.has_value());

  EXPECT_TRUE(src_entry->move(*dst_entry).success);
  EXPECT_FALSE(BLI_exists(src.c_str()));
  EXPECT_TRUE(BLI_exists(dst.c_str()));

  /* Target already exists. */
  const std::string src2 = path_join("src2.txt");
  ASSERT_TRUE(BLI_file_touch(src2.c_str()));
  std::optional<Entry> src2_entry = make_entry(src2);
  ASSERT_TRUE(src2_entry.has_value());
  EXPECT_FALSE(src2_entry->move(*dst_entry).success);

  /* Missing source. */
  std::optional<Entry> missing = make_entry(path_join("missing.txt"));
  ASSERT_TRUE(missing.has_value());
  EXPECT_FALSE(missing->move(*dst_entry).success);

  /* Missing target directory. */
  std::optional<Entry> bad_dst = make_entry(path_join("no_dir") + SEP_STR + "file.txt");
  ASSERT_TRUE(bad_dst.has_value());
  EXPECT_FALSE(src2_entry->move(*bad_dst).success);

  /* Move into another directory. */
  const std::string subdir = path_join("subdir");
  ASSERT_TRUE(BLI_dir_create_recursive(subdir.c_str()));
  std::optional<Entry> moved = make_entry(subdir + SEP_STR + "src2.txt");
  ASSERT_TRUE(moved.has_value());
  EXPECT_TRUE(src2_entry->move(*moved).success);
  EXPECT_TRUE(BLI_exists((subdir + SEP_STR + "src2.txt").c_str()));
}

TEST_F(VfsLocalTest, list_directory)
{
  const std::string subdir = path_join("subdir");
  const std::string file = path_join("file.txt");
  ASSERT_TRUE(BLI_dir_create_recursive(subdir.c_str()));
  ASSERT_TRUE(BLI_file_touch(file.c_str()));
#ifndef WIN32
  const std::string hidden = path_join(".hidden");
  ASSERT_TRUE(BLI_file_touch(hidden.c_str()));
#endif

  std::optional<Entry> dir_entry = make_entry(temp_dir);
  ASSERT_TRUE(dir_entry.has_value());
  Result<Vector<Entry>> result = list_directory(*dir_entry);
  ASSERT_TRUE(result.success);
  ASSERT_TRUE(result.value.has_value());

  const Vector<Entry> &entries = *result.value;
#ifdef WIN32
  EXPECT_EQ(entries.size(), int64_t(2));
#else
  EXPECT_EQ(entries.size(), int64_t(3));
#endif

  bool found_subdir = false;
  bool found_file = false;
  bool found_hidden = false;
  for (const Entry &entry : entries) {
    const std::string name = BLI_path_basename(entry.path().data());
    EXPECT_NE(name, ".");
    EXPECT_NE(name, "..");

    ASSERT_TRUE(entry.cached_stats().has_value());
    if (name == "subdir") {
      found_subdir = true;
      EXPECT_TRUE(entry.cached_stats()->is_folder);
    }
    else if (name == "file.txt") {
      found_file = true;
      EXPECT_FALSE(entry.cached_stats()->is_folder);
    }
    else if (name == ".hidden") {
      found_hidden = true;
      EXPECT_TRUE(entry.cached_stats()->is_hidden);
    }
  }
  EXPECT_TRUE(found_subdir);
  EXPECT_TRUE(found_file);
#ifndef WIN32
  EXPECT_TRUE(found_hidden);
#else
  (void)found_hidden;
#endif

  /* Listing a non-directory is an error. */
  std::optional<Entry> file_entry = make_entry(file);
  ASSERT_TRUE(file_entry.has_value());
  EXPECT_FALSE(list_directory(*file_entry).success);
}

}  // namespace blender::vfs::tests
