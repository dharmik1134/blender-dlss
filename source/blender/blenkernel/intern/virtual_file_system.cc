/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BKE_virtual_file_system.hh"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "BLI_assert.hh"
#include "BLI_fileops.hh"
#include "BLI_path_utils.hh"
#include "BLI_string.hh"

#include "virtual_file_system_intern.hh"

namespace blender::vfs {

CLG_LOGREF_DECLARE_GLOBAL(VFS_LOG, "vfs");

static std::unique_ptr<LocalFileSystem> local_file_system_;
static std::unique_ptr<WebDavFileSystem> webdav_http_file_system_;
static std::unique_ptr<WebDavFileSystem> webdav_https_file_system_;

namespace {

int hex_digit_value(const char c)
{
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

bool url_char_is_unreserved(const unsigned char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
         c == '.' || c == '_' || c == '~';
}

}  // namespace

std::string url_percent_decode(StringRef encoded)
{
  std::string result;
  result.reserve(encoded.size());
  for (int64_t i = 0; i < encoded.size(); i++) {
    if (encoded[i] == '%' && i + 2 < encoded.size()) {
      const int hi = hex_digit_value(encoded[i + 1]);
      const int lo = hex_digit_value(encoded[i + 2]);
      if (hi != -1 && lo != -1) {
        result.push_back(char((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    result.push_back(encoded[i]);
  }
  return result;
}

std::string url_percent_encode(StringRef decoded)
{
  static const char hex[] = "0123456789ABCDEF";
  std::string result;
  result.reserve(decoded.size());
  for (const char ch : decoded) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (url_char_is_unreserved(c) || c == '/' || c == ':') {
      result.push_back(char(c));
    }
    else {
      result.push_back('%');
      result.push_back(hex[c >> 4]);
      result.push_back(hex[c & 0x0F]);
    }
  }
  return result;
}

namespace {

/**
 * Make \a path a canonical absolute local file-system path.
 *
 * Uses a dynamically sized buffer since entries are not limited to #FILE_MAX.
 */
void canonicalize_local_path(std::string &path)
{
  if (path.empty()) {
    return;
  }
  const size_t buffer_size = std::max(path.size() + 1, size_t(PATH_MAX));
  std::vector<char> buffer(buffer_size, '\0');
  memcpy(buffer.data(), path.data(), path.size());
  BLI_path_canonicalize_native(MutableCStr(buffer.data(), int64_t(buffer.size())));
  path = buffer.data();
}

}  // namespace

/* Entry */

Entry::Entry(Type file_system_type, StringRef end_point, StringRef path)
    : file_system_(&FileSystem::get(file_system_type)), end_point_(end_point), file_path_(path)
{
  this->normalize();
}

Result<Entry> Entry::from_path(Type file_system_type, StringRef end_point, StringRef path)
{
  if (path.is_empty()) {
    return Result<Entry>::from_error("Path is empty");
  }
  return Result<Entry>::from_value(Entry(file_system_type, end_point, path));
}

Result<Entry> Entry::from_url(StringRef url)
{
  if (url.is_empty()) {
    CLOG_WARN(VFS_LOG, "Cannot create an entry from an empty URL");
    return Result<Entry>::from_error("URL is empty");
  }

  Type type = Type::LOCAL;
  std::string end_point;
  std::string path;

  if (url.startswith("http://") || url.startswith("https://")) {
    const bool is_secure = url.startswith("https://");
    type = is_secure ? Type::WEBDAV_HTTPS : Type::WEBDAV_HTTP;
    const StringRef rest = url.drop_prefix(is_secure ? 8 : 7);
    const int64_t slash = rest.find('/');
    if (slash == -1) {
      end_point = rest;
      path = "/";
    }
    else {
      end_point = rest.substr(0, slash);
      path = rest.substr(slash);
    }
  }
  else if (url.startswith("file://")) {
    path = url.drop_prefix(7);
  }
  else if (url.startswith("file:")) {
    path = url.drop_prefix(5);
  }
  else {
    path = url;
  }

  path = url_percent_decode(path);

#if defined(WIN32)
  if (type == Type::LOCAL) {
    if (path.size() > 3 && path[0] == '/' && BLI_path_is_win32_drive(path.c_str() + 1)) {
      /* `file:///C:/path` -> `C:/path`. */
      path.erase(0, 1);
    }
    else if (!path.empty() && path[0] != '/' && !BLI_path_is_win32_drive(path.c_str())) {
      /* `file://server/share` -> `\\server\share`. */
      path = "//" + path;
    }
  }
#endif

  if (path.empty()) {
    CLOG_WARN(VFS_LOG, "URL does not contain a path");
    return Result<Entry>::from_error("URL does not contain a path");
  }
  CLOG_DEBUG(VFS_LOG, "Created entry from URL (type=%d, path='%s')", int(type), path.c_str());
  return Result<Entry>::from_value(Entry(type, end_point, path));
}

Type Entry::type() const
{
  return file_system_->type();
}

void Entry::normalize()
{
  if (file_system_->type() == Type::LOCAL) {
    canonicalize_local_path(file_path_);
    return;
  }

  /* WebDAV paths use forward slashes and are always absolute. */
  std::string normalized;
  normalized.reserve(file_path_.size() + 1);
  for (const char c : file_path_) {
    if (c == '/' && !normalized.empty() && normalized.back() == '/') {
      continue;
    }
    normalized.push_back(c);
  }
  if (normalized.empty() || normalized.front() != '/') {
    normalized.insert(normalized.begin(), '/');
  }

  /* Resolve `.` and `..` segments. `..` stops at the file system root. */
  std::string resolved = "/";
  size_t pos = 0;
  while (pos < normalized.size()) {
    size_t next = normalized.find('/', pos);
    if (next == std::string::npos) {
      next = normalized.size();
    }
    const StringRef segment(normalized.data() + pos, int64_t(next - pos));
    if (!segment.is_empty() && segment != ".") {
      if (segment == "..") {
        if (resolved.size() > 1) {
          const size_t slash = resolved.rfind('/', resolved.size() - 2);
          resolved.resize(slash == std::string::npos ? 1 : slash);
        }
      }
      else {
        if (resolved.size() > 1) {
          resolved.push_back('/');
        }
        resolved.append(segment.data(), segment.size());
      }
    }
    pos = next + 1;
  }
  file_path_ = std::move(resolved);
}

std::optional<Entry> Entry::parent() const
{
  if (file_system_->type() != Type::LOCAL) {
    if (file_path_.empty() || file_path_ == "/") {
      return std::nullopt;
    }
    std::string parent = file_path_;
    while (parent.size() > 1 && parent.back() == '/') {
      parent.pop_back();
    }
    const size_t slash = parent.rfind('/');
    if (slash == std::string::npos) {
      return std::nullopt;
    }
    parent.resize(slash == 0 ? 1 : slash);
    return Entry(file_system_->type(), end_point_, parent);
  }

  if (path_is_root(file_path_)) {
    return std::nullopt;
  }

  std::vector<char> src(file_path_.size() + 1, '\0');
  memcpy(src.data(), file_path_.data(), file_path_.size());
  const size_t buffer_size = std::max(file_path_.size() + 2, size_t(PATH_MAX));
  std::vector<char> dir(buffer_size, '\0');
  BLI_path_split_dir_part(src.data(), MutableCStr(dir.data(), int64_t(dir.size())));
  if (dir[0] == '\0') {
    return std::nullopt;
  }
  return Entry(file_system_->type(), end_point_, StringRef(dir.data()));
}

std::optional<Entry> Entry::join(StringRef child_name) const
{
  if (child_name.is_empty() || child_name == "." || child_name == "..") {
    return std::nullopt;
  }
  if (child_name.find('/') != -1 || child_name.find('\\') != -1) {
    return std::nullopt;
  }

  if (file_system_->type() != Type::LOCAL) {
    std::string path = file_path_;
    if (path.empty() || path.back() != '/') {
      path += '/';
    }
    path += child_name;
    return Entry(file_system_->type(), end_point_, path);
  }

  const std::string child(child_name);
  const size_t buffer_size = std::max(file_path_.size() + child.size() + 2, size_t(PATH_MAX));
  std::vector<char> buffer(buffer_size, '\0');
  BLI_path_join(
      MutableCStr(buffer.data(), int64_t(buffer.size())), file_path_.c_str(), child.c_str());
  return Entry(file_system_->type(), end_point_, StringRef(buffer.data()));
}

Result<Entry> Entry::join_relative(StringRef relative_path) const
{
  if (relative_path.is_empty()) {
    return Result<Entry>::from_error(ErrorCode::InvalidPath, "Path is empty");
  }
  if (relative_path[0] == '/' || relative_path[0] == '\\') {
    return Result<Entry>::from_error(ErrorCode::InvalidPath,
                                     "Only relative paths can be joined");
  }

  Entry result = *this;
  int64_t start = 0;
  while (start <= relative_path.size()) {
    int64_t end = start;
    while (end < relative_path.size() && relative_path[end] != '/' && relative_path[end] != '\\') {
      end++;
    }

    const StringRef component = relative_path.substr(start, end - start);
    if (!component.is_empty() && component != ".") {
      if (component == "..") {
        return Result<Entry>::from_error(ErrorCode::InvalidPath,
                                         "Parent path components are not allowed");
      }
      std::optional<Entry> child = result.join(component);
      if (!child.has_value()) {
        return Result<Entry>::from_error(ErrorCode::InvalidPath, "Invalid path component");
      }
      result = std::move(*child);
    }

    if (end >= relative_path.size()) {
      break;
    }
    start = end + 1;
  }
  return Result<Entry>::from_value(std::move(result));
}

Result<std::string> Entry::relative_to(const Entry &base) const
{
  if (type() != base.type() || end_point_ != base.end_point_) {
    return Result<std::string>::from_error(ErrorCode::InvalidPath,
                                           "Entries belong to different file systems");
  }

  std::string this_path = file_path_;
  std::string base_path = base.file_path_;
  BLI_path_slash_forward_from_native(this_path.data());
  BLI_path_slash_forward_from_native(base_path.data());

  while (this_path.size() > 1 && this_path.back() == '/') {
    this_path.pop_back();
  }
  while (base_path.size() > 1 && base_path.back() == '/') {
    base_path.pop_back();
  }

  if (base_path.size() > this_path.size()) {
    return Result<std::string>::from_error(ErrorCode::InvalidPath,
                                           "Base path is not a parent of this path");
  }

  bool prefix_matches;
#ifdef WIN32
  if (type() == Type::LOCAL) {
    prefix_matches = BLI_strncasecmp(this_path.c_str(), base_path.c_str(), base_path.size()) == 0;
  }
  else
#endif
  {
    prefix_matches = this_path.compare(0, base_path.size(), base_path) == 0;
  }
  if (!prefix_matches) {
    return Result<std::string>::from_error(ErrorCode::InvalidPath,
                                           "Base path is not a parent of this path");
  }

  if (this_path.size() == base_path.size()) {
    return Result<std::string>::from_value({});
  }

  size_t offset = base_path.size();
  /* `path_is_root()` only knows native local roots; a virtual file system root is always `/`. */
  const bool base_is_root = (type() == Type::LOCAL) ? path_is_root(base_path) : (base_path == "/");
  if (base_is_root) {
    if (offset < this_path.size() && this_path[offset] == '/') {
      offset++;
    }
  }
  else {
    if (this_path[offset] != '/') {
      return Result<std::string>::from_error(ErrorCode::InvalidPath,
                                             "Base path is not a parent of this path");
    }
    offset++;
  }

  return Result<std::string>::from_value(this_path.substr(offset));
}

std::string Entry::to_string() const
{
  if (file_system_->type() == Type::LOCAL) {
    std::string path = file_path_;
    BLI_path_slash_forward_from_native(path.data());
    const std::string encoded = url_percent_encode(path);
    if (encoded.size() >= 2 && encoded[0] == '/' && encoded[1] == '/') {
      /* UNC path (`\\server\share`): `file://server/share`. */
      return "file:" + encoded;
    }
    if (!encoded.empty() && encoded[0] == '/') {
      return "file://" + encoded;
    }
    /* Windows drive path, e.g. `C:/path`: `file:///C:/path`. */
    return "file:///" + encoded;
  }

  const char *scheme = file_system_->type() == Type::WEBDAV_HTTP ? "http" : "https";
  const std::string path = file_path_.empty() ? "/" : file_path_;
  return std::string(scheme) + "://" + end_point_ + url_percent_encode(path);
}

Result<Stats> Entry::get_stats()
{
  if (stats_.has_value()) {
    return Result<Stats>::from_value(*stats_);
  }
  CLOG_TRACE(VFS_LOG, "Reading stats for '%s'", file_path_.c_str());
  Result<Stats> result = file_system_->get_stats(*this);
  if (result.success && result.value.has_value()) {
    stats_ = result.value;
  }
  else if (!result.success) {
    CLOG_DEBUG(VFS_LOG,
               "Failed to read stats for '%s': %s",
               file_path_.c_str(),
               result.error_message.c_str());
  }
  return result;
}

Result<bool> Entry::create_directory(bool recursive)
{
  CLOG_INFO(VFS_LOG,
            "Creating directory '%s' (recursive=%s)",
            file_path_.c_str(),
            recursive ? "true" : "false");
  Result<bool> result = file_system_->create_folder(*this, recursive);
  if (!result.success) {
    CLOG_WARN(VFS_LOG,
              "Failed to create directory '%s': %s",
              file_path_.c_str(),
              result.error_message.c_str());
  }
  /* The entry changed, cached stats are no longer valid. */
  if (result.success) {
    stats_.reset();
  }
  return result;
}

Result<bool> Entry::delete_entry(bool recursive)
{
  CLOG_INFO(VFS_LOG,
            "Deleting '%s' (recursive=%s)",
            file_path_.c_str(),
            recursive ? "true" : "false");
  Result<bool> result = file_system_->delete_entry(*this, recursive);
  if (!result.success) {
    CLOG_WARN(VFS_LOG,
              "Failed to delete '%s': %s",
              file_path_.c_str(),
              result.error_message.c_str());
  }
  if (result.success) {
    stats_.reset();
  }
  return result;
}

Result<bool> Entry::move(const Entry &new_location)
{
  CLOG_INFO(VFS_LOG,
            "Moving '%s' to '%s'",
            file_path_.c_str(),
            new_location.file_path_.c_str());
  Result<bool> result = file_system_->rename(*this, new_location);
  if (!result.success) {
    CLOG_WARN(VFS_LOG,
              "Failed to move '%s' to '%s': %s",
              file_path_.c_str(),
              new_location.file_path_.c_str(),
              result.error_message.c_str());
  }
  if (result.success) {
    stats_.reset();
  }
  return result;
}

/* FileSystem */

void FileSystem::init()
{
  CLOG_INFO(VFS_LOG, "Initializing virtual file systems");
  local_file_system_ = std::make_unique<LocalFileSystem>();
  webdav_http_file_system_ = std::make_unique<WebDavFileSystem>(/* is_secure */ false);
  webdav_https_file_system_ = std::make_unique<WebDavFileSystem>(/* is_secure */ true);
}

void FileSystem::exit()
{
  CLOG_INFO(VFS_LOG, "Releasing virtual file systems");
  local_file_system_.reset();
  webdav_http_file_system_.reset();
  webdav_https_file_system_.reset();
}

FileSystem &FileSystem::get(Type type)
{
  switch (type) {
    case Type::LOCAL: {
      BLI_assert(local_file_system_ != nullptr);
      return *local_file_system_;
    }
    case Type::WEBDAV_HTTP: {
      BLI_assert(webdav_http_file_system_ != nullptr);
      return *webdav_http_file_system_;
    }
    case Type::WEBDAV_HTTPS: {
      BLI_assert(webdav_https_file_system_ != nullptr);
      return *webdav_https_file_system_;
    }
  }
  BLI_assert_unreachable();
  return *local_file_system_;
}

Result<Vector<Entry>> list_directory(const Entry &entry, OperationContext *ctx)
{
  const std::string path(entry.path());
  CLOG_INFO(VFS_LOG, "Listing directory '%s'", path.c_str());
  Result<Vector<Entry>> result = FileSystem::get(entry.type()).list_directory(entry, ctx);
  if (result.success) {
    CLOG_DEBUG(VFS_LOG,
               "Listed %zu entries in '%s'",
               size_t(result.value->size()),
               path.c_str());
  }
  else if (result.code != ErrorCode::Cancelled) {
    CLOG_WARN(VFS_LOG,
              "Failed to list directory '%s': %s",
              path.c_str(),
              result.error_message.c_str());
  }
  return result;
}

Result<Entry> entry_from_user_path(StringRef path)
{
  if (path.is_empty()) {
    CLOG_WARN(VFS_LOG, "Cannot create an entry from an empty path");
    return Result<Entry>::from_error(ErrorCode::InvalidPath, "Path is empty");
  }

  if (path.startswith("http://") || path.startswith("https://") || path.startswith("file:")) {
    CLOG_DEBUG(VFS_LOG, "User path is a URL: '%.*s'", int(path.size()), path.data());
    return Entry::from_url(path);
  }

  const std::string path_str(path);
  if (!BLI_path_is_abs_from_cwd(path_str.c_str())) {
    CLOG_WARN(VFS_LOG, "Rejecting relative path '%.*s'", int(path.size()), path.data());
    return Result<Entry>::from_error(ErrorCode::InvalidPath, "Path must be absolute");
  }
  CLOG_TRACE(VFS_LOG, "User path is a native path: '%.*s'", int(path.size()), path.data());
  return Entry::from_path(Type::LOCAL, "", path);
}

std::string path_to_ui_string(const Entry &entry)
{
  if (entry.type() == Type::LOCAL) {
    return std::string(entry.path());
  }
  return entry.to_string();
}

Result<std::unique_ptr<FileReader>> FileSystem::open_read(const Entry & /*entry*/,
                                                          OperationContext * /*ctx*/) const
{
  return Result<std::unique_ptr<FileReader>>::from_error(ErrorCode::Unsupported,
                                                         "Reading is not supported");
}

Result<bool> FileSystem::download_to_local(const Entry & /*entry*/,
                                           StringRef /*local_path*/,
                                           OperationContext * /*ctx*/) const
{
  return Result<bool>::from_error(ErrorCode::Unsupported,
                                  "Downloading is not supported");
}

bool path_is_root(StringRef path)
{
  if (path.is_empty()) {
    return false;
  }
#if defined(WIN32)
  if (BLI_path_is_win32_drive_with_slash(path.data())) {
    return path.size() == 3;
  }
  if (BLI_path_is_unc(path.data())) {
    int offset = 0;
    int length = 0;
    return !BLI_path_name_at_index(path.data(), 2, &offset, &length);
  }
  return false;
#else
  return path.size() == 1 && path[0] == '/';
#endif
}
}  // namespace blender::vfs
