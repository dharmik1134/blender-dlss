/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BKE_virtual_file_system.hh"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>

#include "BLI_assert.hh"
#include "BLI_fileops.hh"
#include "BLI_path_utils.hh"
#include "BLI_string.hh"

/* For `S_ISDIR` on Windows. */
#ifdef WIN32
#  include "BLI_winstuff.hh"
#endif

#include "virtual_file_system_intern.hh"

namespace blender::vfs {

namespace {

std::string error_message_from_errno(const char *fallback)
{
  if (errno != 0) {
    const char *message = strerror(errno);
    if (message != nullptr) {
      return std::string(message);
    }
  }
  return std::string(fallback);
}

Stats stats_from_stat(const std::string &path, const BLI_stat_t &st)
{
  Stats stats{};
  stats.name = BLI_path_basename(path.c_str());
  stats.is_folder = S_ISDIR(st.st_mode);
  stats.is_root = path_is_root(path);
  stats.exists = true;
  stats.size = stats.is_folder ? 0 : int64_t(st.st_size);
  stats.last_modification_time = int64_t(st.st_mtime);
  stats.is_hidden = bool(BLI_file_attributes(path.c_str()) & FILE_ATTR_HIDDEN);
#ifndef WIN32
  stats.is_hidden |= BLI_path_has_hidden_component(path.c_str());
#endif
  return stats;
}

Result<Stats> local_get_stats(const std::string &path)
{
  BLI_stat_t st;
  errno = 0;
  if (BLI_stat(path.c_str(), &st) != 0) {
    const int error = errno;
    if (error == ENOENT || error == ENOTDIR) {
      Stats stats{};
      stats.name = BLI_path_basename(path.c_str());
      stats.is_root = path_is_root(path);
      stats.exists = false;
      return Result<Stats>::from_value(std::move(stats));
    }
    errno = error;
    return Result<Stats>::from_error(
        error_message_from_errno("Unable to read file statistics").c_str());
  }
  return Result<Stats>::from_value(stats_from_stat(path, st));
}

Stats stats_from_direntry(const direntry &entry)
{
  Stats stats{};
  stats.name = entry.relname != nullptr ? entry.relname : "";
  stats.is_folder = S_ISDIR(entry.type);
  stats.is_root = false;
  stats.exists = entry.type != 0;
  stats.size = stats.is_folder ? 0 : int64_t(entry.s.st_size);
  stats.last_modification_time = int64_t(entry.s.st_mtime);
  if (entry.path != nullptr) {
    stats.is_hidden = bool(BLI_file_attributes(entry.path) & FILE_ATTR_HIDDEN);
  }
#ifndef WIN32
  if (entry.relname != nullptr) {
    stats.is_hidden |= BLI_path_has_hidden_component(entry.relname);
  }
#endif
  return stats;
}

}  // namespace

LocalFileSystem::LocalFileSystem() = default;

Result<bool> LocalFileSystem::create_folder(const Entry &entry, bool recursive)
{
  if (entry.type() != Type::LOCAL) {
    return Result<bool>::from_error("Entry does not belong to the local file system");
  }

  const std::string path(entry.path());
  Result<Stats> stats_result = local_get_stats(path);
  if (!stats_result.success) {
    return Result<bool>::from_error(stats_result.error_message.c_str());
  }
  const Stats &stats = *stats_result.value;
  if (stats.exists) {
    if (stats.is_folder) {
      /* Already exists, `mkdir -p` semantics. */
      return Result<bool>::from_value(true);
    }
    return Result<bool>::from_error("A file with the same name already exists");
  }

  if (!recursive) {
    std::optional<Entry> parent = entry.parent();
    if (!parent.has_value()) {
      return Result<bool>::from_error("Cannot create a file-system root");
    }
    if (!BLI_is_dir(parent->path().data())) {
      return Result<bool>::from_error("Parent directory does not exist");
    }
  }

  errno = 0;
  if (!BLI_dir_create_recursive(path.c_str())) {
    return Result<bool>::from_error(
        error_message_from_errno("Unable to create directory").c_str());
  }
  return Result<bool>::from_value(true);
}

Result<bool> LocalFileSystem::delete_entry(const Entry &entry, bool recursive)
{
  if (entry.type() != Type::LOCAL) {
    return Result<bool>::from_error("Entry does not belong to the local file system");
  }

  const std::string path(entry.path());
  Result<Stats> stats_result = local_get_stats(path);
  if (!stats_result.success) {
    return Result<bool>::from_error(stats_result.error_message.c_str());
  }
  const Stats &stats = *stats_result.value;
  if (!stats.exists) {
    return Result<bool>::from_error("Path does not exist");
  }
  if (stats.is_root) {
    return Result<bool>::from_error("Refusing to delete a file-system root");
  }

  const bool is_folder = stats.is_folder;
  /* Note: `BLI_delete` does not accept `recursive` for files. */
  const bool do_recursive = recursive && is_folder;

  errno = 0;
  if (BLI_delete(path.c_str(), is_folder, do_recursive) != 0) {
    return Result<bool>::from_error(error_message_from_errno("Unable to delete").c_str());
  }
  return Result<bool>::from_value(true);
}

Result<bool> LocalFileSystem::rename(const Entry &entry, const Entry &new_location)
{
  if (entry.type() != Type::LOCAL || new_location.type() != Type::LOCAL) {
    return Result<bool>::from_error("Entry does not belong to the local file system");
  }

  const std::string src(entry.path());
  const std::string dst(new_location.path());
  if (BLI_path_cmp(src.c_str(), dst.c_str()) == 0) {
    return Result<bool>::from_value(true);
  }
  if (path_is_root(src) || path_is_root(dst)) {
    return Result<bool>::from_error("Cannot move a file-system root");
  }

  Result<Stats> src_stats = local_get_stats(src);
  if (!src_stats.success) {
    return Result<bool>::from_error(src_stats.error_message.c_str());
  }
  if (!src_stats.value->exists) {
    return Result<bool>::from_error("Source path does not exist");
  }

  Result<Stats> dst_stats = local_get_stats(dst);
  if (!dst_stats.success) {
    return Result<bool>::from_error(dst_stats.error_message.c_str());
  }
  if (dst_stats.value->exists) {
    return Result<bool>::from_error("Target path already exists");
  }

  std::optional<Entry> dst_parent = new_location.parent();
  if (!dst_parent.has_value() || !BLI_is_dir(dst_parent->path().data())) {
    return Result<bool>::from_error("Target directory does not exist");
  }

  errno = 0;
  if (BLI_rename(src.c_str(), dst.c_str()) != 0) {
    return Result<bool>::from_error(error_message_from_errno("Unable to move or rename").c_str());
  }
  return Result<bool>::from_value(true);
}

Result<Vector<Entry>> LocalFileSystem::list_directory(const Entry &entry) const
{
  if (entry.type() != Type::LOCAL) {
    return Result<Vector<Entry>>::from_error("Entry does not belong to the local file system");
  }

  const std::string root(entry.path());
  if (!BLI_is_dir(root.c_str())) {
    return Result<Vector<Entry>>::from_error("Not a directory");
  }

  direntry *files = nullptr;
  const uint files_num = BLI_filelist_dir_contents(root.c_str(), &files);

  Vector<Entry> entries;
  entries.reserve(int64_t(files_num));
  for (uint i = 0; i < files_num; i++) {
    const direntry &file = files[i];
    if (FILENAME_IS_CURRPAR(file.relname)) {
      continue;
    }
    std::optional<Entry> child = entry.join(file.relname);
    if (!child.has_value()) {
      continue;
    }
    /* Avoid a second stat for every listed item. */
    child->stats_ = stats_from_direntry(file);
    entries.append(std::move(*child));
  }

  BLI_filelist_free(files, files_num);
  return Result<Vector<Entry>>::from_value(std::move(entries));
}

Result<Stats> LocalFileSystem::get_stats(const Entry &entry) const
{
  if (entry.type() != Type::LOCAL) {
    return Result<Stats>::from_error("Entry does not belong to the local file system");
  }
  return local_get_stats(std::string(entry.path()));
}
}  // namespace blender::vfs
