/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "testing/testing.h"

#include "BLI_string_search_parser.hh"

namespace blender::string_search::tests {

TEST(string_search_parser, blank_query)
{
  SearchQuery query = parse_search_query("");
  EXPECT_TRUE(query.groups.is_empty());
}

TEST(string_search_parser, simple_term)
{
  SearchQuery query = parse_search_query("hello");
  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);
  EXPECT_EQ(query.groups[0].terms[0].key, "");
  EXPECT_EQ(query.groups[0].terms[0].value, "hello");
  EXPECT_FALSE(query.groups[0].terms[0].negated);
}

TEST(string_search_parser, multiple_terms)
{
  SearchQuery query = parse_search_query("hello world");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 2);

  EXPECT_EQ(query.groups[0].terms[0].value, "hello");
  EXPECT_EQ(query.groups[0].terms[1].value, "world");
}

TEST(string_search_parser, or_operator)
{
  SearchQuery query = parse_search_query("hello | world");

  EXPECT_EQ(query.groups.size(), 2);

  EXPECT_EQ(query.groups[0].terms.size(), 1);
  EXPECT_EQ(query.groups[0].terms[0].value, "hello");

  EXPECT_EQ(query.groups[1].terms.size(), 1);
  EXPECT_EQ(query.groups[1].terms[0].value, "world");
}

TEST(string_search_parser, or_operator_no_spaces)
{
  SearchQuery query = parse_search_query("hello|world");

  EXPECT_EQ(query.groups.size(), 2);

  EXPECT_EQ(query.groups[0].terms.size(), 1);
  EXPECT_EQ(query.groups[0].terms[0].value, "hello");

  EXPECT_EQ(query.groups[1].terms.size(), 1);
  EXPECT_EQ(query.groups[1].terms[0].value, "world");
}

TEST(string_search_parser, and_has_precedence_over_or)
{
  SearchQuery query = parse_search_query("a b | c d");

  EXPECT_EQ(query.groups.size(), 2);

  EXPECT_EQ(query.groups[0].terms.size(), 2);
  EXPECT_EQ(query.groups[0].terms[0].value, "a");
  EXPECT_EQ(query.groups[0].terms[1].value, "b");

  EXPECT_EQ(query.groups[1].terms.size(), 2);
  EXPECT_EQ(query.groups[1].terms[0].value, "c");
  EXPECT_EQ(query.groups[1].terms[1].value, "d");
}

TEST(string_search_parser, negation)
{
  {
    SearchQuery query = parse_search_query("!hello");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "hello");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_TRUE(query.groups[0].terms[0].negated);
  }

  {
    SearchQuery query = parse_search_query("-hello");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "hello");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_TRUE(query.groups[0].terms[0].negated);
  }
}

TEST(string_search_parser, quoted_term)
{
  SearchQuery query = parse_search_query("\"hello world\"");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].value, "hello world");
  EXPECT_FALSE(query.groups[0].terms[0].negated);
}

TEST(string_search_parser, negated_quoted_term)
{
  {
    SearchQuery query = parse_search_query("!\"hello world\"");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "hello world");
    EXPECT_TRUE(query.groups[0].terms[0].negated);
  }

  {
    SearchQuery query = parse_search_query("-\"hello world\"");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "hello world");
    EXPECT_TRUE(query.groups[0].terms[0].negated);
  }
}

TEST(string_search_parser, quotes_for_escaping)
{
  {
    SearchQuery query = parse_search_query("\"!hello\"");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "!hello");
    EXPECT_FALSE(query.groups[0].terms[0].negated);
  }

  {
    SearchQuery query = parse_search_query("\"-hello\"");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "-hello");
    EXPECT_FALSE(query.groups[0].terms[0].negated);
  }

  {
    SearchQuery query = parse_search_query("\"foo|bar\"");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "foo|bar");
  }

  {
    SearchQuery query = parse_search_query("\"foo=bar\"");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 1);

    EXPECT_EQ(query.groups[0].terms[0].value, "foo=bar");
  }
}

TEST(string_search_parser, key_value)
{
  SearchQuery query = parse_search_query("name=john");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].key, "name");
  EXPECT_EQ(query.groups[0].terms[0].value, "john");
  EXPECT_FALSE(query.groups[0].terms[0].negated);
}

TEST(string_search_parser, quoted_kv_key)
{
  SearchQuery query = parse_search_query("\"first name\"=john");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].key, "first name");
  EXPECT_EQ(query.groups[0].terms[0].value, "john");
}

TEST(string_search_parser, quoted_kv_value)
{
  SearchQuery query = parse_search_query("name=\"john doe\"");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].key, "name");
  EXPECT_EQ(query.groups[0].terms[0].value, "john doe");
}

TEST(string_search_parser, quoted_kv_key_and_value)
{
  SearchQuery query = parse_search_query("\"first name\"=\"john doe\"");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].key, "first name");
  EXPECT_EQ(query.groups[0].terms[0].value, "john doe");
}

TEST(string_search_parser, negated_kv_key)
{
  SearchQuery query = parse_search_query("!tag=admin");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].key, "tag");
  EXPECT_EQ(query.groups[0].terms[0].value, "admin");
  EXPECT_TRUE(query.groups[0].terms[0].negated);
}

TEST(string_search_parser, negated_kv_value)
{
  SearchQuery query = parse_search_query("tag=!admin");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].key, "tag");
  EXPECT_EQ(query.groups[0].terms[0].value, "admin");
  EXPECT_TRUE(query.groups[0].terms[0].negated);
}

TEST(string_search_parser, mixed_terms)
{
  SearchQuery query = parse_search_query("hello name=\"john doe\" !admin");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 3);

  EXPECT_EQ(query.groups[0].terms[0].value, "hello");

  EXPECT_EQ(query.groups[0].terms[1].key, "name");
  EXPECT_EQ(query.groups[0].terms[1].value, "john doe");

  EXPECT_EQ(query.groups[0].terms[2].value, "admin");
  EXPECT_TRUE(query.groups[0].terms[2].negated);
}

// ------------------------------------------------------------
// Weird cases: handled edge-cases that should not error.
// ------------------------------------------------------------

/* Unpaired quotes are auto-closed. */

TEST(string_search_parser, weird_unclosed_quotes_start)
{
  SearchQuery query = parse_search_query("\"hello world");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);

  EXPECT_EQ(query.groups[0].terms[0].value, "hello world");
}

TEST(string_search_parser, weird_unclosed_quotes_end)
{
  SearchQuery query = parse_search_query("hello world\"");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 2);

  EXPECT_EQ(query.groups[0].terms[0].value, "hello");
  EXPECT_EQ(query.groups[0].terms[1].value, "world\"");
}

TEST(string_search_parser, weird_unclosed_quotes_mid)
{
  {
    SearchQuery query = parse_search_query("hello\" world");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 2);

    EXPECT_EQ(query.groups[0].terms[0].value, "hello\"");
    EXPECT_EQ(query.groups[0].terms[1].value, "world");
  }

  {
    SearchQuery query = parse_search_query("hello \" world");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 2);

    EXPECT_EQ(query.groups[0].terms[0].value, "hello");
    EXPECT_EQ(query.groups[0].terms[1].value, " world");
  }

  {
    SearchQuery query = parse_search_query("hello \"world");

    EXPECT_EQ(query.groups.size(), 1);
    EXPECT_EQ(query.groups[0].terms.size(), 2);

    EXPECT_EQ(query.groups[0].terms[0].value, "hello");
    EXPECT_EQ(query.groups[0].terms[1].value, "world");
  }
}

TEST(string_search_parser, weird_single_quote)
{
  SearchQuery query = parse_search_query("\"");

  EXPECT_TRUE(query.groups.is_empty());
}

/* Don't add empty key/value terms. */

TEST(string_search_parser, weird_empty_key)
{
  {
    SearchQuery query = parse_search_query("=value");

    EXPECT_TRUE(query.groups.is_empty());
  }

  {
    SearchQuery query = parse_search_query("foo =value bar");

    EXPECT_EQ(query.groups.size(), 1);

    EXPECT_EQ(query.groups[0].terms.size(), 2);
    EXPECT_EQ(query.groups[0].terms[0].value, "foo");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_EQ(query.groups[0].terms[1].value, "bar");
    EXPECT_EQ(query.groups[0].terms[1].key, "");
  }
}

TEST(string_search_parser, weird_empty_value)
{
  {
    SearchQuery query = parse_search_query("key=");

    EXPECT_TRUE(query.groups.is_empty());
  }

  {
    SearchQuery query = parse_search_query("foo key= bar");

    EXPECT_EQ(query.groups.size(), 1);

    EXPECT_EQ(query.groups[0].terms.size(), 2);
    EXPECT_EQ(query.groups[0].terms[0].value, "foo");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_EQ(query.groups[0].terms[1].value, "bar");
    EXPECT_EQ(query.groups[0].terms[1].key, "");
  }
}

TEST(string_search_parser, weird_empty_quoted_key)
{
  {
    SearchQuery query = parse_search_query("\"\"=value");

    EXPECT_TRUE(query.groups.is_empty());
  }

  {
    SearchQuery query = parse_search_query("foo \"\"=value bar");

    EXPECT_EQ(query.groups.size(), 1);

    EXPECT_EQ(query.groups[0].terms.size(), 2);
    EXPECT_EQ(query.groups[0].terms[0].value, "foo");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_EQ(query.groups[0].terms[1].value, "bar");
    EXPECT_EQ(query.groups[0].terms[1].key, "");
  }
}

TEST(string_search_parser, weird_empty_quoted_value)
{
  {
    SearchQuery query = parse_search_query("key=\"\"");

    EXPECT_TRUE(query.groups.is_empty());
  }

  {
    SearchQuery query = parse_search_query("foo key=\"\" bar");

    EXPECT_EQ(query.groups.size(), 1);

    EXPECT_EQ(query.groups[0].terms.size(), 2);
    EXPECT_EQ(query.groups[0].terms[0].value, "foo");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_EQ(query.groups[0].terms[1].value, "bar");
    EXPECT_EQ(query.groups[0].terms[1].key, "");
  }
}

/* Quotes in the middle of a search term are literal. */

TEST(string_search_parser, weird_quotes_in_middle)
{
  SearchQuery query = parse_search_query("foo\"bar\"baz");

  EXPECT_EQ(query.groups.size(), 1);
  EXPECT_EQ(query.groups[0].terms.size(), 1);
  EXPECT_EQ(query.groups[0].terms[0].value, "foo\"bar\"baz");
}

/* These cases create an empty group which is discarded. */

TEST(string_search_parser, weird_consecutive_or_operators)
{
  SearchQuery query = parse_search_query("hello || world");

  EXPECT_EQ(query.groups.size(), 2);

  EXPECT_EQ(query.groups[0].terms.size(), 1);
  EXPECT_EQ(query.groups[0].terms[0].value, "hello");

  EXPECT_EQ(query.groups[1].terms.size(), 1);
  EXPECT_EQ(query.groups[1].terms[0].value, "world");
}

TEST(string_search_parser, weird_missing_term_after_or)
{
  SearchQuery query = parse_search_query("hello |");

  EXPECT_EQ(query.groups.size(), 1);

  EXPECT_EQ(query.groups[0].terms.size(), 1);
  EXPECT_EQ(query.groups[0].terms[0].value, "hello");
}

TEST(string_search_parser, weird_missing_term_before_or)
{
  SearchQuery query = parse_search_query("| hello");

  EXPECT_EQ(query.groups.size(), 1);

  EXPECT_EQ(query.groups[0].terms.size(), 1);
  EXPECT_EQ(query.groups[0].terms[0].value, "hello");
}

TEST(string_search_parser, weird_negation_without_term)
{
  /* Negation without a search term is discarded. */
  {
    SearchQuery query = parse_search_query("!");

    EXPECT_EQ(query.groups.size(), 0);
  }

  {
    SearchQuery query = parse_search_query("-");

    EXPECT_EQ(query.groups.size(), 0);
  }

  {
    SearchQuery query = parse_search_query("foo ! bar");

    EXPECT_EQ(query.groups.size(), 1);

    EXPECT_EQ(query.groups[0].terms.size(), 2);
    EXPECT_EQ(query.groups[0].terms[0].value, "foo");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_EQ(query.groups[0].terms[1].value, "bar");
    EXPECT_EQ(query.groups[0].terms[1].key, "");
  }

  {
    SearchQuery query = parse_search_query("foo - bar");

    EXPECT_EQ(query.groups.size(), 1);

    EXPECT_EQ(query.groups[0].terms.size(), 2);
    EXPECT_EQ(query.groups[0].terms[0].value, "foo");
    EXPECT_EQ(query.groups[0].terms[0].key, "");
    EXPECT_EQ(query.groups[0].terms[1].value, "bar");
    EXPECT_EQ(query.groups[0].terms[1].key, "");
  }
}

}  // namespace blender::string_search::tests
