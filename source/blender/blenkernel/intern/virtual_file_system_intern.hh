/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include "BKE_virtual_file_system.hh"

namespace blender::vfs {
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

  Result<bool> create_folder(const Entry &entry, bool recursive) override;
  Result<bool> delete_entry(const Entry &entry, bool recursive) override;
  Result<bool> rename(const Entry &entry, const Entry &new_location) override;
  Result<Vector<Entry>> list_directory(const Entry &entry) const override;
  Result<Stats> get_stats(const Entry &entry) const override;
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

  Result<bool> create_folder(const Entry &entry, bool recursive) override;
  Result<bool> delete_entry(const Entry &entry, bool recursive) override;
  Result<bool> rename(const Entry &entry, const Entry &new_location) override;
  Result<Vector<Entry>> list_directory(const Entry &entry) const override;
  Result<Stats> get_stats(const Entry &entry) const override;
};
}  // namespace blender::vfs
