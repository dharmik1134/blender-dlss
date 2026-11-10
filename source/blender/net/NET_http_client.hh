/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup net
 *
 * Asynchronous HTTP/HTTPS client.
 *
 * #HTTPClient handles both `http://` and `https://` URLs.
 * Each instance schedules its requests on the BLI task scheduler
 * (see #BLI_task_c.hh); the task scheduler must be initialized before any
 * client is created (Blender does this at startup; tests call
 * #BLI_task_scheduler_init themselves).
 */

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "BLI_function_ref.hh"
#include "BLI_index_range.hh"
#include "BLI_map.hh"
#include "BLI_mutex.hh"
#include "BLI_utility_mixins.hh"
#include "BLI_vector.hh"

namespace blender {
/* From `BLI_task_c.hh`; used only in the task-pool trampoline signatures. */
struct TaskPool;
}  // namespace blender

namespace blender::net {

/**
 * Error of an async request. #None means the request completed and the HTTP
 * status code in #Response is the final word (transport errors are the only
 * cases where #Error != #None besides #Cancelled and #Parse).
 */
enum class Error {
  /** Request completed; see #Response::status_code. */
  None,
  /** The URL was not a valid `http://` / `https://` URL. */
  InvalidUrl,
  /** DNS failure or connection refused/reset. */
  Connection,
  /** TLS handshake / certificate verification failure. */
  Tls,
  /** I/O error mid-transfer (write failure, timeout, truncated reply, ...). */
  Transfer,
  /** Request was cancelled via #HTTPClient::cancel. */
  Cancelled,
  /** Protocol-level parse failure (e.g. malformed PROPFIND response). */
  Parse,
  /** Anything else; see #Response::error_message. */
  Internal,
};

/** Byte progress of a running transfer. */
struct Progress {
  /** Bytes transferred so far; -1 if unknown. */
  int64_t done = -1;
  /** Total size in bytes; -1 if the server does not send `Content-Length`. */
  int64_t total = -1;
};

/** An HTTP request. */
struct Request {
  /** `http://` or `https://` URL. */
  std::string url;
  /** HTTP method, e.g. "GET", "PUT", "DELETE", "PROPFIND". */
  std::string method = "GET";
  /** Extra request headers (`"Name: value"` items). */
  Vector<std::pair<std::string, std::string>> headers;
  /** Optional in-memory request body (e.g. PROPFIND XML, POST payload). */
  std::optional<std::string> body;
  /** Upload this local file as the request body (use with PUT). */
  std::optional<std::string> upload_from_path;
  /**
   * If set with #upload_from_path, upload only this byte segment of the
   * local file: #start() is the 0-based first byte, #size() the number of
   * bytes (use for ranged WebDAV writes).
   */
  std::optional<IndexRange> upload_range;
  /**
   * If set, the response body is streamed to this file (created/truncated)
   * instead of being kept in #Response::body. Used for downloads.
   */
  std::optional<std::string> write_to_path;
  /** Follow `3xx` redirects. Default: true. */
  bool follow_redirects = true;
  /** Total request timeout in seconds. 0: no timeout. Default: 0. */
  int timeout_seconds = 0;
  /**
   * Let libcurl use the user's `.netrc` (`_netrc` on Windows) for HTTP Basic
   * authentication. Opt-in, used by the WebDAV client.
   */
  bool use_netrc = false;
};

/** Result of an HTTP request, filled in before #Callbacks::on_complete. */
struct Response {
  /** HTTP status code; 0 if no response was received. */
  long status_code = 0;
  /** Response headers (`Name: value`, status line excluded). */
  Vector<std::pair<std::string, std::string>> headers;
  /** Response body. Empty when #Request::write_to_path was set. */
  std::string body;
  /** Diagnostics (curl error buffer / failure description); empty on success. */
  std::string error_message;
};

/**
 * Callbacks of an async request. Both are owning (`std::function`), so a lambda
 * assigned here may be a temporary; the client copies it.
 *
 * Both are invoked on a task-scheduler thread, from within the request task.
 * They must not block on other threads, and must not call back into the
 * owning client (no #cancel / #join / destructor from within a callback).
 */
struct Callbacks {
  /** Progress update (about 10 times per second per curl); may be empty. */
  std::function<void(const Progress &)> on_progress;
  /**
   * Called exactly once per request with the final #Error and the finished
   * #Response. #Error::None does not imply an HTTP 2xx status; check
   * #Response::status_code.
   */
  std::function<void(Error, Response &&)> on_complete;
};

/**
 * Executes one request. Called exactly once per request, on a
 * task-scheduler thread.
 *
 * The default implementation runs libcurl. Tests (and other consumers)
 * may inject a **stub** executor with canned responses — it inspects
 * #request (method/headers/body) and fills in #response / #error.
 *
 * Contract any executor (stub or real) must honor:
 * - #request.write_to_path set → write the response body to that file and
 *   leave #response.body empty.
 * - #request.upload_from_path set → the request body is that local file
 *   (or the #request.upload_range segment of it).
 * - Check #is_cancelled periodically; when it returns true, stop the work
 *   and set #error to #Error::Cancelled.
 * - May call #callbacks.on_progress to report progress.
 */
using RequestExecutor = FunctionRef<void(const Request &request,
                                         const Callbacks &callbacks,
                                         Response *response,
                                         Error *error,
                                         FunctionRef<bool()> is_cancelled)>;

/* Per-request state, defined in `intern/http_client.cc`. */
struct RequestTask;

/**
 * Async client handling both `http://` and `https://` URLs: request
 * scheduling, #cancel / #join, and the request/response machinery.
 *
 * Transport details (libcurl, TLS) are implementation internals of
 * `intern/http_client.cc`; the public API exposes no curl types. TLS for
 * `https://` uses the system CA store with verification enabled.
 */
class HTTPClient : NonCopyable, NonMovable {
 public:
  /**
   * \param executor: if set, runs each request instead of the default
   *   libcurl implementation (stub testing / custom transports).
   */
  explicit HTTPClient(std::optional<RequestExecutor> executor = std::nullopt);
  ~HTTPClient();

  /**
   * Start an async request.
   * \return A non-negative request id to pass to #cancel, or -1 if the URL
   *   is empty or not an `http://` / `https://` URL; no task is scheduled
   *   and no callback is called in that case.
   */
  int request(const Request &request, Callbacks callbacks);
  /**
   * Request cancellation of a running request.
   * #Callbacks::on_complete is still invoked, with #Error::Cancelled.
   * Unknown or already finished ids are ignored.
   */
  void cancel(int request_id);
  /** Block the calling thread until all running requests have completed. */
  void join();

 private:
  /* Run a request to completion and notify the caller (see `intern/http_client.cc`). */
  void execute(RequestTask *task);
  /* Task pool trampolines (see `intern/http_client.cc`). */
  friend void http_task_run(struct TaskPool *pool, void *taskdata);
  friend void http_task_free(struct TaskPool *pool, void *taskdata);
  /* Task pool running the requests (background pool, see #BLI_task_c.hh). */
  void *pool_;
  /* Next request id. */
  int next_request_id_;
  /* Active requests, protected by #requests_mutex_. */
  Map<int, RequestTask *> requests_;
  /* Blender's default mutex (see #BLI_mutex.hh). */
  Mutex requests_mutex_;
  /* Empty: default libcurl implementation (see #RequestExecutor). */
  RequestExecutor executor_;
};

}  // namespace blender::net
