# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Exercise interactive render jobs, not synchronous Python renders.

BLENDER_IOS_BACKGROUND_MODE=cancel waits for the host to background and restore the app.
Use that mode on a simulator/device without a GPU grant. The default mode renders an
image and a stepped animation in the foreground. Actual background GPU execution
requires a compatible physical iPad and a provisioned GPU entitlement.
"""

import json
import os
from pathlib import Path
import tempfile
import time
import traceback

import bpy
from _bpy import _ios

result_path = Path(os.environ.get(
    "BLENDER_IOS_BACKGROUND_RESULT",
    str(Path(tempfile.gettempdir()) / "blender-background-result.json"),
))
output = result_path.parent / "background-render-output"
output.mkdir(parents=True, exist_ok=True)
cancel_mode = os.environ.get("BLENDER_IOS_BACKGROUND_MODE") == "cancel"
results = {"status": "running", "checks": [], "snapshots": []}
phase = "start"
deadline = time.monotonic() + 180


def check(condition, name):
    if not condition:
        raise AssertionError(name)
    results["checks"].append(name)
    print("IOS_BACKGROUND_CHECK:", name, flush=True)


def save(status="running"):
    results.update(status=status, phase=phase)
    result_path.write_text(json.dumps(results, indent=2) + "\n")


def png_exists(name):
    path = output / name
    return path.exists() and path.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"


def invoke(*, animation=False, slow=False):
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 4096 if slow else 4
    scene.cycles.use_adaptive_sampling = False
    scene.cycles.use_denoising = False
    scene.render.resolution_x = scene.render.resolution_y = 1024 if slow else 64
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"
    scene.render.filepath = str(output / ("frame_" if animation else "image.png"))
    scene.frame_start, scene.frame_end, scene.frame_step = 1, 3, 2
    scene.frame_set(1)
    check(bpy.ops.render.render("INVOKE_DEFAULT", animation=animation,
                                write_still=not animation and not slow) == {"RUNNING_MODAL"},
          "Interactive render starts through the window-manager worker")
    results["snapshots"].append(_ios.background_status())


def tick():
    global phase
    try:
        check_timeout = time.monotonic() < deadline
        if not check_timeout:
            raise TimeoutError("Render or app background/foreground transition timed out")
        status = _ios.background_status()
        busy = bpy.app.is_job_running("RENDER")
        if phase == "start":
            check(status["supported"] and status["foreground"],
                  "Continued-render service is available in the active iPadOS 26+ app")
            check(not status["running"], "No background task is created just by opening Blender")
            bpy.context.preferences.view.render_display_type = "NONE"
            invoke(slow=cancel_mode)
            phase = "waiting_for_background" if cancel_mode else "image"
        elif phase == "waiting_for_background":
            if not status["running"]:
                check(status["cancelled"], "Backgrounding without a grant cancels the render worker")
                check("Background" in status["message"], "Cancellation retains the system explanation")
                results["snapshots"].append(status)
                phase = "cancel_cleanup"
        elif phase == "cancel_cleanup":
            if not busy:
                check(status["foreground"], "The app returns to its foreground UI after cancellation")
                invoke()
                phase = "recovery"
        elif phase in {"image", "animation", "recovery"}:
            if not busy:
                check(status["state"] == "completed" and status["progress"] == 1.0,
                      "Worker completion closes its system task and reports full progress")
                check(not status["running"] and not status["cancelled"],
                      "Finished render releases the background-task owner")
                results["snapshots"].append(status)
                if phase == "animation":
                    check(png_exists("frame_0001.png") and png_exists("frame_0003.png"),
                          "Stepped animation writes both requested frames")
                    save("pass")
                    return None
                check(png_exists("image.png"), "Image render writes a valid PNG")
                if phase == "recovery":
                    check(True, "A fresh foreground render succeeds after background cancellation")
                    save("pass")
                    return None
                invoke(animation=True)
                phase = "animation"
        save()
        return 0.25
    except Exception:
        results["error"] = traceback.format_exc()
        save("fail")
        print(results["error"], flush=True)
        return None


bpy.context.preferences.view.show_splash = False
save()
bpy.app.timers.register(tick, first_interval=3.0)
