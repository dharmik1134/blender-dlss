/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include "BLI_span.hh"
#include "BLI_task_c.hh"
#include "BLI_tempfile.hh"
#include "CLG_log.h"
#include "NET_http_client.hh"

namespace blender::net::tests {

/* A path inside the system temp directory (guaranteed to exist). */
inline std::string net_test_temp_path(const char *name)
{
  char dir[4096] = {0};
  blender::BLI_temp_directory_path_get(blender::MutableCStr{dir, sizeof(dir)});
  return std::string(dir) + name;
}

/*
 * Initialize the process-wide singletons the tests need (CLG logging and the task
 * scheduler) exactly once (safe from both test TUs).
 */
inline void net_tests_scheduler_ensure_init()
{
  static bool inited = [] {
    /* The default (libcurl) transport logs failures via CLG; free CLG's memory
     * at exit so the guarded-alloc leak check at process teardown stays clean. */
    CLG_init();
    std::atexit(CLG_exit);
    BLI_task_scheduler_init();
    return true;
  }();
  (void)inited;
}

/*
 * Issue one request on a client and block until it completes, storing the result in
 * #response / #error. Returns the request id (-1 if the URL was rejected). Works for
 * #HTTPClient.
 */
template<typename Client>
int net_test_wait(Client &client, const Request &request, Response *response, Error *error)
{
  Callbacks callbacks;
  callbacks.on_complete = [response, error](Error err, Response &&resp) {
    if (error != nullptr) {
      *error = err;
    }
    if (response != nullptr) {
      *response = std::move(resp);
    }
  };
  const int request_id = client.request(request, std::move(callbacks));
  client.join();
  return request_id;
}

/* True if #headers (a #Request::headers or #Response::headers) has #name with value #value. */
inline bool net_test_has_header(const Vector<std::pair<std::string, std::string>> &headers,
                                const char *name,
                                const char *value)
{
  for (int64_t i = 0; i < headers.size(); i++) {
    if (headers[i].first == name && headers[i].second == value) {
      return true;
    }
  }
  return false;
}

/* Read a whole file; false if it cannot be opened. */
inline bool net_test_read_file(const std::string &path, std::string &contents)
{
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  contents.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return true;
}

}  // namespace blender::net::tests
