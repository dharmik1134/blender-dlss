/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

namespace blender {
struct Collection;
struct Main;
struct Scene;
}  // namespace blender

namespace blender::draw::usd_direct {

/**
 * Kill all USD conversion jobs owned by the USDDirectSystem.
 * Safe to call multiple times or when no jobs are running.
 *
 * \param bmain: Main database (for accessing window manager)
 */
void kill_all_usd_conversion_jobs(Main *bmain);

/**
 * Handle a Collection importer's auto-update or display flag changing from RNA callbacks.
 * Every scene showing the source starts or stops watching the stage file accordingly. Does not
 * itself schedule a load.
 *
 * \param bmain: Main database (scenes that show the source)
 * \param collection: Collection whose importer changed
 */
void handle_collection_importer_auto_update_change(Main *bmain, Collection *collection);

/**
 * Handle a Collection importer's settings changing from RNA callbacks (file path, prim, purpose,
 * draw mode, disabled). Every scene showing the source kills and requests its jobs. Without the
 * USD Direct system (--background) the stage loads synchronously and the importer status is filled
 * in before returning.
 *
 * \param bmain: Main database (scenes that show the source)
 * \param collection: Collection whose importer changed
 */
void handle_usd_source_change(Main *bmain, Collection *collection);

/**
 * Drop the cached stage of a Collection source and reload it from disk: the prim search list is
 * rebuilt and every scene showing the source requests a fresh load.
 *
 * \param bmain: Main database (scenes that show the source)
 * \param collection: Collection whose importer is reloaded
 */
void handle_usd_source_reload(Main *bmain, Collection *collection);

/**
 * Release the USD Direct caches, records, pending requests and watches of a Scene being freed.
 *
 * \param bmain: Main database (for accessing window manager)
 * \param scene: Scene being freed
 */
void handle_usd_scene_free(Main *bmain, Scene *scene);

}  // namespace blender::draw::usd_direct
