/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * Live-server debug test for the WebDAV backend. Connects to a real server
 * (`VFS_WEBDAV_DEBUG_SERVER`, default `http://10.161.3.94:8080`) and prints
 * the raw `PROPFIND` resources, the `list_directory` results and the
 * `get_stats` of the `tools` folder. Tests skip when the server is
 * unreachable, so the suite stays green without network access.
 */

#include "testing/testing.h"

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

#include "BKE_virtual_file_system.hh"

#include "BLI_task_c.hh"
#include "CLG_log.h"
#include "NET_webdav_client.hh"

namespace blender::vfs::tests {

/* Debug server, overridable via the environment. */
static std::string debug_server_url()
{
  const char *env = std::getenv("VFS_WEBDAV_DEBUG_SERVER");
  return (env != nullptr && env[0] != '\0') ? std::string(env) : "http://10.161.3.94:8080";
}

static std::optional<Entry> make_root_entry()
{
  Result<Entry> result = Entry::from_url(debug_server_url());
  if (!result.success) {
    return std::nullopt;
  }
  return *result.value;
}

static void print_stats(const char *label, const Stats &stats)
{
  std::printf("%s: name=%s folder=%d root=%d exists=%d size=%lld last_modification=%lld\n",
              label,
              stats.name.c_str(),
              int(stats.is_folder),
              int(stats.is_root),
              int(stats.exists),
              (long long)stats.size,
              (long long)stats.last_modification_time);
}

class VfsWebDavDebugTest : public testing::Test {
 public:
  void SetUp() override
  {
    /* One-time CLG and task scheduler setup, required by the default (libcurl) transport. */
    static bool init = [] {
      CLG_init();
      std::atexit(CLG_exit);
      BLI_task_scheduler_init();
      return true;
    }();
    (void)init;
    FileSystem::init();
  }

  void TearDown() override
  {
    FileSystem::exit();
  }
};

/* Raw `PROPFIND`: print every resource of the root; `tools` must be a collection. */
TEST_F(VfsWebDavDebugTest, raw_body_dump)
{
  /* Bypass the WebDAV layer: dump exactly what the transport receives. */
  net::HTTPClient client;
  net::Request request;
  request.url = debug_server_url() + "/";
  request.method = "PROPFIND";
  request.headers.append_as("Depth", "1");
  request.headers.append_as("Content-Type", "text/xml; charset=utf-8");
  request.body = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                 "<D:propfind xmlns:D=\"DAV:\">\n"
                 "  <D:prop>\n"
                 "    <D:displayname/>\n"
                 "    <D:resourcetype/>\n"
                 "    <D:getcontentlength/>\n"
                 "    <D:getlastmodified/>\n"
                 "    <D:getetag/>\n"
                 "  </D:prop>\n"
                 "</D:propfind>\n";

  net::Response response;
  net::Error error = net::Error::Internal;
  net::Callbacks callbacks;
  callbacks.on_complete = [&response, &error](net::Error err, net::Response &&r) {
    error = err;
    response = std::move(r);
  };
  ASSERT_GE(client.request(request, std::move(callbacks)), 0);
  client.join();

  std::printf("status=%ld error=%d body_size=%zu\n--- body ---\n%s\n--- end ---\n",
              response.status_code,
              int(error),
              response.body.size(),
              response.body.c_str());
  SUCCEED();
}

/* Raw `PROPFIND`: print every resource of the root; `tools` must be a collection. */
TEST_F(VfsWebDavDebugTest, propfind_tools_is_collection)
{
  net::WebDAVClient client;
  net::Error error = net::Error::Internal;
  net::WebDAVResult result;
  net::WebDAVCallbacks callbacks;
  callbacks.on_complete = [&error, &result](net::Error err, net::WebDAVResult &&r) {
    error = err;
    result = std::move(r);
  };

  const std::string url = debug_server_url() + "/";
  ASSERT_GE(client.propfind(url, net::Depth::One, std::move(callbacks)), 0);
  client.join();

  if (error != net::Error::None || result.status_code != 207) {
    GTEST_SKIP() << "server unreachable (error=" << int(error) << " status=" << result.status_code
                 << ")";
  }

  bool has_tools = false;
  for (const net::WebDAVResource &resource : result.resources) {
    std::printf("href=%s status=%d collection=%d displayname=%s last_modified=%s\n",
                resource.href.c_str(),
                resource.status_code,
                int(resource.is_collection),
                resource.display_name.c_str(),
                resource.last_modified.c_str());
    if (resource.href == "/tools/") {
      has_tools = true;
      EXPECT_TRUE(resource.is_collection) << "server did not report `tools` as a collection";
    }
  }
  EXPECT_TRUE(has_tools) << "`/tools/` missing from the root listing";
}

/* VFS layer: list the root, print every child's stats; `tools` must be a folder. */
TEST_F(VfsWebDavDebugTest, list_directory_tools_is_folder)
{
  std::optional<Entry> root = make_root_entry();
  ASSERT_TRUE(root.has_value());

  Result<Vector<Entry>> list_result = list_directory(*root, nullptr);
  if (!list_result.success) {
    GTEST_SKIP() << list_result.error_message;
  }

  bool has_tools = false;
  for (Entry &child : *list_result.value) {
    const Result<Stats> stats_result = child.get_stats();
    ASSERT_TRUE(stats_result.success);
    print_stats(child.path().data(), *stats_result.value);
    if (std::string(child.path()) == "/tools") {
      has_tools = true;
      EXPECT_TRUE(stats_result.value->is_folder);
    }
  }
  EXPECT_TRUE(has_tools);
}

/* VFS layer: stats of the `tools` entry (no trailing slash); must be a folder. */
TEST_F(VfsWebDavDebugTest, get_stats_tools_is_folder)
{
  std::optional<Entry> root = make_root_entry();
  ASSERT_TRUE(root.has_value());

  std::optional<Entry> tools = root->join("tools");
  ASSERT_TRUE(tools.has_value());

  const Result<Stats> stats_result = tools->get_stats();
  if (!stats_result.success) {
    GTEST_SKIP() << stats_result.error_message;
  }
  print_stats(tools->path().data(), *stats_result.value);
  EXPECT_TRUE(stats_result.value->is_folder);
}

}  // namespace blender::vfs::tests
