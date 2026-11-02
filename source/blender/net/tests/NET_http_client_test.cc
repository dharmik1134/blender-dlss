/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "NET_http_client.hh"
#include "net_test_common.hh"
#include "stub_transport.hh"

namespace blender::net::tests {

TEST(HTTPClientTest, GetInMemoryAndProgress)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 200;
  stub.headers.append_as("X-Test", "1");
  stub.body = "hello net";
  stub.progress_steps = 3;

  HTTPClient client(stub.make_executor());

  int progress_count = 0;
  int64_t last_total = -1;
  Response response;
  Error error = Error::Internal;

  Request request;
  request.url = "http://127.0.0.1:8080/hello";
  request.method = "GET";

  Callbacks callbacks;
  callbacks.on_progress = [&](const Progress &progress) {
    progress_count++;
    last_total = progress.total;
  };
  callbacks.on_complete = [&](Error err, Response &&resp) {
    error = err;
    response = std::move(resp);
  };

  const int request_id = client.request(request, std::move(callbacks));
  ASSERT_GE(request_id, 0);
  client.join();

  EXPECT_EQ(stub.last_request.method, "GET");
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(response.status_code, 200);
  EXPECT_EQ(response.body, "hello net");
  EXPECT_TRUE(net_test_has_header(response.headers, "X-Test", "1"));
  EXPECT_EQ(progress_count, 3);
  EXPECT_EQ(last_total, 9);
}

TEST(HTTPClientTest, GetToFile)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 200;
  stub.body = "hello net";

  const std::string path = net_test_temp_path("net_test_get_to_file.bin");
  HTTPClient client(stub.make_executor());

  Request request;
  request.url = "http://127.0.0.1:8080/file";
  request.method = "GET";
  request.write_to_path = path;

  Response response;
  Error error = Error::Internal;
  const int request_id = net_test_wait(client, request, &response, &error);
  ASSERT_GE(request_id, 0);

  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(response.status_code, 200);
  std::string contents;
  ASSERT_TRUE(net_test_read_file(path, contents));
  EXPECT_EQ(contents, "hello net");
  EXPECT_TRUE(response.body.empty());

  std::remove(path.c_str());
}

TEST(HTTPClientTest, PutBody)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 201;
  HTTPClient client(stub.make_executor());

  Request request;
  request.url = "http://127.0.0.1:8080/upload";
  request.method = "PUT";
  request.body = "upload-payload";

  Response response;
  Error error = Error::Internal;
  const int request_id = net_test_wait(client, request, &response, &error);
  ASSERT_GE(request_id, 0);

  EXPECT_EQ(stub.last_request.method, "PUT");
  ASSERT_TRUE(stub.last_request.body.has_value());
  EXPECT_EQ(*stub.last_request.body, "upload-payload");
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(response.status_code, 201);
}

TEST(HTTPClientTest, ConnectionFailed)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.error = Error::Connection;
  stub.status = 0;
  HTTPClient client(stub.make_executor());

  Request request;
  request.url = "http://127.0.0.1:1/nope";
  request.method = "GET";

  Response response;
  Error error = Error::Internal;
  const int request_id = net_test_wait(client, request, &response, &error);
  ASSERT_GE(request_id, 0);

  EXPECT_EQ(error, Error::Connection);
  EXPECT_EQ(response.status_code, 0);
}

TEST(HTTPClientTest, Cancel)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.wait_for_cancel = true;
  HTTPClient client(stub.make_executor());

  Request request;
  request.url = "http://127.0.0.1:8080/slow";
  request.method = "GET";

  Response response;
  Error error = Error::Internal;
  Callbacks callbacks;
  callbacks.on_complete = [&](Error err, Response &&resp) {
    error = err;
    response = std::move(resp);
  };
  const int request_id = client.request(request, std::move(callbacks));
  ASSERT_GE(request_id, 0);

  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  client.cancel(request_id);
  client.join();

  EXPECT_EQ(error, Error::Cancelled);
}

TEST(HTTPClientTest, SchemeHandling)
{
  net_tests_scheduler_ensure_init();

  /* One client accepts both `http://` and `https://` URLs. */
  HTTPClient client;

  Request http_request;
  http_request.url = "http://127.0.0.1:8080/";
  http_request.method = "GET";
  EXPECT_GE(client.request(http_request, Callbacks{}), 0);

  Request https_request;
  https_request.url = "https://127.0.0.1:8080/";
  https_request.method = "GET";
  EXPECT_GE(client.request(https_request, Callbacks{}), 0);

  /* Non-HTTP schemes and empty URLs are rejected synchronously. */
  Request ftp_request;
  ftp_request.url = "ftp://127.0.0.1:8080/";
  ftp_request.method = "GET";
  EXPECT_EQ(client.request(ftp_request, Callbacks{}), -1);

  Request empty_request;
  empty_request.method = "GET";
  EXPECT_EQ(client.request(empty_request, Callbacks{}), -1);

  client.join();
}

}  // namespace blender::net::tests
