/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup net
 *
 * WebDAV (RFC 4918) client on top of #HTTPClient, covering the operations
 * needed for file-system access: get, put, delete, make collection,
 * propfind, copy, move. Each operation maps to exactly one HTTP request.
 */

#include <cstdint>
#include <functional>
#include <string>

#include "BLI_function_ref.hh"
#include "BLI_index_range.hh"
#include "BLI_string_ref.hh"
#include "BLI_utility_mixins.hh"
#include "BLI_vector.hh"

#include "NET_http_client.hh"

namespace blender::net {

/** A DAV resource as reported by `PROPFIND`. */
struct WebDAVResource {
  /** Resource `href` exactly as returned by the server. */
  std::string href;
  /** `displayname` property. */
  std::string display_name;
  /** True if `resourcetype` contains `collection` (i.e. a directory). */
  bool is_collection = false;
  /** `getcontentlength` in bytes; -1 if not reported. */
  int64_t content_length = -1;
  /** `getlastmodified` (HTTP-date string as returned by the server). */
  std::string last_modified;
  /** `getlastmodified` parsed to Unix time, or -1 if missing/unparseable. */
  int64_t last_modified_time = -1;
  /** `getetag`, quoted form as returned by the server. */
  std::string etag;
  /**
   * Per-resource `<status>` code (e.g. `404` for a missing child in a
   * `Depth: 1` listing). 0 means no status was reported, i.e. the default
   * successful `propstat` reply.
   */
  int status_code = 0;
};

/** Result of a WebDAV operation. */
struct WebDAVResult {
  /** HTTP status code; 0 if no response was received. */
  long status_code = 0;
  /** Diagnostics; empty on success. */
  std::string error_message;
  /** Parsed PROPFIND response; only set for #WebDAVClient::propfind. */
  Vector<WebDAVResource> resources;
};

/** Values for the WebDAV `Depth` request header. */
enum class Depth {
  /** `Depth: 0` — the resource itself only (stat). */
  Zero,
  /** `Depth: 1` — the resource and its immediate children (listing). */
  One,
  /** `Depth: infinity` — the resource and all descendants
   * (recursive listing / recursive delete). */
  Infinity,
};

/**
 * Callbacks of an async WebDAV operation; same threading contract as
 * #Callbacks (invoked on a task-scheduler thread). Both are owning
 * (`std::function`), so an assigned lambda may be a temporary.
 */
struct WebDAVCallbacks {
  /** Transfer progress; may be empty. */
  std::function<void(const Progress &)> on_progress;
  /** Called exactly once with the final #Error and #WebDAVResult. */
  std::function<void(Error, WebDAVResult &&)> on_complete;
};

/**
 * Asynchronous WebDAV client. Owns one #HTTPClient; each operation maps to
 * exactly one HTTP request.
 *
 * Expected success statuses (callers should check these): GET 200, ranged
 * GET 206 (200 = server ignored the range), PUT 201 or 204, ranged PUT 201
 * or 204, DELETE 204, recursive DELETE 204 (or 207), MKCOL 201, PROPFIND
 * 207, COPY/MOVE 201.
 */
class WebDAVClient : NonCopyable, NonMovable {
 public:
  /**
   * \param executor: if set, injected into both inner clients (stub
   *   testing / custom transports).
   */
  explicit WebDAVClient(std::optional<RequestExecutor> executor = std::nullopt);
  ~WebDAVClient();

  /**
   * Provider called for every request, after the defaults are applied and
   * before the request is queued. Used to inject per-endpoint headers such as
   * `Authorization`. The URL is the full request URL.
   */
  using HeadersProvider =
      std::function<void(StringRef url, Vector<std::pair<std::string, std::string>> &headers)>;
  void set_headers_provider(HeadersProvider provider);

  /** Total timeout applied to every request. 0 disables the timeout. */
  void set_timeout_seconds(int seconds);

  /** Download `url` to `write_to_path`. */
  int get(StringRef url, StringRef write_to_path, WebDAVCallbacks callbacks);
  /**
   * Download the byte segment #byte_range (0-based: #byte_range.start() is
   * the first byte, #byte_range.size() the count) of `url` to
   * `write_to_path`. Sends `Range: bytes=START-(START+SIZE-1)`; expect
   * `206` (some servers answer `200` with the full resource — the caller
   * checks #WebDAVResult::status_code). Empty #byte_range → returns -1.
   */
  int get_range(StringRef url,
                StringRef write_to_path,
                IndexRange byte_range,
                WebDAVCallbacks callbacks);
  /** Upload local file `source_path` as `url`. */
  int put(StringRef url, StringRef source_path, WebDAVCallbacks callbacks);
  /**
   * Upload the byte segment #byte_range of the local file `source_path` as
   * a segment of `url` (ranged/partial PUT). Sends
   * `Range: bytes=START-(START+SIZE-1)`. Empty #byte_range → returns -1.
   */
  int put_range(StringRef url,
                StringRef source_path,
                IndexRange byte_range,
                WebDAVCallbacks callbacks);
  /** DELETE `url`. */
  int remove(StringRef url, WebDAVCallbacks callbacks);
  /**
   * DELETE `url` recursively (folder and all its contents).
   * Sends `Depth: infinity` (a server may answer `204` or `207`).
   */
  int delete_recursive(StringRef url, WebDAVCallbacks callbacks);
  /** MKCOL `url` (create a folder). */
  int make_collection(StringRef url, WebDAVCallbacks callbacks);
  /**
   * PUT `url` with an empty body (create an empty file). Expect `201`
   * (`204` if the resource already existed with the same empty content).
   */
  int create_file(StringRef url, WebDAVCallbacks callbacks);
  /**
   * PROPFIND `url`.
   * \param depth: #Depth::Zero → stat the resource; #Depth::One → listing
   *   of immediate children; #Depth::Infinity → recursive listing.
   * Parses the `207` multistatus reply into #WebDAVResult::resources
   * (properties: `displayname`, `resourcetype`, `getcontentlength`,
   * `getlastmodified`, `getetag`); a non-207 reply keeps #Error::None with
   * the raw status code and empty #resources; an unparseable 207 reply
   * yields #Error::Parse.
   */
  int propfind(StringRef url, Depth depth, WebDAVCallbacks callbacks);
  /** COPY `src` to `dst`; `overwrite` → `Overwrite: T`, else `Overwrite: F`. */
  int copy(StringRef src, StringRef dst, bool overwrite, WebDAVCallbacks callbacks);
  /** MOVE `src` to `dst`; headers as in #copy. */
  int move(StringRef src, StringRef dst, bool overwrite, WebDAVCallbacks callbacks);

  /** Cancel a running operation (forwards to the inner client). */
  void cancel(int request_id);
  /** Block until all running operations have completed. */
  void join();

 private:
  HTTPClient http_client_;
  HeadersProvider headers_provider_;
  int timeout_seconds_ = 0;
  /* Build the #Request, adapt the callbacks. */
  int request_(Request request, WebDAVCallbacks callbacks, bool parse_propfind_response);
};

}  // namespace blender::net
