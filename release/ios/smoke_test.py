# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Run with --factory-startup --python smoke_test.py in the iPad application.

Exercise the running window loop, Python native modules and secondary windows.
Write a JSON result to BLENDER_IOS_SMOKE_RESULT (or the application temp directory).
The app stays open for screenshot and background/foreground checks.
"""

import json
import os
from pathlib import Path
import tempfile
import traceback

import bpy


result_path = Path(os.environ.get(
    "BLENDER_IOS_SMOKE_RESULT",
    str(Path(tempfile.gettempdir()) / "blender-ios-smoke-result.json"),
))
state = {"step": 0}
results = {"status": "running", "version": bpy.app.version_string, "checks": []}


def check(condition, name):
    if not condition:
        raise AssertionError(name)
    results["checks"].append(name)
    print("IOS_SMOKE_CHECK:", name, flush=True)


def write_result(status):
    results["status"] = status
    result_path.write_text(json.dumps(results, indent=2) + "\n")
    print("IOS_SMOKE_" + status.upper() + ":", str(result_path), flush=True)


def tick():
    try:
        windows = bpy.context.window_manager.windows
        step = state["step"]
        if step == 0:
            import gpu
            import mathutils
            import numpy as np

            check(len(windows) == 1, "Factory startup has one window")
            check(gpu.platform.backend_type_get() == "METAL", "Metal GPU backend active")
            check(np.array_equal(np.eye(3) @ np.arange(3), np.arange(3)), "NumPy native operation")
            check(mathutils.Vector((3, 4, 0)).length == 5, "mathutils native operation")
            cube = bpy.data.objects.get("Cube")
            check(cube is not None, "Startup scene loaded")
            cube.rotation_euler.z += 0.25
            state["main_window"] = windows[0]
            state["area"] = next(area for area in windows[0].screen.areas if area.type == "VIEW_3D")
            state["area"].tag_redraw()
        elif step == 1:
            bpy.ops.wm.window_new()
            check(len(windows) == 2, "Secondary window created")
            state["extra_window"] = next(window for window in windows if window != state["main_window"])
        elif step == 2:
            with bpy.context.temp_override(window=state["extra_window"]):
                bpy.ops.wm.window_close()
        elif step == 3:
            check(len(windows) == 1, "Secondary window closed")
            check(windows[0] == state["main_window"], "Primary window preserved")
            state["area"].type = "CONSOLE"
        elif step == 4:
            check(state["area"].type == "CONSOLE", "Editor switch to Python console")
            state["area"].type = "VIEW_3D"
            state["area"].tag_redraw()
        elif step == 5:
            check(state["area"].type == "VIEW_3D", "Viewport restored")
            write_result("pass")
            return None
        state["step"] += 1
        return 2.0
    except Exception:
        results["error"] = traceback.format_exc()
        write_result("fail")
        return None


print("IOS_SMOKE_START:", bpy.app.version_string, flush=True)
write_result("running")
bpy.context.preferences.view.show_splash = False
bpy.app.timers.register(tick, first_interval=3.0)
