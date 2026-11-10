/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * \section vfs_layer_overview File-system layer overview
 *
 * Blender accesses data-blocks and their file references through several layers. Each layer
 * only depends on the layers below it; going up adds knowledge, going down removes it.
 *
 * \verbatim
 *  +--------------------------------------------------------------------------+
 *  |  UI / Editors / Python                                                   |
 *  |  file browser, Asset Browser, operators, scripts                         |
 *  +--------------------------------------------------------------------------+
 *                                  | uses
 *                                  v
 *  +--------------------------------------------------------------------------+
 *  |  RNA (makesrna)                    DNA (makesdna)                        |
 *  |  runtime API over DNA,             struct layouts, ID datablocks,        |
 *  |  C <-> Python, property access     .blend file format and versioning     |
 *  +--------------------------------------------------------------------------+
 *                                  | uses (BKE_ convenience / ID APIs)
 *                                  v
 *  +--------------------------------------------------------------------------+
 *  |  BKE_ (blenkernel)                                                       |
 *  |                                                                          |
 *  |   +-----------------------------+  +---------------------------------+   |
 *  |   | BPath (BKE_bpath.hh)        |  | VFS (BKE_virtual_file_system.hh)|   |
 *  |   | ID path traversal           |  | Entry, Stats, FileSystem        |   |
 *  |   | "//" relative paths,        |  | Local & WebDAV file systems     |   |
 *  |   | rebase, missing-file search |  | create/delete/move/list/stat    |   |
 *  |   +-----------------------------+  +---------------------------------+   |
 *  |                                                                          |
 *  |  BPath  = what path does an ID reference? (ID-aware, no I/O policy)      |
 *  |  VFS    = how do we read/write a path?    (I/O-aware, no ID knowledge)   |
 *  +--------------------------------------------------------------------------+
 *                                  | uses
 *                                  v
 *  +--------------------------------------------------------------------------+
 *  |  BLI_ (blenlib)                                                          |
 *  |  BLI_path_utils, BLI_fileops, BLI_filelist, BLI_tempfile, ...            |
 *  |  portable file & path primitives, UTF-8 (Windows wide-char internally)   |
 *  +--------------------------------------------------------------------------+
 *                                  | uses
 *                                  v
 *  +--------------------------------------------------------------------------+
 *  |  OS: libc / POSIX / Win32 / HTTP(S) stack                                |
 *  +--------------------------------------------------------------------------+
 * \endverbatim
 *
 * Rules of thumb:
 * - UI and RNA never call BLI_ file I/O directly; they go through BKE.
 * - BPath rewrites paths stored in IDs. It does not perform file I/O itself.
 * - VFS performs file I/O. It knows about file systems and URLs, not about IDs.
 * - `//` (blend-file relative) paths are a BPath concept. Resolve them with `BLI_path_abs()`
 *   (or a BPath helper) before constructing a `vfs::Entry`.
 * - BLI_ has no dependency on DNA, RNA or BKE. Anything below BLI_ must stay that way.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

namespace blender::vfs {
class FileSystem;
class LocalFileSystem;
class WebDavFileSystem;

enum class Type {
  LOCAL,
  WEBDAV_HTTP,
  WEBDAV_HTTPS,
};

/**
 * Draft result struct for errors that occur when using IO.
 */
template<typename T = void> struct Result {
  bool success = true;
  std::string error_message;
  std::optional<T> value;

  static Result from_error(const char *error_msg) noexcept
  {
    Result r{};
    r.success = false;
    if (error_msg) {
      r.error_message = error_msg;
    }
    return r;
  }

  static Result from_value(T value) noexcept
  {
    Result r{};
    r.value = std::move(value);
    return r;
  }
};

/**
 *  File system data of a file or directory
 */
struct Stats {
  /** Name of the file or directory. */
  std::string name;
  /** Is the item a directory. */
  bool is_folder = false;
  /** Is the item hidden. */
  bool is_hidden = false;
  bool is_root = false;
  /** Does the item exist. */
  bool exists = false;
  /** Size of the item, directory = 0 */
  int64_t size = 0;
  int64_t last_modification_time = -1;
};

/**
 * URL oriented path structure.
 *
 * For `Type::LOCAL` the path is stored as a canonical absolute native file-system path
 * (no trailing separator, except for file-system roots such as `/` or `C:\`).
 * For WebDAV it is an absolute URL path using forward slashes.
 */
class Entry {
  friend class LocalFileSystem;
  friend class WebDavFileSystem;

  FileSystem *file_system_ = nullptr;
  std::string end_point_;
  std::string file_path_;
  std::optional<Stats> stats_;

  /**
   * Construct a virtual file system entry from the given #file_system_type, end_point and path.
   *
   * Path is relative to the end_point. It is normalized by the constructor.
   */
  Entry(Type file_system_type, StringRef end_point, StringRef path);

 public:
  /**
   * Construct a virtual file system entry out of the given #url.
   *
   * File system type is detected by extracting the protocol from the URL.
   * `file://` == Type::LOCAL, `http://` == Type::WEBDAV_HTTP, `https://` == Type::WEBDAV_HTTPS.
   *
   * When the protocol cannot be parsed, it is assumed that the file system type is Type::LOCAL.
   */
  static Result<Entry> from_url(StringRef url);

  /**
   * Construct a virtual file system entry from the given #file_system_type, end_point and path.
   */
  static Result<Entry> from_path(Type file_system_type, StringRef end_point, StringRef path);

  /** File system type this entry belongs to. */
  Type type() const;

  /** End point (host) of the file system. Empty for local file systems. */
  StringRef end_point() const
  {
    return end_point_;
  }

  /**
   * Canonical path of the entry.
   * For local file systems this is an absolute native path.
   */
  StringRef path() const
  {
    return file_path_;
  }

  /** Cached stats, when they have been queried before. */
  const std::optional<Stats> &cached_stats() const
  {
    return stats_;
  }

  /**
   * Get the stats of this entry. Results are cached until the entry is modified.
   */
  Result<Stats> get_stats();

  /** Serialize back to canonical form. */
  std::string to_string() const;

  /** Normalize the path for the file system type. */
  void normalize();

  /** Get the parent entry, or `std::nullopt` for a file-system root. */
  std::optional<Entry> parent() const;

  /**
   * Create a new entry by joining \a child_name to this entry.
   *
   * \a child_name must be a single path component (no separators, not `.` or `..`), otherwise
   * `std::nullopt` is returned.
   */
  std::optional<Entry> join(StringRef child_name) const;

  Result<bool> create_directory(bool recursive = false);
  Result<bool> delete_entry(bool recursive = false);

  /**
   * Move an entry (file or directory) to a different location.
   * \a new_location is the new location of the entry, not the parent.
   *
   * It is allowed to move to different directories, but not switch to other file systems.
   */
  Result<bool> move(const Entry &new_location);
};

/**
 * A file system is a way how files and directories are being accessed.
 *
 * Any FileIO operation in Blender would eventually need to use this component.
 */
class FileSystem {
 public:
  using Type = ::blender::vfs::Type;

  virtual ~FileSystem() = default;

  /**
   * Initialize virtual file system.
   *
   * Should be called during startup and before first usage.
   * Function would create global FileSystem for Local and WebDav.
   */
  static void init();

  /**
   * Deinitialize virtual file system.
   *
   * Should be called during exit, after its last usage. Frees global memory
   */
  static void exit();

  /**
   * Get a file system object for the given type.
   *
   * The file system objects are global objects.
   */
  static FileSystem &get(Type type);

  /** Type of file system implemented by this instance. */
  virtual Type type() const = 0;

  virtual Result<bool> create_folder(const Entry &entry, bool recursive = false) = 0;
  virtual Result<bool> delete_entry(const Entry &entry, bool recursive = false) = 0;
  virtual Result<bool> rename(const Entry &entry, const Entry &new_location) = 0;
  virtual Result<Vector<Entry>> list_directory(const Entry &entry) const = 0;
  virtual Result<Stats> get_stats(const Entry &entry) const = 0;
};

/**
 * List the direct children of \a entry using the file system it belongs to.
 *
 * Returns an error when \a entry is not a directory.
 */
Result<Vector<Entry>> list_directory(const Entry &entry);

}  // namespace blender::vfs
