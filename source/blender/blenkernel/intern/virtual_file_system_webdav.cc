/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_virtual_file_system.hh"

#include "virtual_file_system_intern.hh"

#ifdef WITH_VFS_WEBDAV
#  include <algorithm>
#  include <chrono>
#  include <condition_variable>
#  include <cstdint>
#  include <memory>
#  include <mutex>
#  include <string>
#  include <utility>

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
    if (at != std::string::npos &&
        (authority_end == std::string::npos || at < authority_end))
    {
      result.erase(authority_start, at - authority_start + 1);
    }
  }

  return result;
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
