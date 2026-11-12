/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup net
 *
 * WebDAV (RFC 4918) operations mapped onto one HTTP request each, handled by
 * a single #HTTPClient.
 */

#include <pugixml.hpp>

#include <curl/curl.h>

#include <cctype>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

#include "NET_http_client.hh"
#include "NET_webdav_client.hh"

namespace blender::net {

/* -------------------------------------------------------------------- */
/** \name PROPFIND helpers
 * \{ */

static const char *PROPFIND_BODY =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<D:propfind xmlns:D=\"DAV:\">\n"
    "  <D:prop>\n"
    "    <D:displayname/>\n"
    "    <D:resourcetype/>\n"
    "    <D:getcontentlength/>\n"
    "    <D:getlastmodified/>\n"
    "    <D:getetag/>\n"
    "  </D:prop>\n"
    "</D:propfind>\n";

/* Local name = part of an element name after a ':' (namespace/prefix agnostic). */
static std::string local_name(const char *name)
{
  const char *colon = std::strchr(name, ':');
  return std::string(colon ? (colon + 1) : name);
}

static pugi::xml_node child_by_local_name(pugi::xml_node node, const char *local)
{
  for (auto child = node.first_child(); child; child = child.next_sibling()) {
    if (local_name(child.name()) == local) {
      return child;
    }
  }
  return pugi::xml_node();
}

static std::string trim_copy(const std::string &value)
{
  size_t start = 0;
  while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) {
    start++;
  }
  size_t end = value.size();
  while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) {
    end--;
  }
  return value.substr(start, end - start);
}

static std::string text_of(pugi::xml_node node, const char *local)
{
  pugi::xml_node child = child_by_local_name(node, local);
  if (!child) {
    return std::string();
  }
  return trim_copy(std::string(child.child_value()));
}

/* Parse `HTTP/1.1 200 OK` (or just `200`) into its status code. */
static int parse_status_code(const std::string &status)
{
  /* The status code is the last digit run: `HTTP/1.1 200 OK` has the protocol
   * version digits before it and the reason phrase after it. */
  int code = 0;
  bool in_run = false;
  for (const char c : status) {
    if (std::isdigit(static_cast<unsigned char>(c))) {
      if (!in_run) {
        code = 0;
        in_run = true;
      }
      code = code * 10 + (c - '0');
    }
    else {
      in_run = false;
    }
  }
  return code;
}

static void read_properties(pugi::xml_node prop, WebDAVResource &resource)
{
  resource.display_name = text_of(prop, "displayname");
  pugi::xml_node resourcetype = child_by_local_name(prop, "resourcetype");
  if (resourcetype) {
    resource.is_collection = child_by_local_name(resourcetype, "collection") != nullptr;
  }
  pugi::xml_node content_length = child_by_local_name(prop, "getcontentlength");
  if (content_length) {
    try {
      resource.content_length = std::stoll(content_length.child_value());
    }
    catch (const std::exception &) {
      /* Keep the default -1 on a malformed value. */
    }
  }
  resource.last_modified = text_of(prop, "getlastmodified");
  resource.etag = text_of(prop, "getetag");
}

/*
 * Parse a `207` multistatus body into #resources. Returns false when the body
 * cannot be parsed or has no top-level `multistatus` element (an empty
 * multistatus is a success with no resources).
 *
 * Standard replies nest the properties in `<propstat>`:
 *   <response><href/><propstat><prop/><status/></propstat></response>
 * The flat `<response><prop/></response>` form is also accepted.
 */
static bool parse_multistatus(const std::string &xml, Vector<WebDAVResource> &resources)
{
  pugi::xml_document doc;
  if (!doc.load_buffer(xml.data(), xml.size())) {
    return false;
  }

  pugi::xml_node multistatus;
  for (auto child = doc.first_child(); child; child = child.next_sibling()) {
    if (local_name(child.name()) == "multistatus") {
      multistatus = child;
      break;
    }
  }
  if (!multistatus) {
    return false;
  }

  for (auto response = multistatus.first_child(); response; response = response.next_sibling()) {
    if (local_name(response.name()) != "response") {
      continue;
    }
    WebDAVResource resource;
    resource.href = text_of(response, "href");
    resource.status_code = parse_status_code(text_of(response, "status"));

    bool props_read = false;
    for (auto propstat = response.first_child(); propstat; propstat = propstat.next_sibling()) {
      if (local_name(propstat.name()) != "propstat") {
        continue;
      }
      const int propstat_status = parse_status_code(text_of(propstat, "status"));
      if (propstat_status != 0 && (propstat_status < 200 || propstat_status >= 300)) {
        /* Skip a `404 Not Found` propstat; a later one may hold the properties. */
        continue;
      }
      if (pugi::xml_node prop = child_by_local_name(propstat, "prop")) {
        read_properties(prop, resource);
        props_read = true;
        break;
      }
    }
    if (!props_read) {
      /* Accept the non-standard flat form used by older servers/tests. */
      if (pugi::xml_node prop = child_by_local_name(response, "prop")) {
        read_properties(prop, resource);
      }
    }

    if (!resource.last_modified.empty()) {
      const time_t timestamp = curl_getdate(resource.last_modified.c_str(), nullptr);
      if (timestamp != time_t(-1)) {
        resource.last_modified_time = int64_t(timestamp);
      }
    }

    resources.append(std::move(resource));
  }

  return true;
}

/* \} */

/* -------------------------------------------------------------------- */
/** \name Request helpers
 * \{ */

static std::string format_range(const IndexRange &range)
{
  const int64_t begin = range.start();
  const int64_t end = begin + range.size() - 1;
  return "bytes=" + std::to_string(begin) + "-" + std::to_string(end);
}

/* \} */

/* -------------------------------------------------------------------- */
/** \name WebDAVClient
 * \{ */

WebDAVClient::WebDAVClient(std::optional<RequestExecutor> executor) : http_client_(executor) {}

WebDAVClient::~WebDAVClient() = default;

void WebDAVClient::set_headers_provider(HeadersProvider provider)
{
  headers_provider_ = std::move(provider);
}

void WebDAVClient::set_timeout_seconds(int seconds)
{
  timeout_seconds_ = (seconds > 0) ? seconds : 0;
}

int WebDAVClient::request_(Request request,
                           WebDAVCallbacks callbacks,
                           bool parse_propfind_response)
{
  request.use_netrc = true;
  request.timeout_seconds = timeout_seconds_;
  if (headers_provider_) {
    headers_provider_(StringRef(request.url), request.headers);
  }

  Callbacks http_callbacks;
  http_callbacks.on_progress = callbacks.on_progress;
  http_callbacks.on_complete = [callbacks, parse_propfind_response](Error error,
                                                                    Response &&response) {
    WebDAVResult result;
    result.status_code = response.status_code;
    result.error_message = std::move(response.error_message);
    if (parse_propfind_response) {
      if (response.status_code == 207) {
        if (!parse_multistatus(response.body, result.resources)) {
          error = Error::Parse;
        }
      }
      /* Non-207 replies keep #Error and an empty #resources. */
    }
    if (callbacks.on_complete) {
      callbacks.on_complete(error, std::move(result));
    }
  };

  return http_client_.request(request, std::move(http_callbacks));
}

int WebDAVClient::get(StringRef url, StringRef write_to_path, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = url;
  request.method = "GET";
  request.write_to_path = write_to_path;
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::get_range(StringRef url,
                            StringRef write_to_path,
                            IndexRange byte_range,
                            WebDAVCallbacks callbacks)
{
  if (byte_range.is_empty()) {
    return -1;
  }
  Request request;
  request.url = url;
  request.method = "GET";
  request.write_to_path = write_to_path;
  request.headers.append_as("Range", format_range(byte_range));
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::put(StringRef url, StringRef source_path, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = url;
  request.method = "PUT";
  request.upload_from_path = source_path;
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::put_range(StringRef url,
                            StringRef source_path,
                            IndexRange byte_range,
                            WebDAVCallbacks callbacks)
{
  if (byte_range.is_empty()) {
    return -1;
  }
  Request request;
  request.url = url;
  request.method = "PUT";
  request.upload_from_path = source_path;
  request.upload_range = byte_range;
  request.headers.append_as("Range", format_range(byte_range));
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::remove(StringRef url, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = url;
  request.method = "DELETE";
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::delete_recursive(StringRef url, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = url;
  request.method = "DELETE";
  request.headers.append_as("Depth", "infinity");
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::make_collection(StringRef url, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = url;
  request.method = "MKCOL";
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::create_file(StringRef url, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = url;
  request.method = "PUT";
  /* Zero-length resource: no body, no upload file. */
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::propfind(StringRef url, Depth depth, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = url;
  request.method = "PROPFIND";
  const char *depth_value = "0";
  if (depth == Depth::One) {
    depth_value = "1";
  }
  else if (depth == Depth::Infinity) {
    depth_value = "infinity";
  }
  request.headers.append_as("Depth", depth_value);
  request.headers.append_as("Content-Type", "text/xml; charset=utf-8");
  request.body = std::string(PROPFIND_BODY);
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/true);
}

int WebDAVClient::copy(StringRef src, StringRef dst, bool overwrite, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = src;
  request.method = "COPY";
  request.headers.append_as("Destination", dst);
  request.headers.append_as("Overwrite", overwrite ? "T" : "F");
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

int WebDAVClient::move(StringRef src, StringRef dst, bool overwrite, WebDAVCallbacks callbacks)
{
  Request request;
  request.url = src;
  request.method = "MOVE";
  request.headers.append_as("Destination", dst);
  request.headers.append_as("Overwrite", overwrite ? "T" : "F");
  return request_(request, std::move(callbacks), /*parse_propfind_response=*/false);
}

void WebDAVClient::cancel(int request_id)
{
  /* Unknown ids are a no-op. */
  http_client_.cancel(request_id);
}

void WebDAVClient::join()
{
  http_client_.join();
}

/* \} */

}  // namespace blender::net
