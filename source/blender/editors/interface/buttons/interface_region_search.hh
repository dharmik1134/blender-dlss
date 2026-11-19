/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup edinterface
 *
 * Search-box region for search buttons, see `interface_region_search.cc`.
 */

#pragma once

#include <optional>

namespace blender {

struct ARegion;

namespace ui {

struct Button;

/**
 * Whether the search box currently has a highlighted match, i.e. whether #searchbox_apply()
 * would apply something if called right now.
 */
bool searchbox_has_active_item(const ARegion *region);
/**
 * The display text of the search box's currently highlighted match, or none if nothing is
 * highlighted (see #searchbox_has_active_item).
 */
std::optional<StringRef> searchbox_active_item_name(const ARegion *region);
/**
 * Hide the search box's results without ending the text edit they belong to
 */
void searchbox_hide(const ARegion *region);
/**
 * Extend the text currently being completed (as set by #search_items_set_replace_start) up to
 * the point where the visible matches diverge, like shell/file-browser path completion. Doesn't
 * require (or change) which item is highlighted, and never inserts a full match by itself, so
 * the caller can keep the search box open for further typing.
 *
 * Returns true if the button's text was changed.
 */
bool searchbox_autocomplete_common_prefix(Button *but, const ARegion *region);

}  // namespace ui
}  // namespace blender
