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
WebDavFileSystem::WebDavFileSystem(bool is_secure) : is_secure_(is_secure) {}

Result<bool> WebDavFileSystem::create_folder(const Entry & /*entry*/, bool /*recursive*/)
{
  BLI_assert_unreachable();
  return {};
}

Result<bool> WebDavFileSystem::delete_entry(const Entry & /*entry*/, bool /*recursive*/)
{
  BLI_assert_unreachable();
  return {};
}

Result<bool> WebDavFileSystem::rename(const Entry & /*entry*/, const Entry & /*new_location*/)
{
  BLI_assert_unreachable();
  return {};
}

Result<Vector<Entry>> WebDavFileSystem::list_directory(const Entry & /*entry*/) const
{
  BLI_assert_unreachable();
  return {};
}

Result<Stats> WebDavFileSystem::get_stats(const Entry & /*entry*/) const
{
  BLI_assert_unreachable();
  return {};
}
}  // namespace blender::vfs
