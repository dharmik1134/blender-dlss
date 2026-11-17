# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Simulator UIKit-to-Blender pointer/keyboard/trackpad and user Keymap regression test.

BLENDER_IOS_INPUT_PROBE is the simulator-only dylib built in intern/ghost/test/ios.
BLENDER_IOS_INPUT_RESULT is a writable result path. Start with --factory-startup;
the temporary user Keymap item is removed and preferences are never saved.
"""

import ctypes
import json
import os
from pathlib import Path
import traceback

import bpy
from mathutils import Quaternion, Vector

result_path = Path(os.environ["BLENDER_IOS_INPUT_RESULT"])
result = {"status": "running", "checks": [], "native": [], "events": [], "cursors": {},
          "navigation": []}
state = {"step": 0, "finished": False, "keymap_hits": 0,
         "mouse_keymap_hits": 0, "double_click_hits": 0}


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    result["checks"].append(message)


class UserKeymapTarget(bpy.types.Operator):
    bl_idname = "wm.ios_user_keymap_target"
    bl_label = "iPad User Keymap Test Target"

    def execute(self, context):
        counter = {25: "mouse_keymap_hits", 27: "double_click_hits"}.get(
            state["event_step"], "keymap_hits")
        state[counter] += 1
        return {"FINISHED"}


class InputProbe(bpy.types.Operator):
    bl_idname = "wm.ios_input_probe"
    bl_label = "iPad Input Test"

    def invoke(self, context, event):
        context.window_manager.modal_handler_add(self)
        return {"RUNNING_MODAL"}

    def modal(self, context, event):
        if state["finished"]:
            return {"FINISHED"}
        if event.type != "TIMER":
            result["events"].append({
                "step": state["event_step"], "type": event.type, "value": event.value,
                "repeat": event.is_repeat, "unicode": event.unicode,
                "shift": event.shift, "ctrl": event.ctrl, "alt": event.alt, "oskey": event.oskey,
                "tablet": event.is_tablet, "x": event.mouse_x, "y": event.mouse_y,
                "prev_x": event.mouse_prev_x, "prev_y": event.mouse_prev_y,
            })
        # Pass only the inputs under test to Blender's real Keymap handlers.
        if state["event_step"] == 14 and event.type == "F8":
            return {"PASS_THROUGH"}
        if state["event_step"] in {25, 27} and event.type == "RIGHTMOUSE":
            return {"PASS_THROUGH"}
        if 28 <= state["event_step"] < 44 and event.type == "TRACKPADPAN":
            return {"PASS_THROUGH"}
        return {"RUNNING_MODAL"}


def finish(status):
    state["finished"] = True
    try:
        # Keymap updates can replace RNA wrappers. Reacquire the current items for cleanup.
        keymap = bpy.context.window_manager.keyconfigs.user.keymaps.get("Window")
        if keymap:
            for item in list(keymap.keymap_items):
                if item.idname == UserKeymapTarget.bl_idname:
                    keymap.keymap_items.remove(item)
        if "window" in state:
            state["window"].cursor_set("DEFAULT")
        if "navigation_initial" in state:
            restore_navigation()
    except Exception:
        result["cleanup_error"] = traceback.format_exc()
        status = "fail"
    result["status"] = status
    result["keymap_hits"] = state["keymap_hits"]
    result["mouse_keymap_hits"] = state["mouse_keymap_hits"]
    result["double_click_hits"] = state["double_click_hits"]
    result_path.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n")
    print("IOS_INPUT_INTEGRATION_" + status.upper(), flush=True)


def verify_events():
    events = result["events"]
    def select(step, event_type=None, value=None):
        return [e for e in events if e["step"] == step and
                (event_type is None or e["type"] == event_type) and
                (value is None or e["value"] == value)]

    check(any(e["type"] in {"MOUSEMOVE", "INBETWEEN_MOUSEMOVE"} and
              abs(e["x"] - result["native"][0]["expected_x"]) <= 1 for e in select(0)),
          "Pointer position reaches Blender in drawable coordinates")
    check(all(not e["tablet"] for e in events), "Mouse and trackpad never acquire Pencil pressure")
    check(select(1, "RIGHT_SHIFT", "PRESS") and select(1, "LEFT_SHIFT", "PRESS"),
          "Physical left and right Shift remain distinct")
    check(select(2, "LEFT_SHIFT", "RELEASE") and
          all(e["shift"] for e in select(2, "B")), "Releasing one Shift preserves the other side")
    check(select(3, "RIGHT_SHIFT", "RELEASE"), "Final Shift release reaches Blender")
    z = select(3, "Z") + select(4, "Z")
    check(len([e for e in z if e["value"] == "PRESS"]) == 2 and
          len([e for e in z if e["value"] == "RELEASE"]) == 1,
          "Layout mapping and press-time key identity keep QWERTZ press/release balanced")
    check(any(e["repeat"] for e in z), "Repeated hardware presses retain Blender's repeat flag")
    check(select(4, "RIGHT_CTRL", "PRESS") and select(4, "RIGHT_ALT", "PRESS"),
          "Right Control and Option preserve physical key identity")
    check(all(not e["unicode"] for e in select(4, "X") + select(4, "C")),
          "Control and Command shortcuts do not insert printable text")
    check(any(e["unicode"] == "é" and e["alt"] for e in select(4, "E")),
          "Option-produced UTF-8 characters reach Blender")
    check(any(e["unicode"] == "中" for e in select(5, "A")), "Unicode key text is not truncated")
    for event_type in ("ESC", "TAB", "LEFT_ARROW", "F1", "NUMPAD_1", "NUMPAD_ENTER"):
        check(select(5, event_type, "PRESS") and select(5, event_type, "RELEASE"),
              event_type + " has a balanced hardware key sequence")
    for event_type in ("LEFTMOUSE", "RIGHTMOUSE", "MIDDLEMOUSE", "BUTTON4MOUSE", "BUTTON5MOUSE"):
        check(len(select(6, event_type, "PRESS")) == 1 and
              len(select(6, event_type, "RELEASE") + select(7, event_type, "RELEASE")) == 1,
              event_type + " handles simultaneous buttons and cancellation")
    check(select(8, "RIGHTMOUSE", "RELEASE") and not select(8, "RIGHT_CTRL", "RELEASE"),
          "Mouse disconnection releases its drag while preserving keyboard ownership")
    check(select(9, "RIGHT_CTRL", "RELEASE") and select(9, "G", "RELEASE"),
          "Keyboard reset releases both held shortcuts and modifiers")
    check(len(select(10, "TRACKPADPAN")) >= 2,
          "Continuous scrolling retains fractional motion and the terminal delta")
    check(any(e["type"].startswith("WHEEL") for e in select(10)),
          "Discrete wheels use Blender wheel events")
    check(select(11, "TRACKPADZOOM") and select(11, "MOUSEROTATE"),
          "Indirect pinch and rotation work with zero on-screen touches")
    check(select(12, "TRACKPADPAN") and select(12, "TRACKPADZOOM") and select(12, "MOUSEROTATE"),
          "Invalid gesture samples cannot poison the next valid gesture")
    check(select(13, "LEFTMOUSE", "RELEASE") and select(13, "P", "RELEASE") and
          select(13, "LEFT_SHIFT", "RELEASE"), "Window reset leaves no held mouse or keyboard input")
    check(state["keymap_hits"] == 1, "A shortcut in keyconfigs.user executes through Blender's Keymap")
    native = result["native"][16]
    check(native["native_text_focus"] and native["native_key_pass_through"],
          "Native text composition keeps keyboard focus instead of triggering Blender shortcuts")
    check(native["empty_text"] == "", "Deleting all native text returns an empty string")
    check(native["committed_text"] == "组合输入 é 123",
          "Committed UTF-8 text survives hiding the field and draining its autorelease pool")
    def mouse_sequence(step):
        return [(e["type"], "PRESS" if e["value"] == "DOUBLE_CLICK" else e["value"])
                for e in select(step) if e["type"] in {
                    "LEFTMOUSE", "RIGHTMOUSE", "MIDDLEMOUSE", "BUTTON4MOUSE", "BUTTON5MOUSE"}]

    check(mouse_sequence(17) == [(button, value) for button in (
              "LEFTMOUSE", "RIGHTMOUSE", "MIDDLEMOUSE", "BUTTON4MOUSE", "BUTTON5MOUSE")
              for value in ("PRESS", "RELEASE")],
          "All five buttons release when iPadOS reports the released button in the event mask")
    check(mouse_sequence(18) == [("RIGHTMOUSE", value) for value in (
              "PRESS", "RELEASE", "PRESS", "RELEASE")],
          "A right-button drag followed by another click stays balanced without left clicks")
    drag = result["native"][18]
    check(all(abs(e["x"] - drag["drag_x"]) <= 2 and abs(e["y"] - drag["drag_y"]) <= 2
              for e in select(18, "RIGHTMOUSE", "RELEASE")),
          "Right-button release uses the final drag position at drawable scale")
    check(mouse_sequence(19) == [("LEFTMOUSE", "PRESS"), ("RIGHTMOUSE", "PRESS"),
                                 ("RIGHTMOUSE", "RELEASE"), ("LEFTMOUSE", "RELEASE")],
          "Releasing the secondary button preserves an independently held primary-button drag")
    check(mouse_sequence(20) == [("RIGHTMOUSE", value) for value in (
              "PRESS", "RELEASE", "PRESS", "RELEASE")],
          "Late movement cannot resurrect a cancelled drag and the next right click still works")
    check(not mouse_sequence(21) and result["native"][21]["native_control_owns_touch"],
          "Native controls keep their mouse clicks and ancestor canvas gestures ignore them")
    routing = result["native"][22]
    check(routing["trackpad_transform_routing"] and routing["finger_pinch_routing"],
          "Touchless trackpad transforms and direct finger pinches use separate recognizers")
    check(routing["scroll_routing"] and routing["wheel_hover_simultaneous"],
          "Mouse-wheel and trackpad scrolling remain compatible with pointer hover")
    check(mouse_sequence(23) == [("MIDDLEMOUSE", "PRESS"), ("MIDDLEMOUSE", "RELEASE")],
          "Window reset releases middle-button dragging and ignores stale continuation events")
    check(mouse_sequence(24) == [("RIGHTMOUSE", "PRESS"), ("RIGHTMOUSE", "RELEASE")] and
          all(e["ctrl"] and e["shift"] for e in select(24, "RIGHTMOUSE")),
          "Modified right clicks preserve Control and Shift on both press and release")
    check(state["mouse_keymap_hits"] == 1,
          "A custom right-click binding executes once through Blender's real user Keymap")
    # Modal callbacks convert double clicks to presses and may run again for the press fallback.
    # Count the real DOUBLE_CLICK binding, not those repeated modal dispatches.
    check(len(select(27, "RIGHTMOUSE", "RELEASE")) == 2 and state["double_click_hits"] == 1,
          "Two successive right clicks execute a user DOUBLE_CLICK binding exactly once")


def navigation_snapshot():
    view = state["navigation_view"]
    return {"rotation": list(view.view_rotation), "location": list(view.view_location),
            "distance": view.view_distance}


def restore_navigation():
    view = state["navigation_view"]
    initial = state["navigation_initial"]
    view.view_rotation = initial["rotation"]
    view.view_location = initial["location"]
    view.view_distance = initial["distance"]


def verify_navigation():
    initial = state["navigation_initial"]
    for index in range(0, 16, 2):
        direct, trackpad = result["navigation"][index:index + 2]
        direction = ("right", "left", "down", "up")[(index // 2) % 4]
        if index < 8:
            rotation = Quaternion(direct["rotation"])
            check(rotation.rotation_difference(Quaternion(initial["rotation"])).angle > 0.001,
                  "Direct two-finger " + direction + " actually orbits the 3D view")
            check(rotation.rotation_difference(Quaternion(trackpad["rotation"])).angle < 0.001,
                  "Trackpad " + direction + " orbits in the same direction as direct touch")
        else:
            location = Vector(direct["location"])
            check((location - Vector(initial["location"])).length > 0.001,
                  "Shift + direct two-finger " + direction + " actually pans the 3D view")
            check((location - Vector(trackpad["location"])).length < 0.0001,
                  "Shift + trackpad " + direction + " pans in the same direction as direct touch")


def tick():
    try:
        step = state["step"]
        state["event_step"] = step
        result["step"] = step
        result_path.write_text(json.dumps(result, ensure_ascii=False) + "\n")
        if step == 0:
            probe = ctypes.CDLL(os.environ["BLENDER_IOS_INPUT_PROBE"])
            probe.ghost_ios_input_probe.argtypes = [ctypes.c_int]
            probe.ghost_ios_input_probe.restype = ctypes.c_char_p
            state["probe"] = probe
            bpy.utils.register_class(UserKeymapTarget)
            bpy.utils.register_class(InputProbe)
            window = bpy.context.window_manager.windows[0]
            state["window"] = window
            keymap = bpy.context.window_manager.keyconfigs.user.keymaps["Window"]
            keymap.keymap_items.new(UserKeymapTarget.bl_idname, "F8", "PRESS",
                                   ctrl=True, shift=True)
            area = next(a for a in window.screen.areas if a.type == "VIEW_3D")
            region = next(r for r in area.regions if r.type == "WINDOW")
            with bpy.context.temp_override(window=window, area=area, region=region):
                bpy.ops.wm.ios_input_probe("INVOKE_DEFAULT")
        if step == 25:
            keymap = bpy.context.window_manager.keyconfigs.user.keymaps["Window"]
            keymap.keymap_items.new(
                UserKeymapTarget.bl_idname, "RIGHTMOUSE", "PRESS", ctrl=True, alt=True)
        if step == 27:
            keymap = bpy.context.window_manager.keyconfigs.user.keymaps["Window"]
            for item in list(keymap.keymap_items):
                if item.idname == UserKeymapTarget.bl_idname and item.type == "RIGHTMOUSE":
                    keymap.keymap_items.remove(item)
            keymap.keymap_items.new(UserKeymapTarget.bl_idname, "RIGHTMOUSE", "DOUBLE_CLICK",
                                   ctrl=True, alt=True)
        if step <= 27:
            native = json.loads(state["probe"].ghost_ios_input_probe(step))
            check("error" not in native, "Native input step " + str(step))
            result["native"].append(native)
        elif step <= 44:
            if step == 28:
                area = next(a for a in state["window"].screen.areas if a.type == "VIEW_3D")
                state["navigation_view"] = area.spaces.active.region_3d
                state["navigation_initial"] = navigation_snapshot()
            else:
                result["navigation"].append(navigation_snapshot())
            restore_navigation()
            if step < 44:
                native = json.loads(state["probe"].ghost_ios_input_probe(200 + step - 28))
                check("error" not in native, "Navigation direction step " + str(step - 28))
            else:
                verify_navigation()
        elif step == 45:
            verify_events()
            for cursor in ("DEFAULT", "TEXT", "CROSSHAIR", "HAND", "SCROLL_XY", "SCROLL_X",
                           "SCROLL_Y", "EYEDROPPER", "KNIFE", "MOVE_X", "MOVE_Y", "WAIT"):
                state["window"].cursor_set(cursor)
                native = json.loads(state["probe"].ghost_ios_input_probe(100))
                result["cursors"][cursor] = native
                if cursor in {"DEFAULT", "TEXT"}:
                    check(native["cursor_hidden"], cursor + " uses its native pointer without a duplicate")
                else:
                    check(not native["cursor_hidden"] and native["cursor_width"] > 0,
                          cursor + " displays Blender's custom artwork")
            custom = [v["cursor_hash"] for k, v in result["cursors"].items() if k not in {"DEFAULT", "TEXT"}]
            check(len(set(custom)) >= 8, "Tool and resize cursor styles have distinct artwork")
            native = json.loads(state["probe"].ghost_ios_input_probe(101))
            check(native["cursor_hidden"], "Pencil hover hides a stationary hardware cursor overlay")
            finish("pass")
            return None
        state["step"] += 1
        return 0.35
    except Exception:
        result["error"] = traceback.format_exc()
        finish("fail")
        return None


result_path.write_text(json.dumps(result) + "\n")
bpy.context.preferences.view.show_splash = False
bpy.app.timers.register(tick, first_interval=3.0)
