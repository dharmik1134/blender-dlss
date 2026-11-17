/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

/** iPadOS document access. Only original picker URLs and resolved bookmarks confer access.
 *
 * Bookmarked roots remain accessible for the session because Blender loads images, libraries and
 * caches lazily. Forgetting a bookmark or destroying this object releases its scope. Call picker
 * and bookmark methods on the main thread. Coordinated operations may also run on worker threads.
 */
class GHOST_DocumentIOS {
 public:
  enum class PickerMode { Folder, Import, Export };
  enum class Status { Pending, Selected, Cancelled, Error };

  struct Result {
    Status status = Status::Pending;
    std::string path;
    std::string error;
  };

  struct Bookmark {
    std::string identifier;
    std::string path;
    std::string name;
    std::string error;
    bool directory = false;
    bool available = false;
    bool changed = false;
  };

  /** A separate store can be supplied by the native regression test. */
  explicit GHOST_DocumentIOS(const char *store_path = nullptr);
  ~GHOST_DocumentIOS();
  GHOST_DocumentIOS(const GHOST_DocumentIOS &) = delete;
  GHOST_DocumentIOS &operator=(const GHOST_DocumentIOS &) = delete;
  static GHOST_DocumentIOS &get();

  /** Optional sidebar label for a known directory. Purely lexical; confers no file access. */
  static const char *getSpecialDirectoryName(const char *path);

  /** Zero means presentation failed; one outstanding picker per manager. */
  uint64_t showPicker(PickerMode mode, const char *path, std::string &error);
  Result pickerResult(uint64_t request, bool consume = true);
  void cancelPicker(uint64_t request);

  std::vector<Bookmark> bookmarks();
  bool forgetBookmark(const char *identifier, std::string &error);
  bool restoreBookmarks(std::string &error);
  std::string storageError() const;

  /** Accept an NSURL from UIKit, never an NSURL reconstructed from an untrusted path. */
  bool grantDirectoryURL(void *url, std::string &path, std::string &error);
  /** Copy a single original UIKit URL into Documents/Imports, without retaining permission. */
  static bool importURL(void *url, std::string &path, std::string &error);
  bool hasAccess(const char *path);
  bool hasDirectoryAccess(const char *path);
  bool isSandboxPath(const char *path) const;

  using Accessor = std::function<bool(const char *path)>;
  bool read(const char *path, const Accessor &accessor, std::string &error);
  /** Blend saves create temporary/backup siblings and therefore require a directory grant. */
  bool write(const char *path, const Accessor &accessor, std::string &error);
  /** Coordinate directory creation or a group of related cache/config writes. */
  bool writeDirectory(const char *path, const Accessor &accessor, std::string &error);

  /** File presenters must be unregistered while iPadOS suspends the application. */
  void setBackground(bool background);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
