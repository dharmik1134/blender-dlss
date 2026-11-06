/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>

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
   * Draft result struct for errors that occure when using IO.
   */
  template<typename T = void> struct Result {
    bool success = true;
    std::string error_message;
    std::optional<T> value;

    static Result from_error(const char *error_msg) noexcept
    {
      Result r{};
      r.success = false;
      if (error_msg)
        r.error_message = error_msg;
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
    bool is_folder;
    /** Is the item hidden. */
    bool is_hidden;
    bool is_root;
    /** Does the item exist. */
    bool exists;
    /** Size of the item, directory = 0 */
    int64_t size;
    int64_t last_modification_time = -1;
  };

  /**
   * URL oriented path structure.
   */
  class Entry {
    FileSystem& file_system_;
    std::string end_point_;
    std::string file_path_;
    std::optional<Stats> stats_;

    /**
     * Construct a virtual file system entry out of the given #path.
     *
     * File system type is detected by extracting the protocol from the URL.
     * `file://` == Type::Local, `http://` == Type::WEBDAV_HTTP`, `https://` == Type::WEBDAV_HTTPS.
     *
     * When protocol cannot be parsed, it is assumed that the file system type is Type::LOCAL.
     */
    Entry(StringRef url);

    /**
     * Construct a virtual file system entry from the given #file_system_type, end_point and path.
     *
     * Path is relative
     */
    Entry(Type file_system_type, StringRef end_point, StringRef path);

    /**
     * When
     */
    Result<Stats> get_stats();

    /** Serialize back to canonical form. */
    std::string to_string() const;

    void normalize();
    std::optional<Entry> parent() const;
    std::optional<Entry> join(StringRef child_name) const;

    Result<bool> create_directory();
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
      static FileSystem& get(Type type);

      virtual Result<bool> create_folder(const Entry& entry) = 0;
      virtual Result<bool> delete_entry(const Entry& entry, bool recursive = false) = 0;
      virtual Result<bool> rename(const Entry& entry, const Entry& new_location) = 0;
      virtual Result<Vector<Entry>> list_directory() const = 0;
      virtual Result<Stats> get_stats() const = 0;

  };
}
