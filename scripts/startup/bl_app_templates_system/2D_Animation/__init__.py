# SPDX-FileCopyrightText: 2020-2023 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Initialization script for 2D Animation template

import bpy
from bpy.app.handlers import persistent

# Activating a brush asset needs a drawn window and a paint mode, which only
# exist after the first redraw, so the activation is retried from a timer.
DEFAULT_BRUSH_ASSET = "brushes/essentials_brushes-gp_draw.blend/Brush/Ink Pen"
DEFAULT_BRUSH_RETRY_INTERVAL = 0.05
DEFAULT_BRUSH_RETRY_COUNT = 100


def make_default_brush_timer(screen_name):
    remaining = DEFAULT_BRUSH_RETRY_COUNT

    def timer():
        nonlocal remaining
        for window in bpy.context.window_manager.windows:
            if window.screen.name != screen_name:
                continue
            area = next((a for a in window.screen.areas if a.type == 'VIEW_3D'), None)
            region = next((r for r in area.regions if r.type == 'WINDOW'), None) if area else None
            if region is None:
                break
            with bpy.context.temp_override(window=window, area=area, region=region):
                try:
                    result = bpy.ops.brush.asset_activate(
                        asset_library_type='ESSENTIALS',
                        relative_asset_identifier=DEFAULT_BRUSH_ASSET,
                    )
                except RuntimeError:
                    break
            if result == {'FINISHED'}:
                return None
            break
        # Window or paint mode not ready yet, retry shortly.
        remaining -= 1
        return DEFAULT_BRUSH_RETRY_INTERVAL if remaining > 0 else None

    return timer


def update_factory_startup_screens():
    # 2D Animation.
    screen = bpy.data.screens["2D Animation"]
    for area in screen.areas:
        if area.type == 'PROPERTIES':
            # Set Tool settings as default in properties panel.
            space = area.spaces.active
            space.context = 'TOOL'
        elif area.type == 'DOPESHEET_EDITOR':
            # Open sidebar in Dope-sheet.
            space = area.spaces.active
            space.show_region_ui = True

    # 2D Full Canvas.
    screen = bpy.data.screens["2D Full Canvas"]
    for area in screen.areas:
        if area.type == 'VIEW_3D':
            space = area.spaces.active
            space.shading.type = 'MATERIAL'
            space.shading.use_scene_world = True


def update_factory_startup_scenes():
    for scene in bpy.data.scenes:
        scene.tool_settings.use_keyframe_insert_auto = True
        scene.tool_settings.gpencil_sculpt.use_scale_thickness = True


def update_factory_startup_grease_pencils():
    for grease_pencil in bpy.data.grease_pencils:
        grease_pencil.onion_keyframe_type = 'ALL'


def update_factory_startup_brush():
    # Use the Ink Pen as the default brush: full opacity regardless of pen
    # pressure, while the size still follows pressure.
    bpy.app.timers.register(
        make_default_brush_timer("2D Animation"),
        first_interval=DEFAULT_BRUSH_RETRY_INTERVAL,
    )


@persistent
def load_handler(_):
    update_factory_startup_screens()
    update_factory_startup_scenes()
    update_factory_startup_grease_pencils()
    update_factory_startup_brush()


def register():
    bpy.app.handlers.load_factory_startup_post.append(load_handler)


def unregister():
    bpy.app.handlers.load_factory_startup_post.remove(load_handler)
