/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include "CLG_log.h"

#include "BKE_virtual_file_system.hh"

namespace blender::vfs {
/** Log category for the virtual file system. Enable with `--log vfs`. */
extern CLG_LogRef *VFS_LOG;

/**
 * Return true when \a path is the root of a file system.
 *
 * Examples: `/` on Unix, `C:\` or `\\server\share` on Windows.
 */
bool path_is_root(StringRef path);

class LocalFileSystem : public FileSystem {
 public:
  LocalFileSystem();

  Type type() const override
  {
    return Type::LOCAL;
  }

  bool is_available() const override
  {
    return true;
  }

  Capabilities capabilities() const override;
  Result<bool> create_folder(const Entry &entry, bool recursive) override;
  Result<bool> delete_entry(const Entry &entry, bool recursive) override;
  Result<bool> rename(const Entry &entry, const Entry &new_location) override;
  Result<Vector<Entry>> list_directory(const Entry &entry,
                                       OperationContext *ctx = nullptr) const override;
  Result<Stats> get_stats(const Entry &entry) const override;
  Result<std::unique_ptr<FileReader>> open_read(const Entry &entry,
                                                OperationContext *ctx = nullptr) const override;
  Result<bool> download_to_local(const Entry &entry,
                                 StringRef local_path,
                                 OperationContext *ctx = nullptr) const override;
};

class WebDavFileSystem : public FileSystem {
  /** Does the filesystem use http or https. */
  bool is_secure_ = false;

 public:
  WebDavFileSystem(bool is_secure);

  Type type() const override
  {
    return is_secure_ ? Type::WEBDAV_HTTPS : Type::WEBDAV_HTTP;
  }

  bool is_available() const override;
  Capabilities capabilities() const override;
  Result<bool> create_folder(const Entry &entry, bool recursive) override;
  Result<bool> delete_entry(const Entry &entry, bool recursive) override;
  Result<bool> rename(const Entry &entry, const Entry &new_location) override;
  Result<Vector<Entry>> list_directory(const Entry &entry,
                                       OperationContext *ctx = nullptr) const override;
  Result<Stats> get_stats(const Entry &entry) const override;
};
}  // namespace blender::vfs
