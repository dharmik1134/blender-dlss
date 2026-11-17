# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Run in the full iPad simulator app with --factory-startup --python this_file.

BLENDER_IOS_FILE_PROBE points to the simulator-only document delegate helper.
BLENDER_IOS_FILE_RESULT names the result JSON, and BLENDER_IOS_FILE_PHASE is
select (default) or restore. Restart the app between phases. Native tests cover
external scopes separately; this integration uses files in the app's sandbox.
"""

import ctypes
import hashlib
import json
import os
from pathlib import Path
import time
import traceback

import bpy
from _bpy import _ios


phase = os.environ.get("BLENDER_IOS_FILE_PHASE", "select")
documents = Path.home() / "Documents"
project = documents / "Files Integration 项目"
result_path = Path(os.environ.get("BLENDER_IOS_FILE_RESULT", str(documents / f"filesystem-{phase}.json")))
checks = []
state = {"step": 0, "started": time.monotonic()}
probe = ctypes.CDLL(os.environ["BLENDER_IOS_FILE_PROBE"])
probe.ghost_ios_document_pick.argtypes = [ctypes.c_char_p]
probe.ghost_ios_document_pick.restype = ctypes.c_int
probe.ghost_ios_document_open.argtypes = [ctypes.c_char_p]
probe.ghost_ios_document_open.restype = ctypes.c_int


def require(value, name):
    if not value:
        raise AssertionError(name)
    checks.append(name)


def report(error=None):
    result_path.write_text(json.dumps({
        "status": "fail" if error else "pass", "phase": phase, "checks": checks,
        "error": error, "project": str(project),
    }, indent=2, ensure_ascii=False))
    print("BLENDER_IOS_FILESYSTEM_TEST", phase, "FAIL" if error else "PASS", len(checks), flush=True)


def override():
    area = state["area"]
    return bpy.context.temp_override(window=state["window"], area=area,
                                     region=next(region for region in area.regions if region.type == 'WINDOW'))


def selected_names():
    with override():
        bpy.ops.file.select_all(action='SELECT')
        return {entry.name for entry in bpy.context.selected_files}


def deliver(path, name):
    # UIKit presentation is asynchronous and can take longer under parallel build load.
    if probe.ghost_ios_document_pick(os.fsencode(path) if path is not None else None) != 1:
        return False
    require(True, name)
    return True


def begin(mode):
    with override():
        require(bpy.ops.file.ios_picker(mode=mode) == {'RUNNING_MODAL'}, f"{mode} starts a native picker operator")


def tick():
    try:
        if time.monotonic() - state["started"] > 100:
            raise RuntimeError(f"Timed out at step {state['step']}")
        step = state["step"]
        if step == 0:
            require(hasattr(bpy.types, "FILEBROWSER_PT_ios_files"), "iPad Files panel is registered")
            require(bpy.ops.file.ios_picker.get_rna_type().identifier == "FILE_OT_ios_picker",
                    "Native picker operator is registered")
            project.mkdir(exist_ok=True)
            (project / "Textures").mkdir(exist_ok=True)
            (project / "visible.txt").write_text("root fixture")
            (project / "Textures" / "texture.txt").write_text("nested fixture")
            state["window"] = bpy.context.window_manager.windows[0]
            state["area"] = max(state["window"].screen.areas, key=lambda area: area.width * area.height)
            state["area"].type = 'FILE_BROWSER'
            state["step"] = 1
            return 1.0
        space = state["area"].spaces.active
        params = space.params
        if params is None:
            return 0.2
        if step == 1:
            params.use_filter = False
            if phase == "restore":
                bookmarks = [item for item in _ios.bookmarks() if item['path'] == str(project)]
                require(len(bookmarks) == 1 and bookmarks[0]['available'], "App restart restores the saved directory bookmark")
                state["bookmark"] = bookmarks[0]
                with override():
                    require(bpy.ops.file.ios_bookmark(identifier=bookmarks[0]['id']) == {'FINISHED'},
                            "Restored bookmark navigates the file browser")
                state["step"] = 20
                return 1.5
            for item in _ios.bookmarks():
                if item['path'].startswith(str(project)):
                    _ios.bookmark_forget(item['id'])
            params.filename = "keep-name.blend"
            begin('FOLDER')
            state["step"] = 2
            return float(os.environ.get("BLENDER_IOS_FILE_PICKER_DELAY", "1.5"))
        if step == 2:
            if not deliver(project, "The real UIKit picker delegate receives the selected directory"):
                return 0.2
            state["step"] = 3
            return 1.5
        if step == 3:
            if Path(os.fsdecode(params.directory)) != project:
                return 0.2
            require(params.filename == "keep-name.blend", "Authorizing a folder preserves the Save As filename")
            state["bookmark"] = next(item for item in _ios.bookmarks() if item['path'] == str(project))
            require(state["bookmark"]['directory'] and state["bookmark"]['available'],
                    "Picker completion records an available directory bookmark")
            require(any(Path(item.path) == project for item in space.system_bookmarks),
                    "Authorized folder appears in Blender's System sidebar")
            require("visible.txt" in selected_names(), "Blender enumerates files in the authorized folder")
            from bl_operators.ios import select_path
            with override():
                select_path(bpy.context, str(project / "Textures"), directory=True)
            state["step"] = 4
            return 1.5
        if step == 4:
            require("texture.txt" in selected_names(), "Blender browses nested directories under the folder grant")
            with override():
                require(bpy.ops.file.ios_bookmark(identifier=state["bookmark"]['id']) == {'FINISHED'},
                        "Clicking an authorized bookmark returns to its folder")
            begin('IMPORT')
            state["step"] = 5
            return 1.5
        if step == 5:
            if not deliver(project / "visible.txt", "Native file picker returns the selected file"):
                return 0.2
            state["step"] = 6
            return 1.5
        if step == 6:
            if params.filename != "visible.txt":
                return 0.2
            require("Imports" in Path(os.fsdecode(params.directory)).parts,
                    "Single-file selection imports even when its source folder is authorized")
            require(all(item['directory'] for item in _ios.bookmarks()),
                    "Only directory permissions are retained")
            state["before_cancel"] = (bytes(params.directory), params.filename, len(_ios.bookmarks()))
            begin('IMPORT')
            state["step"] = 7
            return 1.5
        if step == 7:
            if not deliver(None, "Native cancellation reaches the picker delegate"):
                return 0.2
            state["step"] = 8
            return 1.5
        if step == 8:
            require(state["before_cancel"] == (bytes(params.directory), params.filename, len(_ios.bookmarks())),
                    "Cancelling Files preserves browser selection and saved permissions")
            begin('IMPORT')
            state["step"] = 9
            return 1.5
        if step == 9:
            if not deliver(project / "visible.txt", "Import delivers the provider's local copy"):
                return 0.2
            state["step"] = 10
            return 1.5
        if step == 10:
            imported = Path(os.fsdecode(params.directory)) / params.filename
            if "Imports" not in imported.parts:
                return 0.2
            require(imported.exists() and imported.read_text() == "root fixture", "Imported file is durable in Documents/Imports")
            require((project / "visible.txt").exists(), "Import leaves its source unchanged")
            require(len(_ios.bookmarks()) == state["before_cancel"][2], "Import copy does not create an external permission")
            state["imported"] = str(imported)
            begin('EXPORT')
            state["step"] = 11
            return 1.5
        if step == 11:
            # Cancellation validates export lifecycle without pretending the test delegate is a provider.
            if not deliver(None, "Export can be cancelled in native Files"):
                return 0.2
            state["step"] = 12
            return 1.5
        if step == 12:
            require(Path(state["imported"]).exists(), "Cancelling export keeps the local source")
            bpy.context.preferences.filepaths.file_preview_type = 'NONE'
            bpy.context.scene["ios_file_marker"] = "saved in authorized folder"
            filepath = str(project / "roundtrip.blend")
            with override():
                require(bpy.ops.wm.save_as_mainfile(filepath=filepath, check_existing=False, copy=True) == {'FINISHED'},
                        "Blender saves a blend file inside the chosen folder")
            require(Path(filepath).is_file(), "Saved blend file exists")
            state["filepath"] = filepath
            state["step"] = 13
            return 0.5
        if step == 13:
            # Keep the timer alive across loading the just-written fixture.
            bpy.context.scene["ios_file_marker"] = "changed"
            require(bpy.ops.wm.open_mainfile(filepath=state["filepath"], load_ui=False, use_scripts=False) == {'FINISHED'},
                    "Blender opens the saved blend through the iOS read path")
            require(bpy.context.scene["ios_file_marker"] == "saved in authorized folder", "Blend contents round-trip correctly")
            with override():
                bpy.ops.file.ios_bookmark(identifier=state["bookmark"]['id'])
            bpy.context.preferences.filepaths.save_version = 1
            bpy.context.scene["ios_file_marker"] = "edited in place"
            require(bpy.ops.wm.save_mainfile() == {'FINISHED'}, "Save writes the authorized original in place")
            require(bpy.data.filepath == state['filepath'] and Path(state['filepath'] + '1').is_file(),
                    "In-place save keeps its path and creates a sibling blend1 backup")
            state['source_hash'] = hashlib.sha256(Path(state['filepath']).read_bytes()).hexdigest()
            require(probe.ghost_ios_document_open(os.fsencode(state['filepath'])) == 1,
                    "A single-file URL is delivered to the public scene delegate")
            state['step'] = 14
            return 0.5
        if step == 14:
            if bpy.data.filepath == state['filepath']:
                return 0.2
            require('Imports' in Path(bpy.data.filepath).parts,
                    "Scene URL opening imports even inside an authorized folder")
            local = bpy.data.filepath
            bpy.context.scene['ios_file_marker'] = 'edited imported copy'
            require(bpy.ops.wm.save_mainfile() == {'FINISHED'} and bpy.data.filepath == local,
                    "Ordinary Save continues editing the imported local copy")
            require(hashlib.sha256(Path(state['filepath']).read_bytes()).hexdigest() == state['source_hash'],
                    "Saving the imported blend leaves the original byte-for-byte unchanged")
            report()
            return None
        if step == 20:
            require(Path(os.fsdecode(params.directory)) == project, "Restored folder path reaches the file browser")
            require("visible.txt" in selected_names(), "Restored folder contents are enumerated after app restart")
            require(any(Path(item.path) == project for item in space.system_bookmarks),
                    "Restored directory is listed in the System sidebar")
            with override():
                require(bpy.ops.file.ios_bookmark_refresh() == {'FINISHED'}, "Refresh Permissions retries the persistent store")
                require(bpy.ops.file.ios_bookmark_forget(identifier=state["bookmark"]['id']) == {'FINISHED'},
                        "Forget Permission removes a folder bookmark from Blender")
            require(not any(item['id'] == state["bookmark"]['id'] for item in _ios.bookmarks()),
                    "Forgotten folder is no longer in saved grants")
            require((project / "visible.txt").exists(), "Removing a bookmark keeps user files")
            require(not any(Path(item.path) == project for item in space.system_bookmarks),
                    "Forgotten directory is removed from the System sidebar")
            # Restore only this disposable test grant to leave a visible, useful validation screen.
            begin('FOLDER')
            state["step"] = 21
            return 1.5
        if step == 21:
            if not deliver(project, "A forgotten folder can be selected again"):
                return 0.2
            state["step"] = 22
            return 1.5
        if step == 22:
            require(any(item['path'] == str(project) and item['available'] for item in _ios.bookmarks()),
                    "Reselection restores a forgotten folder")
            report()
            return None
        raise RuntimeError(f"Unexpected step {step}")
    except Exception:
        report(traceback.format_exc())
        return None


bpy.context.preferences.view.show_splash = False
bpy.app.timers.register(tick, first_interval=1.0, persistent=True)
