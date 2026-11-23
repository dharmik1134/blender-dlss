/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "BLI_string_search_parser.hh"

#include "BLI_string_utf8.hh"

namespace blender::string_search {

static StringRef get_contents(StringRef str, int64_t start, size_t offset)
{
  if (start < 0) {
    return nullptr;
  }
  str = str.substr(start, offset - start);
  if (str.endswith("\"")) {
    str = str.drop_suffix(1);
  }
  return str;
}

static bool has_contents(StringRef str)
{
  size_t offset = 0;
  while (offset < str.size()) {
    const uint32_t c = BLI_str_utf8_as_unicode_step_safe(str.data(), str.size(), &offset);
    if (c != ' ') {
      return true;
    }
  }
  return false;
}

SearchQuery parse_search_query(StringRef query_string)
{
  SearchQuery query = {};
  bool in_quotes = false;
  int64_t start = -1;

  SearchGroup group = {};
  SearchTerm term = {};

  int64_t query_string_length = int64_t(
      BLI_strnlen_utf8(query_string.data(), size_t(query_string.size())));
  size_t next_offset = 0;
  while (next_offset < query_string_length) {
    size_t offset = next_offset;
    uint32_t c = BLI_str_utf8_as_unicode_step_safe(
        query_string.data(), query_string.size(), &next_offset);

    if (in_quotes) {
      /* The only way to exit quotes is by encountering another quote. */
      if (c == '"') {
        in_quotes = false;
        continue;
      }
    }
    else {
      /* !in_quotes */
      if (c == '"' && start < 0) {
        in_quotes = true;
        start = offset + 1;
      }
      else if (c == ' ') {
        StringRef value = get_contents(query_string, start, offset);
        if (has_contents(value)) {
          /* Finish term, set its value. */
          term.value = value;
          group.terms.append(term);
          term = {};
        }
        start = -1;
      }
      else if (c == '=' && start >= 0) {
        /* Term key. */
        StringRef key = get_contents(query_string, start, offset);
        if (has_contents(key)) {
          term.key = key;
        }
        start = -1;
      }
      else if (c == '|') {
        StringRef value = get_contents(query_string, start, offset);
        if (has_contents(value)) {
          /* Finish term, set its value. */
          term.value = value;
          group.terms.append(term);
          term = {};
        }
        start = -1;
        if (!group.terms.is_empty()) {
          /* Start a new group. */
          query.groups.append(group);
          group = {};
        }
      }
      else if ((c == '!' || c == '-') && start < 0) {
        /* If start of term, toggle negate flag. */
        term.negated = true;
        start = offset + 1;

        /* We gotta lookahead to find out if a quote comes after this (since quotes are parsed
         * literally when not at the start of the term). */
        if (next_offset < query_string_length) {
          size_t lookahead = next_offset;
          c = BLI_str_utf8_as_unicode_step_safe(
              query_string.data(), query_string.size(), &lookahead);
          if (c == '"') {
            in_quotes = true;
            start++;
            next_offset = lookahead;
          }
        }
      }
      else if (start < 0) {
        /* Any regular character marks the start of a new string. */
        start = offset;
      }
    }
  }

  /* Terminate term and group. */
  StringRef value = get_contents(query_string, start, query_string_length);
  if (has_contents(value)) {
    term.value = value;
    group.terms.append(term);
  }
  if (!group.terms.is_empty()) {
    query.groups.append(group);
  }

  return query;
}

}  // namespace blender::string_search
