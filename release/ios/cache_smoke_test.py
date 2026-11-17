# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Exercise project I/O and real interactive disk-cache workers in the iPad app."""

import json
import os
from pathlib import Path
import time
import traceback
import uuid

import bpy
from _bpy import _ios

root = Path.home() / 'Documents' / 'iPad Cache Tests' / uuid.uuid4().hex
root.mkdir(parents=True)
result_path = Path(os.environ.get('BLENDER_IOS_CACHE_RESULT', str(root / 'result.json')))
checks = []
state = {'step': 0, 'started': time.monotonic()}


def require(value, name):
    if not value:
        raise AssertionError(name)
    checks.append(name)
    print('IOS_CACHE_CHECK:', name, flush=True)


def report(status, error=None):
    result_path.write_text(json.dumps(dict(status=status, checks=checks, step=state['step'],
                                          background=_ios.background_status(), error=error), indent=2))


def clear_scene():
    bpy.ops.object.select_all(action='SELECT')
    bpy.ops.object.delete(use_global=False)
    bpy.context.scene.frame_start = 1
    bpy.context.scene.frame_end = 3
    bpy.context.scene.frame_set(1)


def completed(label):
    require(_ios.background_status()['state'] == 'completed', label + ' reports successful completion')


def tick():
    try:
        if time.monotonic() - state['started'] > 240:
            raise TimeoutError('Cache smoke timed out')
        if _ios.background_status()['running'] or bpy.context.window_manager.is_interface_locked:
            return 0.2
        step = state['step']
        if step == 0:
            require(bpy.ops.project.new(name='iPad Cache Project', directory=str(root / 'Project')) == {'FINISHED'},
                    'Project creates a coordinated configuration')
            bpy.data.project.name = 'Renamed iPad Project'
            require(bpy.ops.project.config_save() == {'FINISHED'}, 'Project saves edited configuration')
            require(any((root / 'Project').rglob('*.toml')), 'Project configuration exists on disk')
            bpy.ops.project.close(skip_save_check=True)
        elif step == 1:
            require(bpy.ops.project.open(directory=str(root / 'Project'), skip_save_check=True) == {'FINISHED'},
                    'Project reopens through coordinated reads')
        elif step == 2:
            require(bpy.data.project.name == 'Renamed iPad Project', 'Project name survives reopen')
            clear_scene()
            bpy.context.preferences.filepaths.file_preview_type = 'NONE'
            bpy.ops.wm.save_as_mainfile(filepath=str(root / 'cache.blend'), check_existing=False)
            bpy.ops.mesh.primitive_grid_add(x_subdivisions=4, y_subdivisions=4, size=2)
            modifier = bpy.context.object.modifiers.new('Cloth', 'CLOTH')
            cache = modifier.point_cache
            cache.frame_start, cache.frame_end = 1, 3
            cache.use_disk_cache = True
            bpy.context.view_layer.update()
            with bpy.context.temp_override(point_cache=cache):
                require(bpy.ops.ptcache.bake('INVOKE_DEFAULT', bake=True) == {'RUNNING_MODAL'},
                        'Cloth point-cache worker starts')
            require(_ios.background_status()['running'], 'Point-cache worker owns a system-task token')
        elif step == 3:
            completed('Point cache')
            require(len(list(root.rglob('*.bphys'))) >= 3, 'Cloth writes real disk cache frames')
            clear_scene()
            bpy.ops.mesh.primitive_plane_add()
            modifier = bpy.context.object.modifiers.new('Ocean', 'OCEAN')
            modifier.resolution = 2
            modifier.viewport_resolution = 2
            modifier.frame_start, modifier.frame_end = 1, 2
            modifier.filepath = str(root / 'Ocean')
            require(bpy.ops.object.ocean_bake('INVOKE_DEFAULT', modifier=modifier.name) == {'FINISHED'},
                    'Ocean image-cache worker starts')
        elif step == 4:
            completed('Ocean cache')
            require(len(list((root / 'Ocean').rglob('*.exr'))) >= 2, 'Ocean writes coordinated image frames')
            clear_scene()
            bpy.ops.mesh.primitive_plane_add()
            modifier = bpy.context.object.modifiers.new('Dynamic Paint', 'DYNAMIC_PAINT')
            bpy.ops.dpaint.type_toggle(type='CANVAS')
            surface = modifier.canvas_settings.canvas_surfaces.active
            surface.surface_format = 'IMAGE'
            surface.image_resolution = 32
            surface.frame_start, surface.frame_end = 1, 2
            surface.uv_layer = bpy.context.object.data.uv_layers.active.name
            surface.image_output_path = str(root / 'Paint')
            surface.output_name_a = 'paint'
            surface.use_output_a = True
            surface.image_fileformat = 'PNG'
            bpy.context.scene.frame_set(3)
            bpy.context.view_layer.update()
            require(bpy.ops.dpaint.bake() == {'RUNNING_MODAL'}, 'Dynamic Paint image worker starts')
            require(_ios.background_status()['running'], 'Dynamic Paint owns a system-task token')
        elif step == 5:
            completed('Dynamic Paint')
            require(len(list((root / 'Paint').rglob('*.png'))) >= 2, 'Dynamic Paint writes coordinated images')
            require(bpy.context.scene.frame_current == 3, 'Dynamic Paint restores the original frame')
            modifier = bpy.context.object.modifiers['Dynamic Paint']
            modifier.canvas_settings.canvas_surfaces.active.image_output_path = '/private/tmp/iPad-unapproved-' + uuid.uuid4().hex
            bpy.context.view_layer.update()
            bpy.ops.dpaint.bake()
        elif step == 6:
            require(_ios.background_status()['state'] == 'cancelled', 'Unauthorized image output fails the background task')
            require(bpy.context.scene.frame_current == 3, 'Failed Dynamic Paint restores the original frame')
            clear_scene()
            bpy.ops.mesh.primitive_cube_add()
            modifier = bpy.context.object.modifiers.new('Fluid', 'FLUID')
            modifier.fluid_type = 'DOMAIN'
            bpy.context.view_layer.update()
            domain = modifier.domain_settings
            domain.domain_type = 'GAS'
            domain.resolution_max = 16
            domain.cache_type = 'MODULAR'
            domain.cache_frame_start, domain.cache_frame_end = 1, 2
            domain.cache_directory = str(root / 'Fluid')
            bpy.context.scene.frame_set(3)
            bpy.context.view_layer.update()
            require(bpy.ops.fluid.bake_data('INVOKE_DEFAULT') == {'RUNNING_MODAL'}, 'Fluid cache worker starts')
        elif step == 7:
            completed('Fluid cache')
            require(len(list((root / 'Fluid' / 'config').glob('*'))) >= 2, 'Fluid writes coordinated frame configuration')
            require(bpy.context.scene.frame_current == 3, 'Fluid restores the original frame')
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
bpy.app.timers.register(tick, first_interval=3.0, persistent=True)
