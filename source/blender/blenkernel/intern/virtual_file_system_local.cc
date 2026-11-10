/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BKE_virtual_file_system.hh"

#include "BLI_assert.hh"
#include "virtual_file_system_intern.hh"

namespace blender::vfs {
LocalFileSystem::LocalFileSystem() = default;

Result<bool> LocalFileSystem::create_folder(const Entry &entry, bool recursive)
{
  BLI_assert_unreachable();
  return {};
}

Result<bool> LocalFileSystem::delete_entry(const Entry &, bool)
{
  BLI_assert_unreachable();
  return {};
}

Result<bool> LocalFileSystem::rename(const Entry &, const Entry &)
{
  BLI_assert_unreachable();
  return {};
}

Result<Vector<Entry>> LocalFileSystem::list_directory() const
{
  BLI_assert_unreachable();
  return {};
}

Result<Stats> LocalFileSystem::get_stats() const
{
  BLI_assert_unreachable();
  return {};
}
}  // namespace blender::vfs
