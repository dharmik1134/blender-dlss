/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BKE_virtual_file_system.hh"

#include "BLI_assert.hh"
#include "CLG_log.h"
#include "virtual_file_system_intern.hh"

#include <memory>

static CLG_LogRef LOG = {"vfs"};

namespace blender::vfs {
  static std::unique_ptr<LocalFileSystem> local_file_system_;
  static std::unique_ptr<WebDavFileSystem> webdav_http_file_system_;
  static std::unique_ptr<WebDavFileSystem> webdav_https_file_system_;

  /* Entry */

  Result<Stats> Entry::get_stats()
  {
    return file_system_.get_stats();
  }

  Result<bool> Entry::create_directory()
  {
    Result<bool> result = file_system_.create_folder(*this);
    /* The entry changed, cached stats are no longer valid. */
    if (result.success) {
      stats_.reset();
    }
    return result;
  }

  Result<bool> Entry::delete_entry(bool recursive)
  {
    Result<bool> result = file_system_.delete_entry(*this, recursive);
    if (result.success) {
      stats_.reset();
    }
    return result;
  }

  Result<bool> Entry::move(const Entry& new_location)
  {
    Result<bool> result = file_system_.rename(*this, new_location);
    if (result.success) {
      stats_.reset();
    }
    return result;
  }

  /* FileSystem */

  void FileSystem::init()
  {
    local_file_system_ = std::make_unique<LocalFileSystem>();
    webdav_http_file_system_ = std::make_unique<WebDavFileSystem>(/* is_secure */ false);
    webdav_https_file_system_ = std::make_unique<WebDavFileSystem>(/* is_secure */ true);
  }

  void FileSystem::exit()
  {
    local_file_system_.reset();
    webdav_http_file_system_.reset();
    webdav_https_file_system_.reset();
  }

  FileSystem& FileSystem::get(Type type)
  {
    switch (type) {
      case Type::LOCAL: {
        BLI_assert(local_file_system_ != nullptr);
        return *local_file_system_;
      }
      case Type::WEBDAV_HTTP: {
        BLI_assert(webdav_http_file_system_ != nullptr);
        return *webdav_http_file_system_;
      }
      case Type::WEBDAV_HTTPS: {
        BLI_assert(webdav_https_file_system_ != nullptr);
        return *webdav_https_file_system_;
      }
    }
    BLI_assert_unreachable();
    return *local_file_system_;
  }
}
