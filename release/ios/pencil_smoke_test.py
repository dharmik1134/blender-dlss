# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Simulator-only Pencil integration test using the actual GHOST window and Blender events.

Set BLENDER_IOS_PENCIL_PROBE to the test dylib built by intern/ghost/test/ios.
The modal operator consumes the generated events so they do not edit the startup scene.
"""

import ctypes
import json
import os
from pathlib import Path
import traceback

import bpy


result_path = Path(os.environ["BLENDER_IOS_PENCIL_RESULT"])
state = {"step": 0, "finished": False}
result = {"status": "running", "checks": [], "native": [], "events": []}


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    result["checks"].append(message)


class PencilProbe(bpy.types.Operator):
    bl_idname = "wm.ios_pencil_probe"
    bl_label = "iPad Pencil Input Test"

    def invoke(self, context, event):
        context.window_manager.modal_handler_add(self)
        return {"RUNNING_MODAL"}

    def modal(self, context, event):
        if state["finished"]:
            return {"FINISHED"}
        if event.type in {"MOUSEMOVE", "INBETWEEN_MOUSEMOVE", "LEFTMOUSE", "TRACKPADPAN", "TRACKPADZOOM"}:
            result["events"].append({
                "step": state["step"], "type": event.type, "value": event.value,
                "tablet": event.is_tablet, "pressure": event.pressure,
                "tilt": tuple(event.tilt), "x": event.mouse_x, "y": event.mouse_y,
            })
            return {"RUNNING_MODAL"}
        return {"PASS_THROUGH"}


def finish(status):
    state["finished"] = True
    result["status"] = status
    result_path.write_text(json.dumps(result, indent=2) + "\n")
    print("IOS_PENCIL_INTEGRATION_" + status.upper(), flush=True)


def tick():
    try:
        step = state["step"]
        if step == 0:
            probe = ctypes.CDLL(os.environ["BLENDER_IOS_PENCIL_PROBE"])
            probe.ghost_ios_pencil_probe.argtypes = [ctypes.c_int]
            probe.ghost_ios_pencil_probe.restype = ctypes.c_char_p
            state["probe"] = probe
            bpy.utils.register_class(PencilProbe)
            window = bpy.context.window_manager.windows[0]
            area = next(area for area in window.screen.areas if area.type == "VIEW_3D")
            region = next(region for region in area.regions if region.type == "WINDOW")
            with bpy.context.temp_override(window=window, area=area, region=region):
                bpy.ops.wm.ios_pencil_probe("INVOKE_DEFAULT")
        if step <= 5:
            native = json.loads(state["probe"].ghost_ios_pencil_probe(step))
            check("error" not in native, "Native input step " + str(step))
            result["native"].append(native)
            active = step in {0, 1, 2, 4}
            check((native["tablet_active"] == 1) == active, "Tablet ownership at step " + str(step))
            check(native["finger_gestures"] > 0, "Finger gestures present at step " + str(step))
            check(native["enabled_finger_gestures"] == (0 if active else native["finger_gestures"]),
                  "Finger navigation ownership at step " + str(step))
            if step == 2:
                check(abs(native["pressure"] - 0.75) < 0.01, "Finger lift preserves Pencil pressure")
        else:
            events = result["events"]
            presses = [e for e in events if e["type"] == "LEFTMOUSE" and e["value"] == "PRESS"]
            releases = [e for e in events if e["type"] == "LEFTMOUSE" and e["value"] == "RELEASE"]
            check(len(presses) == 2 and len(releases) == 2, "Two strokes have balanced press/release events")
            check(all(e["tablet"] for e in presses + releases), "Blender receives stylus button events")
            check(abs(presses[0]["pressure"] - 0.25) < 0.02, "Initial pressure reaches Blender")
            check(abs(presses[0]["tilt"][0] - 0.5) < 0.02 and abs(presses[0]["tilt"][1]) < 0.02,
                  "Correct Pencil tilt reaches Blender")
            check(abs(presses[0]["x"] - result["native"][0]["expected_mouse_x"]) <= 1,
                  "Pencil coordinates use the drawable scale")
            pressures = [e["pressure"] for e in events if e["tablet"] and e["type"] in {
                "MOUSEMOVE", "INBETWEEN_MOUSEMOVE"}]
            check(all(any(abs(actual - expected) < 0.02 for actual in pressures)
                      for expected in (0.25, 0.5, 0.75)), "Coalesced pressure samples reach Blender")
            check(all(abs(e["pressure"]) < 0.01 for e in releases), "Cancel and reset release with zero pressure")
            check(not any(e["type"] in {"TRACKPADPAN", "TRACKPADZOOM"} for e in events),
                  "Pencil strokes produce no navigation events")
            finish("pass")
            return None
        state["step"] += 1
        return 1.0
    except Exception:
        result["error"] = traceback.format_exc()
        finish("fail")
        return None


result_path.write_text(json.dumps(result) + "\n")
bpy.context.preferences.view.show_splash = False
bpy.app.timers.register(tick, first_interval=3.0)
