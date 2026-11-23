/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bli
 */

#pragma once

#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

namespace blender::string_search {

struct SearchTerm {
  /** Optional, the key of the key-value pairing, or an empty-string if it's a regular search term.
   */
  StringRef key = nullptr;
  /** Required, the value of the search term, or of the key-value pairing. */
  StringRef value = nullptr;
  /** If true, this search term may not occur in order for the string to match. */
  bool negated = false;
};

struct SearchGroup {
  /** Terms are ANDed together. */
  Vector<SearchTerm> terms;
};

struct SearchQuery {
  /** Groups are ORed together. */
  Vector<SearchGroup> groups = {};
};

/**
 * Parses a search string, returning a set of search operations that can be applied to your data.
 *
 * Syntax reference:
 * - A search query is provided by the user as a string and consists of one or more terms.
 * - Terms are separated with spaces and get automatically ANDed.
 * - Supports the OR | operator. Precedence: a b | c d is interpreted like (a&b) | (c&d)
 * - Wrap term in quotes to parse the text inside literally. This allows searching for spaces and
 *   other special characters reserved by operators. There is no way to escape quotes.
 * - If a search term starts with "!" or "-" the search term is negated and must not exist in order
 *   to match. Combined with spaces: !"this one"
 * - Key-value parsing is supported via the syntax key=value. Also supports quotes "key
 *   name"="value with spaces" and negation tags=!foo
 */
SearchQuery parse_search_query(StringRef query_string);

}  // namespace blender::string_search
