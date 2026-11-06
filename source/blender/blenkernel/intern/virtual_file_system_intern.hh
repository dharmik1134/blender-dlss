/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include "BKE_virtual_file_system.hh"

namespace blender::vfs {
  class LocalFileSystem: public FileSystem {
    public:
      LocalFileSystem();

      Result<bool> create_folder(const Entry& entry) override;
      Result<bool> delete_entry(const Entry& entry, bool recursive) override;
      Result<bool> rename(const Entry& entry, const Entry& new_location) override;
      Result<Vector<Entry>> list_directory() const override;
      Result<Stats> get_stats() const override;
  };

  class WebDavFileSystem: public FileSystem {
    /** Does the filesystem use http or https. */
    bool is_secure_ = false;

    public:
      WebDavFileSystem(bool is_secure);

      Result<bool> create_folder(const Entry& entry) override;
      Result<bool> delete_entry(const Entry& entry, bool recursive) override;
      Result<bool> rename(const Entry& entry, const Entry& new_location) override;
      Result<Vector<Entry>> list_directory() const override;
      Result<Stats> get_stats() const override;
  };
}
