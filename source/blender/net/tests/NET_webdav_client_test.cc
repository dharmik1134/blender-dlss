/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include <cstdio>
#include <fstream>
#include <string>

#include "NET_webdav_client.hh"
#include "net_test_common.hh"
#include "stub_transport.hh"

namespace blender::net::tests {

/* Canned `207` multistatus reply for PROPFIND (standard `propstat` nesting). */
static const char *MULTISTATUS_XML =
    "<?xml version=\"1.0\"?>\n"
    "<D:multistatus xmlns:D=\"DAV:\">\n"
    "  <D:response>\n"
    "    <D:href>/library/</D:href>\n"
    "    <D:propstat>\n"
    "      <D:prop>\n"
    "        <D:displayname>library</D:displayname>\n"
    "        <D:resourcetype><D:collection/></D:resourcetype>\n"
    "        <D:getlastmodified>Wed, 21 Oct 2026 07:28:00 GMT</D:getlastmodified>\n"
    "      </D:prop>\n"
    "      <D:status>HTTP/1.1 200 OK</D:status>\n"
    "    </D:propstat>\n"
    "  </D:response>\n"
    "  <D:response>\n"
    "    <D:href>/library/scene.blend</D:href>\n"
    "    <D:propstat>\n"
    "      <D:prop>\n"
    "        <D:displayname>scene.blend</D:displayname>\n"
    "        <D:resourcetype/>\n"
    "        <D:getcontentlength>1234</D:getcontentlength>\n"
    "        <D:getlastmodified>Wed, 21 Oct 2026 07:28:00 GMT</D:getlastmodified>\n"
    "        <D:getetag>\"abc123\"</D:getetag>\n"
    "      </D:prop>\n"
    "      <D:status>HTTP/1.1 200 OK</D:status>\n"
    "    </D:propstat>\n"
    "  </D:response>\n"
    "</D:multistatus>\n";

/* A per-resource error, as returned for an inaccessible child. */
static const char *MULTISTATUS_NOT_FOUND_XML =
    "<?xml version=\"1.0\"?>\n"
    "<D:multistatus xmlns:D=\"DAV:\">\n"
    "  <D:response>\n"
    "    <D:href>/library/missing.blend</D:href>\n"
    "    <D:status>HTTP/1.1 404 Not Found</D:status>\n"
    "  </D:response>\n"
    "</D:multistatus>\n";

static const char *BASE_URL = "http://127.0.0.1:8080/library/";

/* Drive one unary WebDAV operation (#op is a member pointer) and block until it completes. */
template<typename MemberOp>
static int webdav_run(
    WebDAVClient &webdav, MemberOp op, const char *url, WebDAVResult *result, Error *error)
{
  WebDAVCallbacks callbacks;
  callbacks.on_complete = [result, error](Error err, WebDAVResult &&r) {
    *error = err;
    if (result != nullptr) {
      *result = std::move(r);
    }
  };
  const int request_id = (webdav.*op)(url, std::move(callbacks));
  webdav.join();
  return request_id;
}

TEST(WebDAVClientTest, PropfindList)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 207;
  stub.body = MULTISTATUS_XML;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  WebDAVCallbacks callbacks;
  callbacks.on_progress = [](const Progress &) {};
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.propfind(BASE_URL, Depth::One, std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_EQ(stub.last_request.method, "PROPFIND");
  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Depth", "1"));
  ASSERT_TRUE(stub.last_request.body.has_value());
  EXPECT_NE(stub.last_request.body->find("<D:propfind"), std::string::npos);
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 207);
  ASSERT_EQ(result.resources.size(), 2);
  EXPECT_TRUE(result.resources[0].is_collection);
  EXPECT_EQ(result.resources[0].display_name, "library");
  EXPECT_EQ(result.resources[0].content_length, -1);
  EXPECT_EQ(result.resources[0].status_code, 0);
  EXPECT_GT(result.resources[0].last_modified_time, 0);
  EXPECT_FALSE(result.resources[1].is_collection);
  EXPECT_EQ(result.resources[1].content_length, 1234);
  EXPECT_EQ(result.resources[1].etag, "\"abc123\"");
  EXPECT_GT(result.resources[1].last_modified_time, 0);
}

TEST(WebDAVClientTest, PropfindPerResourceStatus)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 207;
  stub.body = MULTISTATUS_NOT_FOUND_XML;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  WebDAVCallbacks callbacks;
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.propfind(BASE_URL, Depth::One, std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 207);
  ASSERT_EQ(result.resources.size(), 1);
  EXPECT_EQ(result.resources[0].href, "/library/missing.blend");
  EXPECT_EQ(result.resources[0].status_code, 404);
}

TEST(WebDAVClientTest, HeadersProviderAndTimeout)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 201;
  WebDAVClient webdav(stub.make_executor());
  webdav.set_timeout_seconds(12);
  webdav.set_headers_provider([](StringRef /*url*/,
                                 Vector<std::pair<std::string, std::string>> &headers) {
    headers.append_as("Authorization", "Bearer test");
  });

  WebDAVResult result;
  Error error = Error::Internal;
  const int request_id = webdav_run(
      webdav, &WebDAVClient::make_collection, "http://127.0.0.1:8080/new/", &result, &error);
  ASSERT_GE(request_id, 0);

  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Authorization", "Bearer test"));
  EXPECT_EQ(stub.last_request.timeout_seconds, 12);
  EXPECT_TRUE(stub.last_request.use_netrc);
  EXPECT_EQ(error, Error::None);
}

TEST(WebDAVClientTest, PropfindRecursive)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 207;
  stub.body = MULTISTATUS_XML;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  WebDAVCallbacks callbacks;
  callbacks.on_progress = [](const Progress &) {};
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.propfind(BASE_URL, Depth::Infinity, std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Depth", "infinity"));
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.resources.size(), 2);
}

TEST(WebDAVClientTest, PropfindStat)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 207;
  stub.body = MULTISTATUS_XML;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  WebDAVCallbacks callbacks;
  callbacks.on_progress = [](const Progress &) {};
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.propfind(BASE_URL, Depth::Zero, std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Depth", "0"));
  EXPECT_EQ(error, Error::None);
}

TEST(WebDAVClientTest, MakeCollection)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 201;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  const int request_id = webdav_run(
      webdav, &WebDAVClient::make_collection, "http://127.0.0.1:8080/new/", &result, &error);
  ASSERT_GE(request_id, 0);

  EXPECT_EQ(stub.last_request.method, "MKCOL");
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 201);
}

TEST(WebDAVClientTest, CreateFile)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 201;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  const int request_id = webdav_run(
      webdav, &WebDAVClient::create_file, "http://127.0.0.1:8080/new.txt", &result, &error);
  ASSERT_GE(request_id, 0);

  EXPECT_EQ(stub.last_request.method, "PUT");
  EXPECT_FALSE(stub.last_request.body.has_value());
  EXPECT_FALSE(stub.last_request.upload_from_path.has_value());
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 201);
}

TEST(WebDAVClientTest, Delete)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 204;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  const int request_id = webdav_run(
      webdav, &WebDAVClient::remove, "http://127.0.0.1:8080/gone/", &result, &error);
  ASSERT_GE(request_id, 0);

  EXPECT_EQ(stub.last_request.method, "DELETE");
  EXPECT_FALSE(net_test_has_header(stub.last_request.headers, "Depth", "infinity"));
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 204);
}

TEST(WebDAVClientTest, DeleteRecursive)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 204;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  WebDAVCallbacks callbacks;
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.delete_recursive("http://127.0.0.1:8080/gone/",
                                                 std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_EQ(stub.last_request.method, "DELETE");
  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Depth", "infinity"));
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 204);
}

TEST(WebDAVClientTest, MoveWithDestinationAndOverwrite)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 201;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  WebDAVCallbacks callbacks;
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.move("http://127.0.0.1:8080/a",
                                     "http://127.0.0.1:8080/b",
                                     /*overwrite=*/true,
                                     std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_EQ(stub.last_request.method, "MOVE");
  EXPECT_TRUE(
      net_test_has_header(stub.last_request.headers, "Destination", "http://127.0.0.1:8080/b"));
  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Overwrite", "T"));
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 201);
}

TEST(WebDAVClientTest, GetNotFound)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 404;
  stub.body = "nope";
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  const std::string path = net_test_temp_path("net_test_get_not_found.bin");
  WebDAVCallbacks callbacks;
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.get("http://127.0.0.1:8080/missing", path, std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_EQ(error, Error::None); /* transport succeeded; the HTTP status is the word. */
  EXPECT_EQ(result.status_code, 404);

  std::remove(path.c_str());
}

TEST(WebDAVClientTest, GetRange206)
{
  net_tests_scheduler_ensure_init();

  StubTransport stub;
  stub.status = 206;
  stub.headers.append_as("Content-Range", "bytes 1-3/9");
  stub.body = "ell";
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  const std::string path = net_test_temp_path("net_test_get_range.bin");
  WebDAVCallbacks callbacks;
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.get_range("http://127.0.0.1:8080/scene.blend",
                                          path,
                                          IndexRange::from_begin_size(1, 3),
                                          std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_EQ(stub.last_request.method, "GET");
  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Range", "bytes=1-3"));
  EXPECT_EQ(result.status_code, 206);
  std::string contents;
  ASSERT_TRUE(net_test_read_file(path, contents));
  EXPECT_EQ(contents, "ell");

  std::remove(path.c_str());
}

TEST(WebDAVClientTest, PutRange)
{
  net_tests_scheduler_ensure_init();

  const std::string source_path = net_test_temp_path("net_test_put_range_src.bin");
  {
    std::ofstream file(source_path, std::ios::binary);
    file << "upload-payload";
  }

  StubTransport stub;
  stub.status = 204;
  WebDAVClient webdav(stub.make_executor());

  WebDAVResult result;
  Error error = Error::Internal;
  WebDAVCallbacks callbacks;
  callbacks.on_complete = [&error, &result](Error err, WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };
  const int request_id = webdav.put_range("http://127.0.0.1:8080/target",
                                          source_path,
                                          IndexRange::from_begin_size(2, 3),
                                          std::move(callbacks));
  ASSERT_GE(request_id, 0);
  webdav.join();

  EXPECT_EQ(stub.last_request.method, "PUT");
  EXPECT_TRUE(net_test_has_header(stub.last_request.headers, "Range", "bytes=2-4"));
  ASSERT_TRUE(stub.last_request.upload_range.has_value());
  EXPECT_EQ(*stub.last_request.upload_range, IndexRange::from_begin_size(2, 3));
  EXPECT_EQ(error, Error::None);
  EXPECT_EQ(result.status_code, 204);

  std::remove(source_path.c_str());
}

}  // namespace blender::net::tests
