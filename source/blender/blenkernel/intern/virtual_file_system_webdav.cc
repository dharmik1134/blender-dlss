/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_virtual_file_system.hh"

#include "virtual_file_system_intern.hh"

#ifdef WITH_VFS_WEBDAV
#  include <algorithm>
#  include <atomic>
#  include <chrono>
#  include <condition_variable>
#  include <cstdint>
#  include <cstdio>
#  include <functional>
#  include <initializer_list>
#  include <memory>
#  include <mutex>
#  include <string>
#  include <utility>

#  include "BKE_appdir.hh"

#  include "BLI_fileops.hh"
#  include "BLI_path_utils.hh"

#  include "DNA_userdef_types.h"

#  include "virtual_file_system_webdav.hh"
#endif

namespace blender::vfs {

/**
 * State shared by both schemes.
 *
 * The client is created on first use, because creating it also starts the network task pool.
 * It is never recreated or destroyed while a request may be running: #FileSystem::exit() is
 * only called after the read jobs have finished.
 */
struct WebDavFileSystem::Impl {
#ifdef WITH_VFS_WEBDAV
  mutable std::mutex mutex;
  mutable std::unique_ptr<net::WebDAVClient> client;

  /** Get the lazily created client. Thread-safe. */
  net::WebDAVClient &get_client() const;
#endif
};

#ifdef WITH_VFS_WEBDAV

CLG_LOGREF_DECLARE_GLOBAL(VFS_WEBDAV_LOG, "vfs.webdav");

/* -------------------------------------------------------------------- */
/** \name URL and href helpers
 * \{ */

std::string webdav_url(const Entry &entry, bool trailing_slash)
{
  std::string url = entry.to_string();
  if (trailing_slash && (url.empty() || url.back() != '/')) {
    url.push_back('/');
  }
  return url;
}

Result<Entry> entry_from_href(StringRef href, const Entry &base)
{
  href = href.trim();
  if (href.is_empty()) {
    return Result<Entry>::from_error(ErrorCode::InvalidPath, "Empty resource href");
  }

  if (href.startswith("http://") || href.startswith("https://")) {
    Result<Entry> result = Entry::from_url(href);
    if (!result.success) {
      return result;
    }
    const Entry &entry = *result.value;
    if (entry.type() != base.type() || entry.end_point() != base.end_point()) {
      return Result<Entry>::from_error(ErrorCode::InvalidPath,
                                       "Resource belongs to a different server");
    }
    return result;
  }

  if (href[0] == '/') {
    return Entry::from_path(base.type(), base.end_point(), url_percent_decode(href));
  }

  /* RFC 4918 requires absolute hrefs. A relative href cannot be resolved reliably. */
  return Result<Entry>::from_error(ErrorCode::InvalidPath,
                                   "Resource href is not an absolute path");
}

std::string redact_url(StringRef url)
{
  std::string result(url);
  const size_t fragment = result.find('#');
  if (fragment != std::string::npos) {
    result.resize(fragment);
  }
  const size_t query = result.find('?');
  if (query != std::string::npos) {
    result.resize(query);
  }

  /* Drop `user:password@` from `scheme://user:password@host/path`. */
  const size_t scheme_end = result.find("://");
  if (scheme_end != std::string::npos) {
    const size_t authority_start = scheme_end + 3;
    const size_t authority_end = result.find('/', authority_start);
    const size_t at = result.find('@', authority_start);
    if (at != std::string::npos && (authority_end == std::string::npos || at < authority_end)) {
      result.erase(authority_start, at - authority_start + 1);
    }
  }

  return result;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Stats helpers
 * \{ */

/** Last component of a virtual path, without a trailing separator. */
static std::string path_basename(StringRef path)
{
  std::string value(path);
  while (value.size() > 1 && value.back() == '/') {
    value.pop_back();
  }
  const size_t slash = value.rfind('/');
  return (slash == std::string::npos) ? value : value.substr(slash + 1);
}

static Stats stats_from_resource(const Entry &entry, const net::WebDAVResource &resource)
{
  Stats stats;
  stats.name = path_basename(entry.path());
  if (stats.name.empty()) {
    /* A filesystem root has no basename; the display name is the best fallback. */
    stats.name = resource.display_name;
  }
  stats.is_folder = resource.is_collection;
  /* `path_is_root()` is Windows-path aware; virtual roots are always `/`. */
  stats.is_root = entry.path() == "/";
  stats.exists = true;
  stats.size = std::max<int64_t>(resource.content_length, 0);
  stats.last_modification_time = resource.last_modified_time;
  return stats;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Write helpers
 * \{ */

static bool status_is_accepted(long status_code, std::initializer_list<long> accepted)
{
  for (const long accepted_status : accepted) {
    if (status_code == accepted_status) {
      return true;
    }
  }
  return false;
}

static Result<bool> write_error(const char *operation, const std::string &url, long status_code)
{
  std::string message;
  ErrorCode code = error_from_result(net::Error::None, status_code, &message);
  if (code == ErrorCode::None) {
    code = ErrorCode::IOError;
    message = "Unexpected response from the server";
  }
  CLOG_WARN(VFS_WEBDAV_LOG,
            "%s '%s' failed (status=%ld): %s",
            operation,
            redact_url(url).c_str(),
            status_code,
            message.c_str());
  return Result<bool>::from_error(code, message.c_str());
}

static Result<bool> run_write(net::WebDAVClient &client,
                              const char *operation,
                              const std::string &url,
                              FunctionRef<int(net::WebDAVCallbacks)> start,
                              std::initializer_list<long> accepted)
{
  CLOG_DEBUG(VFS_WEBDAV_LOG, "%s '%s'", operation, redact_url(url).c_str());

  Result<net::WebDAVResult> request = run_request(client, start, nullptr);
  if (!request.success) {
    return Result<bool>::from_error(request.code, request.error_message.c_str());
  }

  const long status_code = request.value->status_code;
  if (status_is_accepted(status_code, accepted)) {
    return Result<bool>::from_value(true);
  }
  return write_error(operation, url, status_code);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Error mapping and request bridge
 * \{ */

ErrorCode error_from_result(net::Error error, long status_code, std::string *r_message)
{
  const auto set_message = [r_message](const char *message) {
    if (r_message != nullptr) {
      *r_message = message;
    }
  };

  switch (error) {
    case net::Error::None:
      break;
    case net::Error::Cancelled:
      set_message("Operation cancelled");
      return ErrorCode::Cancelled;
    case net::Error::InvalidUrl:
      set_message("Invalid URL");
      return ErrorCode::InvalidPath;
    case net::Error::Connection:
      set_message("Could not connect to the server");
      return ErrorCode::Network;
    case net::Error::Tls:
      set_message("TLS certificate error");
      return ErrorCode::Network;
    case net::Error::Transfer:
      set_message("Network transfer failed");
      return ErrorCode::Network;
    case net::Error::Parse:
      set_message("Invalid server response");
      return ErrorCode::IOError;
    case net::Error::Internal:
      set_message("Internal network error");
      return ErrorCode::Network;
  }

  if (status_code == 0) {
    set_message("No response from the server");
    return ErrorCode::Network;
  }
  if (status_code >= 200 && status_code < 300) {
    return ErrorCode::None;
  }
  if (status_code == 401) {
    set_message("Authentication required");
    return ErrorCode::AuthRequired;
  }
  if (status_code == 403 || status_code == 423) {
    set_message("Permission denied");
    return ErrorCode::PermissionDenied;
  }
  if (status_code == 404) {
    set_message("Not found");
    return ErrorCode::NotFound;
  }
  if (status_code == 405 || status_code == 501) {
    set_message("Operation not supported");
    return ErrorCode::Unsupported;
  }
  if (status_code == 409) {
    set_message("The parent folder does not exist");
    return ErrorCode::IOError;
  }
  if (status_code == 412) {
    set_message("Already exists");
    return ErrorCode::AlreadyExists;
  }
  if (status_code == 507) {
    set_message("Insufficient storage");
    return ErrorCode::IOError;
  }
  if (status_code >= 500) {
    set_message("Server error");
    return ErrorCode::Network;
  }

  set_message("Request failed");
  return ErrorCode::IOError;
}

Result<net::WebDAVResult> run_request(net::WebDAVClient &client,
                                      FunctionRef<int(net::WebDAVCallbacks)> start,
                                      OperationContext *ctx)
{
  struct RequestState {
    std::mutex mutex;
    std::condition_variable cv;
    bool completed = false;
    bool cancel_sent = false;
    net::Error error = net::Error::Internal;
    net::WebDAVResult result;
    net::Progress progress;
  };

  /* Keep the state alive through the callback copy, also when the waiter returns early. */
  auto state = std::make_shared<RequestState>();

  net::WebDAVCallbacks callbacks;
  callbacks.on_progress = [state](const net::Progress &progress) {
    std::scoped_lock lock(state->mutex);
    state->progress = progress;
  };
  callbacks.on_complete = [state](net::Error error, net::WebDAVResult &&result) {
    std::scoped_lock lock(state->mutex);
    state->error = error;
    state->result = std::move(result);
    state->completed = true;
    state->cv.notify_all();
  };

  const int request_id = start(std::move(callbacks));
  if (request_id < 0) {
    return Result<net::WebDAVResult>::from_error(ErrorCode::InvalidPath,
                                                 "Could not start the request");
  }

  float last_progress = -1.0f;
  std::unique_lock lock(state->mutex);
  while (!state->completed) {
    if (ctx != nullptr && ctx->is_cancelled() && !state->cancel_sent) {
      state->cancel_sent = true;
      lock.unlock();
      client.cancel(request_id);
      lock.lock();
      continue;
    }
    if (ctx != nullptr && state->progress.total > 0 && state->progress.done >= 0) {
      const float value = std::min(
          1.0f, std::max(0.0f, float(state->progress.done) / float(state->progress.total)));
      if (value != last_progress) {
        last_progress = value;
        lock.unlock();
        ctx->report_progress(value);
        lock.lock();
        continue;
      }
    }
    state->cv.wait_for(lock, std::chrono::milliseconds(50));
  }

  std::string message;
  const ErrorCode error = error_from_result(state->error, state->result.status_code, &message);
  if (error != ErrorCode::None) {
    CLOG_DEBUG(VFS_WEBDAV_LOG,
               "Request failed (network_error=%d, status=%ld): %s",
               int(state->error),
               state->result.status_code,
               message.c_str());
    return Result<net::WebDAVResult>::from_error(error, message.c_str());
  }

  return Result<net::WebDAVResult>::from_value(std::move(state->result));
}

/** \} */

namespace {

/** Reader for a downloaded temporary copy; deletes the copy when destroyed. */
class WebDavFileReader : public FileReader {
  FILE *file_ = nullptr;
  std::string path_;
  int64_t size_ = -1;

 public:
  WebDavFileReader(FILE *file, std::string path, int64_t size)
      : file_(file), path_(std::move(path)), size_(size)
  {
  }

  ~WebDavFileReader() override
  {
    if (file_ != nullptr) {
      fclose(file_);
    }
    if (!path_.empty()) {
      BLI_delete(path_.c_str(), false, false);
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

net::WebDAVClient &WebDavFileSystem::Impl::get_client() const
{
  std::scoped_lock lock(mutex);
  if (!client) {
    auto new_client = std::make_unique<net::WebDAVClient>();
    /* `U` is read-only here; it only matters when the client is created. */
    new_client->set_timeout_seconds(std::max(1, int(U.network_timeout)));
    client = std::move(new_client);
  }
  return *client;
}

#endif /* WITH_VFS_WEBDAV */

WebDavFileSystem::WebDavFileSystem(bool is_secure)
    : is_secure_(is_secure), impl_(std::make_unique<Impl>())
{
}

WebDavFileSystem::~WebDavFileSystem() = default;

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
  capabilities.write = true;
  capabilities.create_folder = true;
  capabilities.delete_entry = true;
  capabilities.rename = true;
  capabilities.read_stream = true;
  return capabilities;
}

Result<bool> WebDavFileSystem::create_folder(const Entry &entry, bool recursive)
{
#ifdef WITH_VFS_WEBDAV
  if (entry.type() != type()) {
    return Result<bool>::from_error(ErrorCode::InvalidPath,
                                    "Entry belongs to a different file system");
  }

  net::WebDAVClient &client = impl_->get_client();

  if (!recursive) {
    Result<Stats> stats = this->get_stats(entry);
    if (stats.success && stats.value.has_value() && stats.value->exists) {
      return Result<bool>::from_error(ErrorCode::AlreadyExists,
                                      stats.value->is_folder ? "The folder already exists" :
                                                              "A file with the same name already exists");
    }
    if (!stats.success && stats.code != ErrorCode::NotFound) {
      return Result<bool>::from_error(stats.code, stats.error_message.c_str());
    }

    const std::string url = webdav_url(entry, /*trailing_slash=*/true);
    return run_write(client,
                     "Creating folder",
                     url,
                     [&client, &url](net::WebDAVCallbacks callbacks) {
                       return client.make_collection(url, std::move(callbacks));
                     },
                     {201, 200, 204});
  }

  /* Collect the missing ancestors, then create them from the top down. */
  Vector<Entry> missing;
  std::optional<Entry> current = entry;
  while (current.has_value()) {
    Result<Stats> stats = this->get_stats(*current);
    if (stats.success && stats.value.has_value() && stats.value->exists) {
      if (!stats.value->is_folder) {
        if (current->path() == entry.path()) {
          return Result<bool>::from_error(ErrorCode::AlreadyExists,
                                          "A file with the same name already exists");
        }
        return Result<bool>::from_error(ErrorCode::NotADirectory, "A parent path is not a folder");
      }
      break;
    }
    if (!stats.success && stats.code != ErrorCode::NotFound) {
      return Result<bool>::from_error(stats.code, stats.error_message.c_str());
    }
    missing.append(*current);
    current = current->parent();
  }

  for (int64_t i = int64_t(missing.size()) - 1; i >= 0; i--) {
    const std::string url = webdav_url(missing[i], /*trailing_slash=*/true);
    Result<bool> result = run_write(client,
                                    "Creating folder",
                                    url,
                                    [&client, &url](net::WebDAVCallbacks callbacks) {
                                      return client.make_collection(url, std::move(callbacks));
                                    },
                                    {201, 200, 204});
    if (!result.success) {
      return result;
    }
  }

  return Result<bool>::from_value(true);
#else
  static_cast<void>(entry);
  static_cast<void>(recursive);
  CLOG_WARN(VFS_LOG, "WebDAV create folder is not available in this build");
  return Result<bool>::from_error(ErrorCode::Unsupported, "WebDAV is not available in this build");
#endif
}

Result<bool> WebDavFileSystem::delete_entry(const Entry &entry, bool recursive)
{
#ifdef WITH_VFS_WEBDAV
  if (entry.type() != type()) {
    return Result<bool>::from_error(ErrorCode::InvalidPath,
                                    "Entry belongs to a different file system");
  }

  net::WebDAVClient &client = impl_->get_client();
  Result<Stats> stats = this->get_stats(entry);
  if (!stats.success) {
    if (stats.code == ErrorCode::NotFound) {
      return Result<bool>::from_error(ErrorCode::NotFound, "Entry does not exist");
    }
    return Result<bool>::from_error(stats.code, stats.error_message.c_str());
  }
  if (!stats.value.has_value() || !stats.value->exists) {
    return Result<bool>::from_error(ErrorCode::NotFound, "Entry does not exist");
  }
  /* A collection URL must end in `/` (nginx's DAV module returns `409` otherwise). */
  const std::string url = webdav_url(entry, /*trailing_slash=*/stats.value->is_folder);
  return run_write(client,
                   "Deleting",
                   url,
                   [&client, &url, recursive](net::WebDAVCallbacks callbacks) {
                     return recursive ? client.delete_recursive(url, std::move(callbacks)) :
                                        client.remove(url, std::move(callbacks));
                   },
                   {200, 204, 207});
#else
  static_cast<void>(entry);
  static_cast<void>(recursive);
  CLOG_WARN(VFS_LOG, "WebDAV delete is not available in this build");
  return Result<bool>::from_error(ErrorCode::Unsupported, "WebDAV is not available in this build");
#endif
}

Result<bool> WebDavFileSystem::rename(const Entry &entry, const Entry &new_location)
{
#ifdef WITH_VFS_WEBDAV
  if (entry.type() != type()) {
    return Result<bool>::from_error(ErrorCode::InvalidPath,
                                    "Entry belongs to a different file system");
  }
  if (entry.type() != new_location.type() || entry.end_point() != new_location.end_point()) {
    return Result<bool>::from_error(ErrorCode::InvalidPath,
                                    "Cannot move between different file systems");
  }

  net::WebDAVClient &client = impl_->get_client();
  Result<Stats> stats = this->get_stats(entry);
  if (!stats.success) {
    if (stats.code == ErrorCode::NotFound) {
      return Result<bool>::from_error(ErrorCode::NotFound, "Entry does not exist");
    }
    return Result<bool>::from_error(stats.code, stats.error_message.c_str());
  }
  if (!stats.value.has_value() || !stats.value->exists) {
    return Result<bool>::from_error(ErrorCode::NotFound, "Entry does not exist");
  }
  /* A collection URL must end in `/` (nginx's DAV module returns `409` otherwise),
   * on both the request URI and the `Destination` header. */
  const bool is_folder = stats.value->is_folder;
  const std::string url = webdav_url(entry, /*trailing_slash=*/is_folder);
  std::string destination = new_location.to_string();
  if (is_folder && (destination.empty() || destination.back() != '/')) {
    destination.push_back('/');
  }
  return run_write(client,
                   "Moving",
                   url,
                   [&client, &url, &destination](net::WebDAVCallbacks callbacks) {
                     return client.move(
                         url, destination, /*overwrite=*/false, std::move(callbacks));
                   },
                   {201, 204});
#else
  static_cast<void>(entry);
  static_cast<void>(new_location);
  CLOG_WARN(VFS_LOG, "WebDAV rename is not available in this build");
  return Result<bool>::from_error(ErrorCode::Unsupported, "WebDAV is not available in this build");
#endif
}

Result<Vector<Entry>> WebDavFileSystem::list_directory(const Entry &entry,
                                                       OperationContext *ctx) const
{
#ifdef WITH_VFS_WEBDAV
  if (entry.type() != type()) {
    return Result<Vector<Entry>>::from_error(ErrorCode::InvalidPath,
                                             "Entry belongs to a different file system");
  }

  net::WebDAVClient &client = impl_->get_client();
  const std::string url = webdav_url(entry, /*trailing_slash=*/true);
  CLOG_DEBUG(VFS_WEBDAV_LOG, "Listing '%s'", redact_url(url).c_str());

  Result<net::WebDAVResult> request = run_request(
      client,
      [&client, &url](net::WebDAVCallbacks callbacks) {
        return client.propfind(url, net::Depth::One, std::move(callbacks));
      },
      ctx);
  if (!request.success) {
    return Result<Vector<Entry>>::from_error(request.code, request.error_message.c_str());
  }

  const net::WebDAVResult &result = *request.value;
  if (result.status_code != 207) {
    std::string message;
    ErrorCode code = error_from_result(net::Error::None, result.status_code, &message);
    if (code == ErrorCode::None) {
      code = ErrorCode::IOError;
      message = "Unexpected response to PROPFIND";
    }
    CLOG_WARN(VFS_WEBDAV_LOG,
              "Listing '%s' failed (status=%ld): %s",
              redact_url(url).c_str(),
              result.status_code,
              message.c_str());
    return Result<Vector<Entry>>::from_error(code, message.c_str());
  }

  Vector<Entry> children;
  children.reserve(result.resources.size());
  for (const net::WebDAVResource &resource : result.resources) {
    if (resource.status_code != 0 && (resource.status_code < 200 || resource.status_code >= 300)) {
      CLOG_DEBUG(VFS_WEBDAV_LOG,
                 "Skipping '%s' (status=%d)",
                 redact_url(resource.href).c_str(),
                 resource.status_code);
      continue;
    }

    Result<Entry> child = entry_from_href(resource.href, entry);
    if (!child.success) {
      CLOG_DEBUG(VFS_WEBDAV_LOG,
                 "Skipping '%s': %s",
                 redact_url(resource.href).c_str(),
                 child.error_message.c_str());
      continue;
    }

    /* A Depth: 1 listing includes the collection itself. */
    if (child.value->path() == entry.path()) {
      continue;
    }

    Result<std::string> relative = child.value->relative_to(entry);
    if (!relative.success) {
      CLOG_DEBUG(VFS_WEBDAV_LOG,
                 "Skipping '%s': not inside the listed folder",
                 redact_url(resource.href).c_str());
      continue;
    }

    child.value->stats_ = stats_from_resource(*child.value, resource);
    children.append(std::move(*child.value));
  }

  CLOG_DEBUG(
      VFS_WEBDAV_LOG, "Listed '%s': %d entries", redact_url(url).c_str(), int(children.size()));
  return Result<Vector<Entry>>::from_value(std::move(children));
#else
  static_cast<void>(entry);
  static_cast<void>(ctx);
  CLOG_WARN(VFS_LOG, "WebDAV directory listing is not available in this build");
  return Result<Vector<Entry>>::from_error(ErrorCode::Unsupported,
                                           "WebDAV is not available in this build");
#endif
}

Result<Stats> WebDavFileSystem::get_stats(const Entry &entry) const
{
#ifdef WITH_VFS_WEBDAV
  if (entry.type() != type()) {
    return Result<Stats>::from_error(ErrorCode::InvalidPath,
                                     "Entry belongs to a different file system");
  }

  net::WebDAVClient &client = impl_->get_client();
  /* Use a trailing slash for collections, so servers do not redirect the request. When the
   * entry has not been listed, only the root is known to be a collection. */
  const bool is_folder = entry.cached_stats().has_value() && entry.cached_stats()->is_folder;
  const std::string url = webdav_url(entry, is_folder || entry.path() == "/");
  CLOG_DEBUG(VFS_WEBDAV_LOG, "Reading stats for '%s'", redact_url(url).c_str());

  Result<net::WebDAVResult> request = run_request(
      client,
      [&client, &url](net::WebDAVCallbacks callbacks) {
        return client.propfind(url, net::Depth::Zero, std::move(callbacks));
      },
      nullptr);
  if (!request.success) {
    return Result<Stats>::from_error(request.code, request.error_message.c_str());
  }

  const net::WebDAVResult &result = *request.value;
  if (result.status_code != 207) {
    std::string message;
    ErrorCode code = error_from_result(net::Error::None, result.status_code, &message);
    if (code == ErrorCode::None) {
      code = ErrorCode::IOError;
      message = "Unexpected response to PROPFIND";
    }
    CLOG_WARN(VFS_WEBDAV_LOG,
              "Reading stats for '%s' failed (status=%ld): %s",
              redact_url(url).c_str(),
              result.status_code,
              message.c_str());
    return Result<Stats>::from_error(code, message.c_str());
  }

  for (const net::WebDAVResource &resource : result.resources) {
    if (resource.status_code != 0 && (resource.status_code < 200 || resource.status_code >= 300)) {
      continue;
    }
    Result<Entry> match = entry_from_href(resource.href, entry);
    if (!match.success) {
      continue;
    }
    if (match.value->path() != entry.path()) {
      continue;
    }
    return Result<Stats>::from_value(stats_from_resource(*match.value, resource));
  }

  return Result<Stats>::from_error(ErrorCode::NotFound, "Resource not found");
#else
  static_cast<void>(entry);
  CLOG_WARN(VFS_LOG, "WebDAV get stats is not available in this build");
  return Result<Stats>::from_error(ErrorCode::Unsupported,
                                   "WebDAV is not available in this build");
#endif
}

Result<std::unique_ptr<FileReader>> WebDavFileSystem::open_read(const Entry &entry,
                                                                OperationContext *ctx) const
{
#ifdef WITH_VFS_WEBDAV
  if (entry.type() != type()) {
    return Result<std::unique_ptr<FileReader>>::from_error(
        ErrorCode::InvalidPath, "Entry belongs to a different file system");
  }

  /* Download to a temporary file: the API has no streaming reader for this backend. */
  char temp_dir[FILE_MAX];
  BLI_path_join(temp_dir, BKE_tempdir_session(), "vfs_open");
  BLI_dir_create_recursive(temp_dir);

  const std::string url = webdav_url(entry, /*trailing_slash=*/false);
  static std::atomic<uint64_t> temp_counter{0};
  const std::string name = std::to_string(std::hash<std::string>{}(url)) + "-" +
                           std::to_string(temp_counter.fetch_add(1)) + ".tmp";
  char temp_path[FILE_MAX];
  BLI_path_join(temp_path, temp_dir, name.c_str());
  BLI_delete(temp_path, false, false);

  Result<bool> download = this->download_to_local(entry, temp_path, ctx);
  if (!download.success) {
    return Result<std::unique_ptr<FileReader>>::from_error(download.code,
                                                           download.error_message.c_str());
  }

  FILE *file = BLI_fopen(temp_path, "rb");
  if (file == nullptr) {
    BLI_delete(temp_path, false, false);
    return Result<std::unique_ptr<FileReader>>::from_error(ErrorCode::IOError,
                                                           "Could not open the downloaded file");
  }

  const size_t file_size = BLI_file_size(temp_path);
  const int64_t size = (file_size == size_t(-1)) ? -1 : int64_t(file_size);
  CLOG_DEBUG(
      VFS_WEBDAV_LOG, "Opened '%s' from temporary file '%s'", redact_url(url).c_str(), temp_path);
  return Result<std::unique_ptr<FileReader>>::from_value(
      std::make_unique<WebDavFileReader>(file, temp_path, size));
#else
  static_cast<void>(entry);
  static_cast<void>(ctx);
  CLOG_WARN(VFS_LOG, "WebDAV open_read is not available in this build");
  return Result<std::unique_ptr<FileReader>>::from_error(ErrorCode::Unsupported,
                                                         "WebDAV is not available in this build");
#endif
}

Result<bool> WebDavFileSystem::download_to_local(const Entry &entry,
                                                 StringRef local_path,
                                                 OperationContext *ctx) const
{
#ifdef WITH_VFS_WEBDAV
  if (entry.type() != type()) {
    return Result<bool>::from_error(ErrorCode::InvalidPath,
                                    "Entry belongs to a different file system");
  }
  const std::string path(local_path);
  if (path.empty()) {
    return Result<bool>::from_error(ErrorCode::InvalidPath, "Local path is empty");
  }

  net::WebDAVClient &client = impl_->get_client();
  const std::string url = webdav_url(entry, /*trailing_slash=*/false);
  CLOG_DEBUG(VFS_WEBDAV_LOG, "Downloading '%s' to '%s'", redact_url(url).c_str(), path.c_str());

  const auto delete_partial = [&path]() { BLI_delete(path.c_str(), false, false); };

  Result<net::WebDAVResult> request = run_request(
      client,
      [&client, &url, &path](net::WebDAVCallbacks callbacks) {
        return client.get(url, path, std::move(callbacks));
      },
      ctx);
  if (!request.success) {
    delete_partial();
    return Result<bool>::from_error(request.code, request.error_message.c_str());
  }

  const long status_code = request.value->status_code;
  if (status_code != 200 && status_code != 206) {
    delete_partial();
    std::string message;
    ErrorCode code = error_from_result(net::Error::None, status_code, &message);
    if (code == ErrorCode::None) {
      code = ErrorCode::IOError;
      message = "Unexpected response to GET";
    }
    CLOG_WARN(VFS_WEBDAV_LOG,
              "Downloading '%s' failed (status=%ld): %s",
              redact_url(url).c_str(),
              status_code,
              message.c_str());
    return Result<bool>::from_error(code, message.c_str());
  }

  return Result<bool>::from_value(true);
#else
  static_cast<void>(entry);
  static_cast<void>(local_path);
  static_cast<void>(ctx);
  CLOG_WARN(VFS_LOG, "WebDAV download is not available in this build");
  return Result<bool>::from_error(ErrorCode::Unsupported, "WebDAV is not available in this build");
#endif
}

}  // namespace blender::vfs
