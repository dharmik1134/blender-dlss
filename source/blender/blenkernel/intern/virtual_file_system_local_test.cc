/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include <atomic>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>

#include "BKE_virtual_file_system.hh"

#include "BLI_fileops.hh"
#include "BLI_path_utils.hh"
#include "BLI_system.hh"
#include "BLI_tempfile.hh"

#include "CLG_log.h"

#include BLI_SYSTEM_PID_H

namespace blender::vfs::tests {

class VfsLocalTest : public testing::Test {
 public:
  std::string temp_dir;

  void SetUp() override
  {
    /* One-time CLG init: VFS operations log, and CLG aborts when used uninitialized. */
    static bool init = [] {
      CLG_init();
      std::atexit(CLG_exit);
      return true;
    }();
    (void)init;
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

TEST_F(VfsLocalTest, entry_from_user_path)
{
  std::optional<Entry> entry = make_entry(temp_dir);
  ASSERT_TRUE(entry.has_value());

  Result<Entry> parsed = entry_from_user_path(temp_dir);
  ASSERT_TRUE(parsed.success);
  ASSERT_TRUE(parsed.value.has_value());
  EXPECT_EQ(parsed.value->type(), Type::LOCAL);
  EXPECT_EQ(std::string(parsed.value->path()), temp_dir);
  EXPECT_EQ(path_to_ui_string(*parsed.value), temp_dir);

  Result<Entry> parsed_url = entry_from_user_path(entry->to_string());
  ASSERT_TRUE(parsed_url.success);
  ASSERT_TRUE(parsed_url.value.has_value());
  EXPECT_EQ(std::string(parsed_url.value->path()), temp_dir);

  /* Relative paths are rejected, resolving them is the caller's responsibility. */
  Result<Entry> relative = entry_from_user_path("relative/path");
  EXPECT_FALSE(relative.success);
  EXPECT_EQ(relative.code, ErrorCode::InvalidPath);

  /* Remote URLs are parsed as WebDAV. */
  Result<Entry> remote = entry_from_user_path("https://example.com/some/path");
  ASSERT_TRUE(remote.success);
  ASSERT_TRUE(remote.value.has_value());
  EXPECT_EQ(remote.value->type(), Type::WEBDAV_HTTPS);
  EXPECT_EQ(remote.value->end_point(), "example.com");
  EXPECT_EQ(std::string(remote.value->path()), "/some/path");
  EXPECT_EQ(path_to_ui_string(*remote.value), "https://example.com/some/path");
#ifdef WITH_VFS_WEBDAV
  EXPECT_TRUE(FileSystem::get(Type::WEBDAV_HTTPS).is_available());
#else
  EXPECT_FALSE(FileSystem::get(Type::WEBDAV_HTTPS).is_available());
#endif
}

TEST_F(VfsLocalTest, entry_join_relative_and_relative_to)
{
  const std::string dir = path_join("rel");
  ASSERT_TRUE(BLI_dir_create_recursive(dir.c_str()));

  std::optional<Entry> root = make_entry(dir);
  ASSERT_TRUE(root.has_value());

  Result<Entry> nested = root->join_relative("a/b.txt");
  ASSERT_TRUE(nested.success);
  ASSERT_TRUE(nested.value.has_value());
  EXPECT_EQ(std::string(nested.value->path()), dir + SEP_STR + "a" + SEP_STR + "b.txt");

  EXPECT_FALSE(root->join_relative("").success);
  EXPECT_FALSE(root->join_relative("..").success);
  EXPECT_FALSE(root->join_relative("../escape").success);
  EXPECT_FALSE(root->join_relative(SEP_STR "absolute").success);

  Result<std::string> relative = nested.value->relative_to(*root);
  ASSERT_TRUE(relative.success);
  ASSERT_TRUE(relative.value.has_value());
  EXPECT_EQ(*relative.value, "a/b.txt");

  Result<std::string> same = root->relative_to(*root);
  ASSERT_TRUE(same.success);
  EXPECT_EQ(*same.value, "");

  /* Component boundaries, not string prefixes. */
  const std::string sibling = path_join("rel2");
  ASSERT_TRUE(BLI_dir_create_recursive(sibling.c_str()));
  std::optional<Entry> sibling_entry = make_entry(sibling);
  ASSERT_TRUE(sibling_entry.has_value());
  EXPECT_FALSE(sibling_entry->relative_to(*root).success);
}

TEST_F(VfsLocalTest, open_read_and_download)
{
  const std::string file = path_join("read.txt");
  FILE *handle = BLI_fopen(file.c_str(), "wb");
  ASSERT_NE(handle, nullptr);
  ASSERT_EQ(fwrite("hello", 1, 5, handle), 5);
  fclose(handle);

  std::optional<Entry> entry = make_entry(file);
  ASSERT_TRUE(entry.has_value());

  FileSystem &local = FileSystem::get(Type::LOCAL);
  Result<std::unique_ptr<FileReader>> reader = local.open_read(*entry);
  ASSERT_TRUE(reader.success);
  ASSERT_TRUE(reader.value.has_value());
  EXPECT_EQ((*reader.value)->size(), 5);

  char buffer[8] = {};
  EXPECT_EQ((*reader.value)->read(MutableSpan<char>(buffer, 5)), 5);
  EXPECT_EQ(std::string(buffer, 5), "hello");
  EXPECT_EQ((*reader.value)->read(MutableSpan<char>(buffer, 5)), 0);

  const std::string dst = path_join("downloaded.txt");
  Result<bool> download = local.download_to_local(*entry, dst);
  ASSERT_TRUE(download.success);
  EXPECT_TRUE(BLI_is_file(dst.c_str()));
  EXPECT_EQ(BLI_file_size(dst.c_str()), 5);

  /* Cancellation is reported as an error without leaving a partial file. */
  std::atomic<bool> cancel = true;
  OperationContext ctx;
  ctx.cancel = &cancel;
  const std::string cancelled_dst = path_join("cancelled.txt");
  Result<bool> cancelled = local.download_to_local(*entry, cancelled_dst, &ctx);
  EXPECT_FALSE(cancelled.success);
  EXPECT_EQ(cancelled.code, ErrorCode::Cancelled);
  EXPECT_FALSE(BLI_exists(cancelled_dst.c_str()));
}

TEST_F(VfsLocalTest, list_directory_cancellation)
{
  ASSERT_TRUE(BLI_file_touch(path_join("cancel.txt").c_str()));

  std::optional<Entry> dir_entry = make_entry(temp_dir);
  ASSERT_TRUE(dir_entry.has_value());

  std::atomic<bool> cancel = true;
  OperationContext ctx;
  ctx.cancel = &cancel;

  Result<Vector<Entry>> result = list_directory(*dir_entry, &ctx);
  EXPECT_FALSE(result.success);
  EXPECT_EQ(result.code, ErrorCode::Cancelled);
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

  /* Creating an existing folder is an error for a non-recursive call. */
  EXPECT_FALSE(entry->create_directory(false).success);
  /* Recursive creation of an existing folder is `mkdir -p` and not an error. */
  EXPECT_TRUE(entry->create_directory(true).success);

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

TEST_F(VfsLocalTest, unicode_names)
{
  const std::string dir = path_join("üñíçødé");
  ASSERT_TRUE(BLI_dir_create_recursive(dir.c_str()));

  const std::string file = dir + SEP_STR + "ファイル.txt";
  ASSERT_TRUE(BLI_file_touch(file.c_str()));
  FILE *fp = fopen(file.c_str(), "wb");
  ASSERT_TRUE(fp != nullptr);
  ASSERT_EQ(fwrite("data", 1, 4, fp), 4u);
  fclose(fp);

  std::optional<Entry> dir_entry = make_entry(dir);
  ASSERT_TRUE(dir_entry.has_value());
  Result<Vector<Entry>> list = list_directory(*dir_entry);
  ASSERT_TRUE(list.success);
  ASSERT_TRUE(list.value.has_value());
  EXPECT_EQ(list.value->size(), int64_t(1));
  const Entry &entry = (*list.value)[0];
  ASSERT_TRUE(entry.cached_stats().has_value());
  EXPECT_EQ(entry.cached_stats()->name, std::string("ファイル.txt"));
  EXPECT_GT(entry.cached_stats()->size, 0);

  std::string renamed = path_join("über");
  std::optional<Entry> renamed_entry = make_entry(renamed);
  ASSERT_TRUE(renamed_entry.has_value());
  EXPECT_TRUE(dir_entry->move(*renamed_entry).success);
  EXPECT_FALSE(BLI_is_dir(dir.c_str()));
  EXPECT_TRUE(BLI_is_dir(renamed.c_str()));
}

TEST_F(VfsLocalTest, webdav_url_unicode_roundtrip)
{
  Result<Entry> parsed = entry_from_user_path("http://host/dir/%C3%BCber%20datei.txt");
  ASSERT_TRUE(parsed.success);
  ASSERT_TRUE(parsed.value.has_value());
  EXPECT_EQ(std::string(parsed.value->path()), std::string("/dir/über datei.txt"));
  EXPECT_EQ(parsed.value->to_string(), "http://host/dir/%C3%BCber%20datei.txt");
}

}  // namespace blender::vfs::tests
