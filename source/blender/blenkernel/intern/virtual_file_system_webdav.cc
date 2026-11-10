/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_virtual_file_system.hh"

#include "virtual_file_system_intern.hh"

#ifdef WITH_VFS_WEBDAV
#  include "NET_webdav_client.hh"
#endif

namespace blender::vfs {
WebDavFileSystem::WebDavFileSystem(bool is_secure) : is_secure_(is_secure) {}

bool WebDavFileSystem::is_available() const
{
#ifdef WITH_VFS_WEBDAV
  return true;
#else
  /* The backend is compiled out when CURL or PugiXML is missing. */
  return false;
#endif
}

Capabilities WebDavFileSystem::capabilities() const
{
  Capabilities capabilities;
  capabilities.read = true;
  return capabilities;
}

Result<bool> WebDavFileSystem::create_folder(const Entry & /*entry*/, bool /*recursive*/)
{
  CLOG_WARN(VFS_LOG, "WebDAV create folder is not implemented yet");
  return Result<bool>::from_error(ErrorCode::Unsupported, "WebDAV is not implemented yet");
}

Result<bool> WebDavFileSystem::delete_entry(const Entry & /*entry*/, bool /*recursive*/)
{
  CLOG_WARN(VFS_LOG, "WebDAV delete is not implemented yet");
  return Result<bool>::from_error(ErrorCode::Unsupported, "WebDAV is not implemented yet");
}

Result<bool> WebDavFileSystem::rename(const Entry & /*entry*/, const Entry & /*new_location*/)
{
  CLOG_WARN(VFS_LOG, "WebDAV rename is not implemented yet");
  return Result<bool>::from_error(ErrorCode::Unsupported, "WebDAV is not implemented yet");
}

Result<Vector<Entry>> WebDavFileSystem::list_directory(const Entry & /*entry*/,
                                                       OperationContext * /*ctx*/) const
{
  CLOG_WARN(VFS_LOG, "WebDAV directory listing is not implemented yet");
  return Result<Vector<Entry>>::from_error(ErrorCode::Unsupported,
                                           "WebDAV is not implemented yet");
}

Result<Stats> WebDavFileSystem::get_stats(const Entry & /*entry*/) const
{
  CLOG_WARN(VFS_LOG, "WebDAV get stats is not implemented yet");
  return Result<Stats>::from_error(ErrorCode::Unsupported, "WebDAV is not implemented yet");
}
}  // namespace blender::vfs
