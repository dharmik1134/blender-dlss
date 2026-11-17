# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Full-app regression for iPad file panels, new codecs, GSplat and node baking.

Run after a fresh factory startup. BLENDER_IOS_FILE_PROBE selects the simulator-only
UIKit delegate helper; BLENDER_IOS_ADAPTATION_RESULT selects the result JSON.
"""

import ctypes
import json
import os
from pathlib import Path
import time
import traceback
import uuid
from types import SimpleNamespace

import bpy
from _bpy import _ios
from bl_operators.ios import file_browser_mode
from bl_ui.space_filebrowser import FILEBROWSER_PT_ios_files

output = Path.home() / "Documents" / "iPad Adaptation"
root = output / uuid.uuid4().hex
root.mkdir(parents=True)
result_path = Path(os.environ.get("BLENDER_IOS_ADAPTATION_RESULT", str(output / "result.json")))
probe = ctypes.CDLL(os.environ["BLENDER_IOS_FILE_PROBE"])
probe.ghost_ios_document_pick.argtypes = [ctypes.c_char_p]
probe.ghost_ios_document_pick.restype = ctypes.c_int
checks = []
state = {"step": 0, "started": time.monotonic()}


def require(value, name):
    if not value:
        raise AssertionError(name)
    checks.append(name)
    print("IOS_ADAPTATION_CHECK:", name, flush=True)


def report(status, error=None):
    result_path.write_text(json.dumps(dict(status=status, checks=checks, step=state["step"],
                                          background=_ios.background_status(), error=error), indent=2))


class Layout:
    """Record the production panel's actions against the real active operator context."""
    def __init__(self):
        self.actions = []

    def row(self, **kwargs):
        return self

    column = row

    def operator(self, name, **kwargs):
        action = SimpleNamespace(name=name, **kwargs)
        self.actions.append(action)
        return action

    def separator(self):
        pass

    def label(self, **kwargs):
        pass


def browser():
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type == 'FILE_BROWSER' and area.spaces.active.active_operator:
                return window, area
    raise RuntimeError("No active file selection panel")


def override(window, area):
    return bpy.context.temp_override(window=window, area=area,
                                    region=next(r for r in area.regions if r.type == 'WINDOW'))


def actions():
    layout = Layout()
    FILEBROWSER_PT_ios_files.draw(SimpleNamespace(layout=layout), bpy.context)
    return [a for a in layout.actions if a.name == 'file.ios_picker']


def runtime_features():
    import numpy as np
    import opentimelineio as otio
    from io_scene_gltf2.io.exp.ktx import KtxEncoder
    from io_scene_gltf2.io.imp.gltf2_io_ktx import KtxDecoder
    from io_scene_gltf2.io.com.library import dll_path
    from _bpy_internal.ios_runtime import resolve_library

    jolt_path = resolve_library('libJolt.dylib') or (Path(bpy.app.binary_path).parent / 'Assets/lib/libJolt.dylib')
    jolt = ctypes.CDLL(str(jolt_path))
    verify_jolt = getattr(jolt, '_ZN3JPH27VerifyJoltVersionIDInternalEy')
    verify_jolt.argtypes = [ctypes.c_uint64]
    verify_jolt.restype = ctypes.c_bool
    # Pinned Jolt 5.6.0: double precision, deterministic, object-stream support.
    require(verify_jolt((1027 << 24) | (5 << 16) | (6 << 8)),
            "Jolt native runtime loads with the expected version and build features")

    path = root / 'texture.ktx2'
    pixels = np.tile(np.array([1.0, 0.0, 0.0, 1.0], dtype=np.float32), 16)
    require(KtxEncoder.encode_file({}, path, pixels, 4, 4, 4, use_uastc=True) == 0,
            "KTX native encoder writes a texture")
    width, height, decoded = KtxDecoder.decode_file(SimpleNamespace(), path)
    require((width, height, len(decoded)) == (4, 4, 64) and decoded[0] > 0.9,
            "KTX native decoder round-trips texture dimensions and pixels")
    ctypes.CDLL(str(dll_path('bf_intern_meshopt_bridge', 'Meshoptimizer')))
    require(True, "Meshoptimizer bridge remains loadable")
    timeline = otio.schema.Timeline(name='iPad Timeline')
    track = otio.schema.Track(name='Video')
    track.append(otio.schema.Clip(name='Clip', source_range=otio.opentime.TimeRange(
        otio.opentime.RationalTime(0, 24), otio.opentime.RationalTime(24, 24))))
    timeline.tracks.append(track)
    path = root / 'timeline.otio'
    otio.adapters.write_to_file(timeline, str(path))
    require(otio.adapters.read_from_file(str(path)).duration().value == 24,
            "OpenTimelineIO native modules serialize and load a timeline")
    editor = bpy.context.scene.sequence_editor_create()
    strip = editor.strips.new_effect('iPad Color', type='COLOR', channel=1, frame_start=1, length=24)
    require(strip.frame_final_duration == 24, "VSE creates a strip with the new runtime enabled")

    props = ['x', 'y', 'z', 'f_dc_0', 'f_dc_1', 'f_dc_2', 'opacity',
             'scale_0', 'scale_1', 'scale_2', 'rot_0', 'rot_1', 'rot_2', 'rot_3']
    path = root / 'splat.ply'
    path.write_text('ply\nformat ascii 1.0\nelement vertex 1\n' +
                    ''.join('property float ' + p + '\n' for p in props) +
                    'end_header\n0 0 0 0.5 0.25 0.1 1 -2 -2 -2 1 0 0 0\n')
    require(bpy.ops.wm.ply_import(filepath=str(path)) == {'FINISHED'}, "GSplat PLY import completes")
    require(bpy.context.object.type == 'POINTCLOUD' and len(bpy.context.object.data.points) == 1,
            "GSplat import creates the expected point cloud")


def start_bake():
    obj = bpy.data.objects['Cube']
    bpy.ops.object.select_all(action='DESELECT')
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    tree = bpy.data.node_groups.new('iPad Simulation', 'GeometryNodeTree')
    tree.interface.new_socket(name='Geometry', in_out='INPUT', socket_type='NodeSocketGeometry')
    tree.interface.new_socket(name='Geometry', in_out='OUTPUT', socket_type='NodeSocketGeometry')
    source = tree.nodes.new('NodeGroupInput')
    target = tree.nodes.new('NodeGroupOutput')
    entry = tree.nodes.new('GeometryNodeSimulationInput')
    exit_node = tree.nodes.new('GeometryNodeSimulationOutput')
    entry.pair_with_output(exit_node)
    tree.links.new(source.outputs['Geometry'], entry.inputs['Geometry'])
    tree.links.new(entry.outputs['Geometry'], exit_node.inputs['Geometry'])
    tree.links.new(exit_node.outputs['Geometry'], target.inputs['Geometry'])
    modifier = obj.modifiers.new('iPad Simulation', 'NODES')
    modifier.node_group = tree
    modifier.bake_target = 'DISK'
    modifier.bake_directory = str(root / 'Cache')
    bpy.context.scene.frame_start, bpy.context.scene.frame_end = 1, 3
    bpy.context.scene.frame_set(1)
    bpy.context.view_layer.update()
    require(len(modifier.bakes) == 1, "Simulation zone exposes one bake")
    for bake in modifier.bakes:
        bake.use_custom_simulation_frame_range = True
        bake.frame_start, bake.frame_end = 1, 3
    require(bpy.ops.object.simulation_nodes_cache_bake('INVOKE_DEFAULT') == {'RUNNING_MODAL'},
            "Geometry-node baking starts an interactive worker")
    require(_ios.background_status()['running'], "Bake worker owns a continued-processing task")


def tick():
    try:
        if time.monotonic() - state['started'] > 180:
            raise TimeoutError(f"Adaptation smoke timed out at step {state['step']}")
        step = state['step']
        if step == 0:
            require('OPEN' not in bpy.ops.file.ios_picker.get_rna_type().properties['mode'].enum_items,
                    "Removed OPEN mode has no operator compatibility alias")
            require(bpy.ops.wm.save_as_mainfile('INVOKE_DEFAULT') == {'RUNNING_MODAL'},
                    "Save As opens the real file panel")
        elif step == 1:
            window, area = browser()
            with override(window, area):
                require(file_browser_mode(bpy.context) == 'SAVE', "Save As is recognized as a save operation")
                require({a.mode for a in actions()} == {'FOLDER'}, "Save panel exposes only folder authorization")
                params = area.spaces.active.params
                require(Path(os.fsdecode(params.directory)).resolve() == (Path.home() / 'Documents').resolve(),
                        "New document Save As starts in local Documents")
                params.filename = 'Typed Name.blend'
                state['selection'] = (bytes(params.directory), params.filename)
                require(bpy.ops.file.ios_picker(mode='FOLDER') == {'RUNNING_MODAL'},
                        "Save panel can authorize a destination folder")
        elif step == 2:
            if probe.ghost_ios_document_pick(None) != 1:
                return 0.2
        elif step == 3:
            window, area = browser()
            with override(window, area):
                params = area.spaces.active.params
                require(state['selection'] == (bytes(params.directory), params.filename),
                        "Cancelling destination authorization preserves the typed filename")
                bpy.ops.file.cancel()
        elif step == 4:
            bpy.ops.wm.open_mainfile('INVOKE_DEFAULT')
        elif step == 5:
            window, area = browser()
            with override(window, area):
                require(file_browser_mode(bpy.context) == 'IMPORT', "Open panel is recognized as an import operation")
                require({a.mode for a in actions()} == {'FOLDER', 'IMPORT'},
                        "Open panel exposes Import File and Authorize Folder")
                bpy.ops.file.cancel()
        elif step == 6:
            runtime_features()
            bpy.context.preferences.filepaths.file_preview_type = 'NONE'
            bpy.ops.wm.save_as_mainfile(filepath=str(root / 'scene.blend'), check_existing=False)
            start_bake()
        elif step == 7:
            if _ios.background_status()['running']:
                return 0.2
            status = _ios.background_status()
            require(status['state'] == 'completed', "Bake worker completes its system task")
            require(len(list((root / 'Cache').rglob('*.json'))) == 3,
                    "Simulation writes three coordinated frame metadata files")
            bpy.context.scene.frame_set(2)
            require(len(bpy.data.objects['Cube'].evaluated_get(bpy.context.evaluated_depsgraph_get()).data.vertices) == 8,
                    "Baked geometry reloads from the cache")
            report('pass')
            return None
        state['step'] += 1
        report('running')
        return 1.0
    except Exception:
        error = traceback.format_exc()
        print(error, flush=True)
        report('fail', error)
        return None


bpy.context.preferences.view.show_splash = False
bpy.app.timers.register(tick, first_interval=3.0)
