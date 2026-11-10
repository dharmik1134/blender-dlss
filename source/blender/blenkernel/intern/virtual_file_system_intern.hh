/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include "CLG_log.h"

#include <memory>

#include "BKE_virtual_file_system.hh"

namespace blender::vfs {
/** Log category for the virtual file system. Enable with `--log vfs`. */
extern CLG_LogRef *VFS_LOG;

/**
 * Percent-decode `%XX` sequences in \a encoded.
 *
 * Invalid or incomplete sequences are kept verbatim.
 */
std::string url_percent_decode(StringRef encoded);

/**
 * Percent-encode \a decoded for use in a URL path.
 *
 * `/` and `:` are left unescaped so that path separators and Windows drive
 * letters stay readable.
 */
std::string url_percent_encode(StringRef decoded);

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
  struct Impl;

  /** Does the filesystem use http or https. */
  bool is_secure_ = false;
  std::unique_ptr<Impl> impl_;

 public:
  WebDavFileSystem(bool is_secure);
  ~WebDavFileSystem() override;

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
  Result<std::unique_ptr<FileReader>> open_read(const Entry &entry,
                                                OperationContext *ctx = nullptr) const override;
  Result<bool> download_to_local(const Entry &entry,
                                 StringRef local_path,
                                 OperationContext *ctx = nullptr) const override;
};
}  // namespace blender::vfs
