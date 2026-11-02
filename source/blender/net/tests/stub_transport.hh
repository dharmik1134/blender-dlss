/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <chrono>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <utility>

#include "NET_http_client.hh"

namespace blender::net::tests {

/*
 * A stub #RequestExecutor with canned responses: no sockets, no server, and no extra
 * threads. It records the executed #request and fills in #response / #error per the
 * #RequestExecutor contract (file download, cancellation, progress).
 *
 * #FunctionRef is a non-owning reference, so the callable it points at must outlive the
 * requests it serves: the stub stores it in #impl_ (a member) and the tests call #join()
 * before the stub is destroyed.
 */
struct StubTransport {
  /* Recorded from the executed request. */
  Request last_request;
  /* Canned reply. */
  long status = 200;
  Vector<std::pair<std::string, std::string>> headers;
  std::string body;
  Error error = Error::None;
  /* Special behaviors. */
  bool wait_for_cancel = false;  /* poll #is_cancelled() until it is set */
  int progress_steps = 0;        /* if > 0, report progress this many times */

  /* Stable callable the #RequestExecutor from #make_executor points at. */
  std::function<void(const Request &,
                     const Callbacks &,
                     Response *,
                     Error *,
                     FunctionRef<bool()>)> impl_;

  RequestExecutor make_executor()
  {
    impl_ = [this](const Request &request,
                   const Callbacks &callbacks,
                   Response *response,
                   Error *error,
                   FunctionRef<bool()> is_cancelled) {
      this->last_request = request;

      if (this->progress_steps > 0) {
        for (int i = 1; i <= this->progress_steps; i++) {
          if (callbacks.on_progress) {
            callbacks.on_progress(Progress{i, static_cast<int64_t>(this->body.size())});
          }
        }
      }

      if (this->wait_for_cancel) {
        while (!is_cancelled()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        *error = Error::Cancelled;
        return;
      }

      *error = this->error;
      response->status_code = this->status;
      response->headers = this->headers;
      if (request.write_to_path) {
        /* Contract: write the body to the file, leave #response.body empty. */
        std::ofstream file(*request.write_to_path, std::ios::binary | std::ios::trunc);
        file << this->body;
      }
      else {
        response->body = this->body;
      }
    };
    return RequestExecutor(impl_);
  }
};

}  // namespace blender::net::tests
