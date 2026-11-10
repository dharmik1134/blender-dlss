/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup net
 *
 * Threading: one libcurl `CURL*` per request task. Task data is owned by the
 * BLI task pool; the pool frees it (via `http_task_free`) only after the run
 * function returns, so moving `#Response` into the completion callback inside
 * `execute` is safe. Cancellation is per-request: the atomic `#RequestTask::
 * cancelled` flag is polled from the libcurl callbacks, which abort the
 * transfer. This is distinct from (and does not re-add) task-level
 * cancellation in the scheduler.
 */

#include <curl/curl.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

#include "BLI_fileops.hh"
#include "BLI_task_c.hh"
#include "CLG_log.h"
#include "MEM_guardedalloc.h"
#include "NET_http_client.hh"

namespace blender::net {

CLG_LOGREF_DECLARE_GLOBAL(LOG, "net.http");

/* -------------------------------------------------------------------- */
/** \name Request task
 *
 * Per-request state, passed to the task-pool run/free functions and (as the
 * libcurl `userdata`) to the curl callbacks.
 * \{ */

struct RequestTask {
  /* Owning client (for #HTTPClient::execute and `requests_` cleanup). */
  HTTPClient *client = nullptr;
  Request request;
  Callbacks callbacks;
  Response response;
  std::atomic<bool> cancelled{false};
  int request_id = -1;
  /* libcurl I/O (default implementation only; unused by a stub executor). */
  FILE *upload_file = nullptr;
  FILE *download_file = nullptr;
  /* Partial header line not yet terminated by a newline. */
  std::string header_buffer;
};

/* \} */

/* -------------------------------------------------------------------- */
/** \name libcurl callbacks
 *
 * All receive a #RequestTask as `userp` and abort the transfer (non-zero
 * return) once #RequestTask::cancelled is set.
 * \{ */

static size_t curl_write_callback(char *data, size_t size, size_t nmemb, void *userp)
{
  RequestTask *task = static_cast<RequestTask *>(userp);
  if (task->cancelled.load(std::memory_order_acquire)) {
    return 0;
  }
  const size_t total = size * nmemb;
  if (task->download_file != nullptr) {
    return fwrite(data, size, nmemb, task->download_file);
  }
  task->response.body.append(data, total);
  return total;
}

static size_t curl_read_callback(char *data, size_t size, size_t nmemb, void *userp)
{
  RequestTask *task = static_cast<RequestTask *>(userp);
  if (task->cancelled.load(std::memory_order_acquire)) {
    return CURL_READFUNC_ABORT;
  }
  return fread(data, size, nmemb, task->upload_file);
}

static void header_buffer_append_line(RequestTask *task, const std::string &line)
{
  /* Skip the status line and any malformed line without a colon. */
  const size_t colon = line.find(':');
  if (colon == std::string::npos) {
    return;
  }
  auto trim = [](std::string &s) {
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && (s[begin] == ' ' || s[begin] == '\t')) {
      begin++;
    }
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t')) {
      end--;
    }
    s = s.substr(begin, end - begin);
  };
  std::string name = line.substr(0, colon);
  std::string value = line.substr(colon + 1);
  trim(name);
  trim(value);
  if (!name.empty()) {
    task->response.headers.append_as(std::move(name), std::move(value));
  }
}

static size_t curl_header_callback(char *data, size_t size, size_t nmemb, void *userp)
{
  RequestTask *task = static_cast<RequestTask *>(userp);
  if (task->cancelled.load(std::memory_order_acquire)) {
    return 0;
  }
  const size_t total = size * nmemb;
  task->header_buffer.append(data, total);
  /* Process every complete line, keeping a trailing partial line buffered. */
  size_t start = 0;
  for (size_t i = 0; i < task->header_buffer.size(); i++) {
    if (task->header_buffer[i] == '\n') {
      std::string line = task->header_buffer.substr(start, i - start);
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      header_buffer_append_line(task, line);
      start = i + 1;
    }
  }
  task->header_buffer.erase(0, start);
  return total;
}

/* `CURLOPT_XFERINFOFUNCTION` ABI: the `userp` pointer comes first. */
static int curl_progress_callback(
    void *userp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
  RequestTask *task = static_cast<RequestTask *>(userp);
  if (task->cancelled.load(std::memory_order_acquire)) {
    return 1;
  }
  if (task->callbacks.on_progress) {
    const int64_t total = (dltotal >= 0) ? int64_t(dltotal) :
                                           ((ultotal >= 0) ? int64_t(ultotal) : -1);
    const int64_t done = (dlnow >= 0) ? int64_t(dlnow) : ((ulnow >= 0) ? int64_t(ulnow) : -1);
    task->callbacks.on_progress(Progress{done, total});
  }
  return 0;
}

/* \} */

/* -------------------------------------------------------------------- */
/** \name libcurl helpers
 * \{ */

static void ensure_curl_global()
{
  static std::once_flag flag;
  /* Do not call `curl_global_cleanup`; curl manages the process lifetime. */
  std::call_once(flag, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

static long long file_size(FILE *file)
{
  const int64_t current = BLI_ftell(file);
  if (current < 0) {
    return -1;
  }
  if (BLI_fseek(file, 0, SEEK_END) != 0) {
    return -1;
  }
  const int64_t size = BLI_ftell(file);
  BLI_fseek(file, current, SEEK_SET);
  return size;
}

static bool url_scheme_matches(const std::string &url, const char *scheme)
{
  const size_t scheme_len = std::strlen(scheme);
  if (url.size() < scheme_len + 3) {
    return false;
  }
  for (size_t i = 0; i < scheme_len; i++) {
    if (std::tolower(static_cast<unsigned char>(url[i])) != scheme[i]) {
      return false;
    }
  }
  return url.compare(scheme_len, 3, "://") == 0;
}

/* True for `http://` and `https://` URLs (case-insensitive scheme). */
static bool url_is_http_or_https(const std::string &url)
{
  return url_scheme_matches(url, "http") || url_scheme_matches(url, "https");
}

static Error map_curl_error(CURLcode code)
{
  switch (code) {
    case CURLE_OK:
      return Error::None;
    case CURLE_URL_MALFORMAT:
      return Error::InvalidUrl;
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_CONNECT:
      return Error::Connection;
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_SSL_ENGINE_NOTFOUND:
    case CURLE_SSL_ENGINE_SETFAILED:
    case CURLE_SSL_ENGINE_INITFAILED:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CIPHER:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_SHUTDOWN_FAILED:
    case CURLE_SSL_CRL_BADFILE:
    case CURLE_SSL_ISSUER_ERROR:
    case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
    case CURLE_SSL_INVALIDCERTSTATUS:
    case CURLE_SSL_CLIENTCERT:
      return Error::Tls;
    case CURLE_ABORTED_BY_CALLBACK:
      return Error::Cancelled;
    case CURLE_WRITE_ERROR:
    case CURLE_READ_ERROR:
    case CURLE_RECV_ERROR:
    case CURLE_SEND_ERROR:
    case CURLE_PARTIAL_FILE:
    case CURLE_GOT_NOTHING:
    case CURLE_OPERATION_TIMEDOUT:
      return Error::Transfer;
    default:
      return Error::Internal;
  }
}

/* \} */

/* -------------------------------------------------------------------- */
/** \name Default libcurl implementation
 *
 * Runs a request with libcurl, filling in #RequestTask::response and
 * returning the final #Error.
 */

static Error run_curl(RequestTask *task)
{
  ensure_curl_global();

  CURL *curl = curl_easy_init();
  if (curl == nullptr) {
    CLOG_WARN(LOG, "curl_easy_init failed");
    return Error::Internal;
  }

  const Request &req = task->request;
  struct curl_slist *header_list = nullptr;
  char curl_error[CURL_ERROR_SIZE] = {0};

  curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
  curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curl_error);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, req.follow_redirects ? 1 : 0);
  if (req.use_netrc) {
    curl_easy_setopt(curl, CURLOPT_NETRC, CURL_NETRC_OPTIONAL);
  }
  if (req.timeout_seconds > 0) {
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(req.timeout_seconds));
  }

  if (!req.headers.is_empty()) {
    for (int64_t i = 0; i < req.headers.size(); i++) {
      const std::string line = req.headers[i].first + ": " + req.headers[i].second;
      header_list = curl_slist_append(header_list, line.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
  }

  const std::string &method = req.method;
  if (method == "HEAD") {
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1);
  }
  else if (method != "GET" && method != "PUT" && method != "POST") {
    /* DELETE, MKCOL, PROPFIND, COPY, MOVE, ... */
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
  }

  auto abort_setup = [&](const std::string &message) {
    if (task->upload_file != nullptr) {
      fclose(task->upload_file);
      task->upload_file = nullptr;
    }
    curl_slist_free_all(header_list);
    curl_easy_cleanup(curl);
    task->response.error_message = message;
  };

  /* Request body. */
  if (req.upload_from_path) {
    task->upload_file = fopen(req.upload_from_path->c_str(), "rb");
    if (task->upload_file == nullptr) {
      abort_setup("failed to open upload file: " + *req.upload_from_path);
      return Error::Transfer;
    }
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, curl_read_callback);
    curl_easy_setopt(curl, CURLOPT_READDATA, task);
    if (req.upload_range) {
      if (BLI_fseek(task->upload_file, int64_t(req.upload_range->start()), SEEK_SET) != 0) {
        abort_setup("failed to seek upload file: " + *req.upload_from_path);
        return Error::Transfer;
      }
      curl_easy_setopt(
          curl, CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(req.upload_range->size()));
    }
    else {
      const long long size = file_size(task->upload_file);
      if (size >= 0) {
        curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(size));
      }
    }
  }
  else if (req.body) {
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body->c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(req.body->size()));
  }

  /* Response body. */
  if (req.write_to_path) {
    task->download_file = fopen(req.write_to_path->c_str(), "wb");
    if (task->download_file == nullptr) {
      abort_setup("failed to open download file: " + *req.write_to_path);
      return Error::Transfer;
    }
  }
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_callback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, task);

  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header_callback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, task);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curl_progress_callback);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, task);

  const CURLcode code = curl_easy_perform(curl);

  long status = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  task->response.status_code = status;

  /* Close any open file handles. */
  if (task->upload_file != nullptr) {
    fclose(task->upload_file);
    task->upload_file = nullptr;
  }
  if (task->download_file != nullptr) {
    fclose(task->download_file);
    task->download_file = nullptr;
  }
  curl_slist_free_all(header_list);
  curl_easy_cleanup(curl);

  /* Map the curl result; a cancellation always wins over the curl code. */
  Error error = map_curl_error(code);
  if (task->cancelled.load(std::memory_order_acquire) && code != CURLE_OK) {
    error = Error::Cancelled;
  }

  /* Best-effort removal of a truncated download file. */
  if (error != Error::None && error != Error::Cancelled && req.write_to_path) {
    ::remove(req.write_to_path->c_str());
  }

  if (code != CURLE_OK) {
    task->response.error_message = curl_error;
    CLOG_WARN(LOG, "Request to %s failed: %s", req.url.c_str(), curl_error);
  }

  return error;
}

/* Forward declarations of the task-pool trampolines (defined below). */
void http_task_run(TaskPool *pool, void *taskdata);
void http_task_free(TaskPool *pool, void *taskdata);

/* -------------------------------------------------------------------- */
/** \name HTTPClient
 * \{ */

HTTPClient::HTTPClient(std::optional<RequestExecutor> executor)
    : pool_(BLI_task_pool_create_background(nullptr, TASK_PRIORITY_LOW)),
      next_request_id_(0),
      executor_(executor.value_or(RequestExecutor{}))
{
}

HTTPClient::~HTTPClient()
{
  join();
  BLI_task_pool_free(static_cast<TaskPool *>(pool_));
}

int HTTPClient::request(const Request &request, Callbacks callbacks)
{
  if (request.url.empty() || !url_is_http_or_https(request.url)) {
    return -1;
  }

  RequestTask *task = MEM_new<RequestTask>(__func__);
  task->client = this;
  task->request = request;
  task->callbacks = std::move(callbacks);

  int request_id;
  {
    std::scoped_lock lock(requests_mutex_);
    request_id = next_request_id_++;
    requests_.add(request_id, task);
  }
  task->request_id = request_id;

  TaskPool *pool = static_cast<TaskPool *>(pool_);
  BLI_task_pool_push(pool, http_task_run, task, /*free_taskdata=*/true, http_task_free);
  return request_id;
}

void HTTPClient::cancel(int request_id)
{
  std::scoped_lock lock(requests_mutex_);
  const std::optional<RequestTask *> found = requests_.lookup_try(request_id);
  if (found.has_value()) {
    (*found)->cancelled.store(true, std::memory_order_release);
  }
}

void HTTPClient::join()
{
  BLI_task_pool_work_and_wait(static_cast<TaskPool *>(pool_));
}

void HTTPClient::execute(RequestTask *task)
{
  Error error;
  if (executor_) {
    /* Stub / custom transport (see #RequestExecutor). */
    auto is_cancelled = [task] { return task->cancelled.load(std::memory_order_acquire); };
    executor_(task->request, task->callbacks, &task->response, &error, is_cancelled);
  }
  else {
    error = run_curl(task);
  }

  /* Completion: exactly once, on this thread, before the pool frees the task. */
  {
    std::scoped_lock lock(requests_mutex_);
    requests_.remove(task->request_id);
  }
  if (task->callbacks.on_complete) {
    task->callbacks.on_complete(error, std::move(task->response));
  }
}

/* Task-pool trampolines (run on a scheduler thread). */
void http_task_run(TaskPool *pool, void *taskdata)
{
  (void)pool;
  RequestTask *task = static_cast<RequestTask *>(taskdata);
  task->client->execute(task);
}

void http_task_free(TaskPool *pool, void *taskdata)
{
  (void)pool;
  RequestTask *task = static_cast<RequestTask *>(taskdata);
  MEM_delete(task);
}

/* \} */

}  // namespace blender::net
