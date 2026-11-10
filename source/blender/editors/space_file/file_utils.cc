/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spfile
 */

#include "BLI_fileops.hh"
#include "BLI_path_utils.hh"
#include "BLI_rect.hh"
#include "BLI_string.hh"
#include "BLI_string_ref.hh"

#include <functional>
#include <mutex>
#include <string>

#include "CLG_log.h"

#include "BKE_appdir.hh"
#include "BKE_blendfile.hh"
#include "BKE_virtual_file_system.hh"

#include "DNA_screen_types.h"

#include "ED_fileselect.hh"

#include "file_intern.hh"

namespace blender {

/** Log category for the File Browser download cache. Matches `--log vfs`. */
static CLG_LogRef LOG = {"vfs.cache"};

void file_tile_boundbox(const ARegion *region, FileLayout *layout, const int file, rcti *r_bounds)
{
  int xmin, ymax;

  ED_fileselect_layout_tilepos(layout, file, &xmin, &ymax);
  ymax = int(region->v2d.tot.ymax) - ymax; /* real, view space ymax */
  BLI_rcti_init(r_bounds,
                xmin,
                xmin + layout->tile_w + layout->tile_border_x,
                ymax - layout->tile_h - layout->tile_border_y,
                ymax);
}

void file_path_to_ui_path(const char *path, MutableCStr r_path)
{
  char tmp_path[FILE_MAX_LIBEXTRA];
  STRNCPY(tmp_path, path);
  BLI_path_slash_rstrip(tmp_path);
  STRNCPY(r_path, BKE_blendfile_extension_check(tmp_path) ? tmp_path : path);
}

bool file_path_is_url(StringRef path)
{
  return path.startswith("http://") || path.startswith("https://") || path.startswith("file:");
}

bool file_path_join_dir(char *dst, size_t dst_size, const char *dir, const char *name)
{
  if (!file_path_is_url(dir)) {
    BLI_path_join(MutableCStr(dst, dst_size), dir, name);
    return true;
  }

  vfs::Result<vfs::Entry> entry = vfs::entry_from_user_path(dir);
  if (!entry.success || !entry.value.has_value()) {
    return false;
  }
  vfs::Result<vfs::Entry> child = entry.value->join_relative(name);
  if (!child.success || !child.value.has_value()) {
    return false;
  }
  const std::string path = vfs::path_to_ui_string(*child.value);
  if (path.size() >= dst_size) {
    return false;
  }
  BLI_strncpy(dst, path.c_str(), dst_size);
  return true;
}

/** Extract a short, safe file extension from a URL path, used for the download cache. */
static std::string file_path_cache_extension(StringRef path)
{
  const int64_t slash = path.rfind('/');
  const int64_t dot = path.rfind('.');
  if (dot <= slash || dot < 0) {
    return {};
  }
  const StringRef extension = path.substr(dot);
  if (extension.size() > 16) {
    return {};
  }
  std::string result;
  for (const char ch : extension) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
        c == '_' || c == '-')
    {
      result.push_back(ch);
    }
    else {
      return {};
    }
  }
  return result;
}

bool file_path_download_to_cache(const char *path,
                                 char r_local_path[FILE_MAX_LIBEXTRA],
                                 std::string *r_error_message,
                                 const std::atomic<bool> *cancel)
{
  if (!file_path_is_url(path)) {
    BLI_strncpy(r_local_path, path, FILE_MAX_LIBEXTRA);
    return true;
  }

  vfs::Result<vfs::Entry> entry = vfs::entry_from_user_path(path);
  if (!entry.success || !entry.value.has_value()) {
    CLOG_WARN(&LOG, "Cannot parse remote path '%s': %s", path, entry.error_message.c_str());
    if (r_error_message) {
      *r_error_message = entry.error_message;
    }
    return false;
  }
  const std::string entry_path(entry.value->path());

  if (entry.value->type() == vfs::Type::LOCAL) {
    /* `file://` URLs refer to the local file system, use the native path. */
    const std::string native_path = vfs::path_to_ui_string(*entry.value);
    if (native_path.size() >= FILE_MAX_LIBEXTRA) {
      if (r_error_message) {
        *r_error_message = "Path is too long";
      }
      return false;
    }
    BLI_strncpy(r_local_path, native_path.c_str(), FILE_MAX_LIBEXTRA);
    return true;
  }

  const vfs::FileSystem &file_system = vfs::FileSystem::get(entry.value->type());
  if (!file_system.is_available()) {
    CLOG_WARN(&LOG,
              "Cannot download '%s': file system is not available",
              entry_path.c_str());
    if (r_error_message) {
      *r_error_message = "File system is not available";
    }
    return false;
  }

  /* The cache is shared with preview worker threads, serialize downloads. */
  static std::mutex cache_mutex;
  std::lock_guard lock(cache_mutex);

  char cache_dir[FILE_MAX];
  BLI_path_join(cache_dir, BKE_tempdir_session(), "vfs_cache");
  BLI_dir_create_recursive(cache_dir);

  const std::string canonical_path = vfs::path_to_ui_string(*entry.value);
  const size_t url_hash = std::hash<std::string>{}(canonical_path);
  const std::string cache_name = std::to_string(url_hash) +
                                 file_path_cache_extension(entry.value->path());
  char cache_path[FILE_MAX];
  BLI_path_join(cache_path, cache_dir, cache_name.c_str());

  if (BLI_is_file(cache_path)) {
    CLOG_DEBUG(&LOG, "Using cached download for '%s'", entry_path.c_str());
    BLI_strncpy(r_local_path, cache_path, FILE_MAX_LIBEXTRA);
    return true;
  }

  CLOG_INFO(&LOG, "Downloading '%s' into the session cache", entry_path.c_str());

  /* Download to a temporary file first, so an interrupted transfer is never reused. */
  char cache_tmp[FILE_MAX];
  BLI_path_join(cache_tmp, cache_dir, (cache_name + ".part").c_str());
  if (BLI_exists(cache_tmp)) {
    BLI_delete(cache_tmp, false, false);
  }

  vfs::OperationContext ctx;
  ctx.cancel = cancel;
  vfs::Result<bool> result = file_system.download_to_local(*entry.value, cache_tmp, &ctx);
  if (!result.success) {
    CLOG_WARN(&LOG,
              "Failed to download '%s': %s",
              entry_path.c_str(),
              result.error_message.c_str());
    BLI_delete(cache_tmp, false, false);
    if (r_error_message) {
      *r_error_message = result.error_message;
    }
    return false;
  }
  if (BLI_rename_overwrite(cache_tmp, cache_path) != 0) {
    CLOG_WARN(&LOG, "Failed to finalize the cached download for '%s'", entry_path.c_str());
    BLI_delete(cache_tmp, false, false);
    if (r_error_message) {
      *r_error_message = "Could not finalize the download cache";
    }
    return false;
  }

  CLOG_DEBUG(&LOG, "Cached download of '%s' at '%s'", entry_path.c_str(), cache_path);

  BLI_strncpy(r_local_path, cache_path, FILE_MAX_LIBEXTRA);
  return true;
}

}  // namespace blender
