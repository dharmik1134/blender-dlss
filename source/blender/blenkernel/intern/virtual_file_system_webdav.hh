/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * Helpers shared by the WebDAV file system backend and its tests.
 */

#pragma once

#include <string>

#include "CLG_log.h"

#include "BLI_function_ref.hh"

#include "BKE_virtual_file_system.hh"

#include "NET_webdav_client.hh"

namespace blender::vfs {

/** Log category for the WebDAV backend. `--log vfs` also enables it. */
extern CLG_LogRef *VFS_WEBDAV_LOG;

/**
 * Serialize \a entry to a WebDAV URL.
 *
 * \param trailing_slash: set whenever the URL refers to a collection — `PROPFIND`, `MKCOL`,
 * and the source of `MOVE`/`DELETE` on a folder. nginx's DAV module returns `409` for a
 * collection without a trailing slash. Keep it off for `GET` and for file URLs.
 */
std::string webdav_url(const Entry &entry, bool trailing_slash);

/**
 * Turn a `PROPFIND` `href` into an entry relative to \a base.
 *
 * Accepts absolute `http(s)://` URLs on the same scheme and host as \a base, and absolute
 * paths (`/a/b`). Relative hrefs and hrefs on another server are rejected.
 */
Result<Entry> entry_from_href(StringRef href, const Entry &base);

/**
 * Map a finished network request to a VFS error code.
 *
 * \param r_message: when the result is an error, receives a short user facing message.
 */
ErrorCode error_from_result(net::Error error, long status_code, std::string *r_message);

/**
 * Remove userinfo, query and fragment from \a url so it can be logged.
 */
std::string redact_url(StringRef url);

/**
 * Run one asynchronous WebDAV request and wait for it to finish.
 *
 * The caller supplies \a start, which queues a request with the given callbacks and returns its
 * request id. Cancellation is polled every 50 ms through \a ctx; the request is cancelled once
 * and still waited for, because the client may invoke the completion callback at any time.
 *
 * Progress is reported from this (waiting) thread, never from the callback thread.
 */
Result<net::WebDAVResult> run_request(net::WebDAVClient &client,
                                      FunctionRef<int(net::WebDAVCallbacks)> start,
                                      OperationContext *ctx);

}  // namespace blender::vfs
