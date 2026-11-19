/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup bke
 */

#include "BLI_string_ref.hh"

#include "DNA_userdef_types.h"

namespace blender::bke::theme {

/**
 * The operating system's light/dark color-scheme preference, used to resolve
 * #UserPrefThemeChoice::System. Stored outside of #UserDef since it isn't a preference, so it
 * isn't saved or changed when the preferences are loaded.
 */
UserPrefThemeType system_type_get();
void system_type_set(UserPrefThemeType type);

/** Resolve #UserDef::active_theme_type, accounting for "System" mode. */
UserPrefThemeType resolve_active_type();

/** The #bTheme referenced by whichever of dark/light is currently active. */
const bTheme &active_get();

/**
 * Point the current active theme slot (see #resolve_active_type) to `theme`, which must be in
 * #UserDef::themes. This only changes the preferences, callers are responsible for necessary
 * updates and redraws.
 */
void active_set(bTheme &theme);

/**
 * Reset an already-loaded theme's values to the compiled-in baseline, keeping its `filepath`
 * and position in #UserDef::themes. Only meaningful for a theme whose values may have
 * diverged from a fresh load of its own `filepath` (e.g. live edits): callers still need to
 * load `filepath`'s own preset values back on top afterward, only implemented in Python, see
 * `_rna_xml.py`.
 */
void reset_theme(bTheme &theme);

/**
 * Find the #bTheme in #UserDef::themes backed by `filepath`, creating it if none exists yet.
 * This doesn't change which theme is active, see #active_set.
 *
 * A newly created theme has its values reset to the compiled-in baseline (see #reset_theme),
 * ready for the caller to overlay the preset's own values on top (loading the XML itself is
 * currently only implemented in Python, see `_rna_xml.py`).
 */
bTheme &ensure_theme(StringRefNull filepath);

/**
 * Remove `theme` from #UserDef::themes and free it. Must not be referenced by
 * #UserDef::active_theme_dark or #UserDef::active_theme_light.
 */
void remove_theme(bTheme &theme);

}  // namespace blender::bke::theme
