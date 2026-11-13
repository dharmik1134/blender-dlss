/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BKE_virtual_file_system.hh"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#include "BLI_assert.hh"
#include "BLI_fileops.hh"
#include "BLI_path_utils.hh"
#include "BLI_string.hh"

/* For `S_ISDIR` on Windows. */
#ifdef WIN32
#  include "BLI_winstuff.hh"
#endif

#include "virtual_file_system_intern.hh"

namespace blender::vfs {

namespace {

std::string error_message_from_errno(const char *fallback)
{
  if (errno != 0) {
    const char *message = strerror(errno);
    if (message != nullptr) {
      return std::string(message);
    }
  }
  return std::string(fallback);
}

Stats stats_from_stat(const std::string &path, const BLI_stat_t &st)
{
  Stats stats{};
  stats.name = BLI_path_basename(path.c_str());
  stats.is_folder = S_ISDIR(st.st_mode);
  stats.is_root = path_is_root(path);
  stats.exists = true;
  stats.size = stats.is_folder ? 0 : int64_t(st.st_size);
  stats.last_modification_time = int64_t(st.st_mtime);
  const eFileAttributes attributes = BLI_file_attributes(path.c_str());
  stats.is_hidden = bool(attributes & FILE_ATTR_HIDDEN);
  stats.is_link = bool(attributes & FILE_ATTR_ANY_LINK);
  stats.read_only = bool(attributes & FILE_ATTR_READONLY);
  stats.is_offline = bool(attributes & FILE_ATTR_OFFLINE);
#ifndef WIN32
  stats.is_hidden |= BLI_path_has_hidden_component(path.c_str());
#endif
  return stats;
}

Result<Stats> local_get_stats(const std::string &path)
{
  BLI_stat_t st;
  errno = 0;
  if (BLI_stat(path.c_str(), &st) != 0) {
    const int error = errno;
    if (error == ENOENT || error == ENOTDIR) {
      Stats stats{};
      stats.name = BLI_path_basename(path.c_str());
      stats.is_root = path_is_root(path);
      stats.exists = false;
      return Result<Stats>::from_value(std::move(stats));
    }
    errno = error;
    return Result<Stats>::from_error(
        error_message_from_errno("Unable to read file statistics").c_str());
  }
  return Result<Stats>::from_value(stats_from_stat(path, st));
}

Stats stats_from_direntry(const direntry &entry)
{
  Stats stats{};
  stats.name = entry.relname != nullptr ? entry.relname : "";
  stats.is_folder = S_ISDIR(entry.type);
  stats.is_root = false;
  stats.exists = entry.type != 0;
  stats.size = stats.is_folder ? 0 : int64_t(entry.s.st_size);
  stats.last_modification_time = int64_t(entry.s.st_mtime);
  if (entry.path != nullptr) {
    const eFileAttributes attributes = BLI_file_attributes(entry.path);
    stats.is_hidden = bool(attributes & FILE_ATTR_HIDDEN);
    stats.is_link = bool(attributes & FILE_ATTR_ANY_LINK);
    stats.read_only = bool(attributes & FILE_ATTR_READONLY);
    stats.is_offline = bool(attributes & FILE_ATTR_OFFLINE);
  }
#ifndef WIN32
  if (entry.relname != nullptr) {
    stats.is_hidden |= BLI_path_has_hidden_component(entry.relname);
  }
#endif
  return stats;
}

class LocalFileReader : public FileReader {
  FILE *file_ = nullptr;
  int64_t size_ = -1;

 public:
  LocalFileReader(FILE *file, int64_t size) : file_(file), size_(size) {}

  ~LocalFileReader() override
  {
    if (file_ != nullptr) {
      fclose(file_);
    }
  }

  int64_t read(MutableSpan<char> r_buffer) override
  {
    if (file_ == nullptr) {
      return -1;
    }
    return int64_t(fread(r_buffer.data(), 1, size_t(r_buffer.size()), file_));
  }

  int64_t size() const override
  {
    return size_;
  }
};

}  // namespace

LocalFileSystem::LocalFileSystem() = default;

Capabilities LocalFileSystem::capabilities() const
{
  Capabilities capabilities;
  capabilities.read = true;
  capabilities.write = true;
  capabilities.create_folder = true;
  capabilities.delete_entry = true;
  capabilities.rename = true;
  capabilities.read_stream = true;
  return capabilities;
}

Result<bool> LocalFileSystem::create_folder(const Entry &entry, bool recursive)
{
  if (entry.type() != Type::LOCAL) {
    return Result<bool>::from_error("Entry does not belong to the local file system");
  }

  const std::string path(entry.path());
  Result<Stats> stats_result = local_get_stats(path);
  if (!stats_result.success) {
    return Result<bool>::from_error(stats_result.error_message.c_str());
  }
  const Stats &stats = *stats_result.value;
  if (stats.exists) {
    if (stats.is_folder && recursive) {
      /* `mkdir -p` semantics: an existing folder is not an error. */
      return Result<bool>::from_value(true);
    }
    return Result<bool>::from_error(
        ErrorCode::AlreadyExists,
        stats.is_folder ? "The folder already exists" :
                          "A file with the same name already exists");
  }

  if (!recursive) {
    std::optional<Entry> parent = entry.parent();
    if (!parent.has_value()) {
      return Result<bool>::from_error("Cannot create a file-system root");
    }
    if (!BLI_is_dir(parent->path().data())) {
      return Result<bool>::from_error("Parent directory does not exist");
    }
  }

  errno = 0;
  if (!BLI_dir_create_recursive(path.c_str())) {
    return Result<bool>::from_error(
        error_message_from_errno("Unable to create directory").c_str());
  }
  return Result<bool>::from_value(true);
}

Result<bool> LocalFileSystem::delete_entry(const Entry &entry, bool recursive)
{
  if (entry.type() != Type::LOCAL) {
    return Result<bool>::from_error("Entry does not belong to the local file system");
  }

  const std::string path(entry.path());
  Result<Stats> stats_result = local_get_stats(path);
  if (!stats_result.success) {
    return Result<bool>::from_error(stats_result.error_message.c_str());
  }
  const Stats &stats = *stats_result.value;
  if (!stats.exists) {
    return Result<bool>::from_error("Path does not exist");
  }
  if (stats.is_root) {
    return Result<bool>::from_error("Refusing to delete a file-system root");
  }

  const bool is_folder = stats.is_folder;
  /* Note: `BLI_delete` does not accept `recursive` for files. */
  const bool do_recursive = recursive && is_folder;

  errno = 0;
  if (BLI_delete(path.c_str(), is_folder, do_recursive) != 0) {
    return Result<bool>::from_error(error_message_from_errno("Unable to delete").c_str());
  }
  return Result<bool>::from_value(true);
}

Result<bool> LocalFileSystem::rename(const Entry &entry, const Entry &new_location)
{
  if (entry.type() != Type::LOCAL || new_location.type() != Type::LOCAL) {
    return Result<bool>::from_error("Entry does not belong to the local file system");
  }

  const std::string src(entry.path());
  const std::string dst(new_location.path());
  if (BLI_path_cmp(src.c_str(), dst.c_str()) == 0) {
    return Result<bool>::from_value(true);
  }
  if (path_is_root(src) || path_is_root(dst)) {
    return Result<bool>::from_error("Cannot move a file-system root");
  }

  Result<Stats> src_stats = local_get_stats(src);
  if (!src_stats.success) {
    return Result<bool>::from_error(src_stats.error_message.c_str());
  }
  if (!src_stats.value->exists) {
    return Result<bool>::from_error("Source path does not exist");
  }

  Result<Stats> dst_stats = local_get_stats(dst);
  if (!dst_stats.success) {
    return Result<bool>::from_error(dst_stats.error_message.c_str());
  }
  if (dst_stats.value->exists) {
    return Result<bool>::from_error("Target path already exists");
  }

  std::optional<Entry> dst_parent = new_location.parent();
  if (!dst_parent.has_value() || !BLI_is_dir(dst_parent->path().data())) {
    return Result<bool>::from_error("Target directory does not exist");
  }

  errno = 0;
  if (BLI_rename(src.c_str(), dst.c_str()) != 0) {
    return Result<bool>::from_error(error_message_from_errno("Unable to move or rename").c_str());
  }
  return Result<bool>::from_value(true);
}

Result<Vector<Entry>> LocalFileSystem::list_directory(const Entry &entry,
                                                     OperationContext *ctx) const
{
  if (entry.type() != Type::LOCAL) {
    return Result<Vector<Entry>>::from_error(ErrorCode::InvalidPath,
                                             "Entry does not belong to the local file system");
  }

  const std::string root(entry.path());
  if (!BLI_is_dir(root.c_str())) {
    return Result<Vector<Entry>>::from_error(ErrorCode::NotADirectory, "Not a directory");
  }

  direntry *files = nullptr;
  const uint files_num = BLI_filelist_dir_contents(root.c_str(), &files);

  Vector<Entry> entries;
  entries.reserve(int64_t(files_num));
  for (uint i = 0; i < files_num; i++) {
    if (ctx != nullptr && ctx->is_cancelled()) {
      BLI_filelist_free(files, files_num);
      return Result<Vector<Entry>>::from_error(ErrorCode::Cancelled, "Operation cancelled");
    }
    if (ctx != nullptr && files_num > 0) {
      ctx->report_progress(float(i) / float(files_num));
    }

    const direntry &file = files[i];
    if (FILENAME_IS_CURRPAR(file.relname)) {
      continue;
    }
    std::optional<Entry> child = entry.join(file.relname);
    if (!child.has_value()) {
      continue;
    }
    /* Avoid a second stat for every listed item. */
    child->stats_ = stats_from_direntry(file);
    entries.append(std::move(*child));
  }

  BLI_filelist_free(files, files_num);
  if (ctx != nullptr) {
    ctx->report_progress(1.0f);
  }
  return Result<Vector<Entry>>::from_value(std::move(entries));
}

Result<Stats> LocalFileSystem::get_stats(const Entry &entry) const
{
  if (entry.type() != Type::LOCAL) {
    return Result<Stats>::from_error(ErrorCode::InvalidPath,
                                     "Entry does not belong to the local file system");
  }
  return local_get_stats(std::string(entry.path()));
}

Result<std::unique_ptr<FileReader>> LocalFileSystem::open_read(const Entry &entry,
                                                               OperationContext *ctx) const
{
  if (entry.type() != Type::LOCAL) {
    return Result<std::unique_ptr<FileReader>>::from_error(
        ErrorCode::InvalidPath, "Entry does not belong to the local file system");
  }
  if (ctx != nullptr && ctx->is_cancelled()) {
    return Result<std::unique_ptr<FileReader>>::from_error(ErrorCode::Cancelled,
                                                           "Operation cancelled");
  }

  const std::string path(entry.path());
  CLOG_DEBUG(VFS_LOG, "Opening local file '%s'", path.c_str());
  Result<Stats> stats = local_get_stats(path);
  if (!stats.success) {
    CLOG_WARN(VFS_LOG,
              "Failed to open '%s': %s",
              path.c_str(),
              stats.error_message.c_str());
    return Result<std::unique_ptr<FileReader>>::from_error(stats.code,
                                                           stats.error_message.c_str());
  }
  if (!stats.value->exists) {
    CLOG_WARN(VFS_LOG, "Failed to open '%s': file does not exist", path.c_str());
    return Result<std::unique_ptr<FileReader>>::from_error(ErrorCode::NotFound,
                                                           "File does not exist");
  }
  if (stats.value->is_folder) {
    CLOG_WARN(VFS_LOG, "Failed to open '%s': path is a directory", path.c_str());
    return Result<std::unique_ptr<FileReader>>::from_error(ErrorCode::InvalidPath,
                                                           "Path is a directory");
  }

  FILE *file = BLI_fopen(path.c_str(), "rb");
  if (file == nullptr) {
    const std::string error = error_message_from_errno("Unable to open file");
    CLOG_WARN(VFS_LOG, "Failed to open '%s': %s", path.c_str(), error.c_str());
    return Result<std::unique_ptr<FileReader>>::from_error(ErrorCode::IOError, error.c_str());
  }

  return Result<std::unique_ptr<FileReader>>::from_value(
      std::make_unique<LocalFileReader>(file, stats.value->size));
}

Result<bool> LocalFileSystem::download_to_local(const Entry &entry,
                                                StringRef local_path,
                                                OperationContext *ctx) const
{
  const std::string src_path(entry.path());
  const std::string dst_path(local_path);
  CLOG_INFO(VFS_LOG, "Copying '%s' to local file '%s'", src_path.c_str(), dst_path.c_str());
  Result<std::unique_ptr<FileReader>> reader_result = open_read(entry, ctx);
  if (!reader_result.success) {
    return Result<bool>::from_error(reader_result.code, reader_result.error_message.c_str());
  }

  const std::string dst(local_path);
  FILE *out = BLI_fopen(dst.c_str(), "wb");
  if (out == nullptr) {
    return Result<bool>::from_error(
        ErrorCode::IOError, error_message_from_errno("Unable to create file").c_str());
  }

  std::unique_ptr<FileReader> reader = std::move(*reader_result.value);
  char buffer[64 * 1024];
  while (true) {
    if (ctx != nullptr && ctx->is_cancelled()) {
      fclose(out);
      BLI_delete(dst.c_str(), false, false);
      return Result<bool>::from_error(ErrorCode::Cancelled, "Operation cancelled");
    }
    const int64_t read_num = reader->read(MutableSpan<char>(buffer, int64_t(sizeof(buffer))));
    if (read_num < 0) {
      fclose(out);
      BLI_delete(dst.c_str(), false, false);
      return Result<bool>::from_error(ErrorCode::IOError, "Unable to read file");
    }
    if (read_num == 0) {
      break;
    }
    if (fwrite(buffer, 1, size_t(read_num), out) != size_t(read_num)) {
      fclose(out);
      BLI_delete(dst.c_str(), false, false);
      return Result<bool>::from_error(ErrorCode::IOError, "Unable to write file");
    }
    const int64_t size = reader->size();
    if (size > 0 && ctx != nullptr) {
      ctx->report_progress(std::min(1.0f, float(ftell(out)) / float(size)));
    }
  }

  fclose(out);
  return Result<bool>::from_value(true);
}
}  // namespace blender::vfs
