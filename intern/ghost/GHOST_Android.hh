/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup GHOST
 *
 * Android specific entry point integration, used by the Android creator entry point to hand the
 * GameActivity native app state over to GHOST before the GHOST system is created.
 */

#pragma once

struct android_app;

/**
 * Set the GameActivity native app state, must be called from `android_main()` before the GHOST
 * system is created.
 */
void GHOST_AndroidSetApp(android_app *app);
