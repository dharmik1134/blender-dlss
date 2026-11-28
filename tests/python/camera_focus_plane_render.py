# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Render four thin white bars. Both top bars lie on the selected plane.

Run with blender -b --factory-startup --python-exit-code 1 --python camera_focus_plane_render.py.
Optional arguments after -- select one engine and/or projection (for example CYCLES ORTHO).
"""

import sys
from math import atan2
from pathlib import Path
from tempfile import TemporaryDirectory

import bpy
from mathutils import Vector


WIDTH, HEIGHT = 256, 128
ENGINES = ('CYCLES', 'BLENDER_EEVEE', 'BLENDER_WORKBENCH')


def build_scene(engine, projection):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = engine
    scene.render.resolution_x, scene.render.resolution_y = WIDTH, HEIGHT
    scene.render.resolution_percentage = 100
    scene.view_settings.view_transform = 'Standard'
    if engine == 'CYCLES':
        scene.cycles.samples = 48
        scene.cycles.use_denoising = False
    elif engine == 'BLENDER_EEVEE':
        scene.eevee.taa_render_samples = 32
    else:
        shading = scene.display.shading
        shading.light = 'FLAT'
        shading.color_type = 'SINGLE'
        shading.single_color = (1, 1, 1)
        shading.background_type = 'VIEWPORT'
        shading.background_color = (0, 0, 0)
        shading.use_dof = True

    camera = bpy.data.cameras.new("Camera")
    scene.camera = bpy.data.objects.new("Camera", camera)
    scene.collection.objects.link(scene.camera)
    camera.type = projection
    camera.sensor_fit = 'HORIZONTAL'
    camera.sensor_width = 36.0
    camera.lens = 50.0
    camera.ortho_scale = 2.0
    camera.dof.use_dof = True
    camera.dof.aperture_fstop = 0.4 if projection == 'PERSP' else 0.2

    material = bpy.data.materials.new("White")
    tree = material.node_tree
    output = tree.nodes.get("Material Output")
    emit = tree.nodes.new('ShaderNodeEmission')
    tree.links.new(emit.outputs[0], output.inputs["Surface"])
    points = []
    for i, (u, v, depth) in enumerate(((0.25, 0.75, 1.0), (0.75, 0.75, 4.0),
                                       (0.25, 0.25, 4.0), (0.75, 0.25, 1.0))):
        width = camera.ortho_scale if projection == 'ORTHO' else depth * camera.sensor_width / camera.lens
        x = (u - 0.5) * width
        y = (v - 0.5) * width * HEIGHT / WIDTH
        dx, dy = width * 0.10, width * 1.5 / WIDTH
        verts = [(x - dx, y - dy, -depth), (x + dx, y - dy, -depth),
                 (x + dx, y + dy, -depth), (x - dx, y + dy, -depth)]
        mesh = bpy.data.meshes.new("Bar")
        mesh.from_pydata(verts, [], [(0, 1, 2, 3)])
        mesh.materials.append(material)
        scene.collection.objects.link(bpy.data.objects.new("Bar", mesh))
        if i < 2:
            points.append((x, y, -depth))
    camera.dof.focus_plane_point1, camera.dof.focus_plane_point2 = points
    x, y, z = points[0]
    camera.dof.focus_plane_point3 = (x, y - 0.1, z)
    # The desired plane contains the picked line and the camera Y direction.
    axis = (Vector(points[1]) - Vector(points[0])).normalized()
    z_axis = Vector((0, 0, 1))
    reference = (z_axis - axis.dot(z_axis) * axis).normalized()
    normal = axis.cross(Vector((0, 1, 0))).normalized()
    camera.dof.focus_plane_tilt = atan2(axis.dot(reference.cross(normal)), reference.dot(normal))
    return scene


def check_render(scene, path):
    scene.render.filepath = str(path)
    bpy.ops.render.render(write_still=True)
    image = bpy.data.images.load(str(path), check_existing=False)
    try:
        pixels = list(image.pixels)
    finally:
        bpy.data.images.remove(image)

    def edge_contrast(u, v):
        x0, y0 = round(u * WIDTH), round(v * HEIGHT)

        def row_mean(y):
            return sum(pixels[4 * (y * WIDTH + x)] for x in range(x0 - 2, x0 + 2)) / 4

        center = (row_mean(y0 - 1) + row_mean(y0)) / 2
        sides = sum(row_mean(y0 + offset) for offset in (-5, -4, 3, 4)) / 4
        return center - sides

    # A broad blur may still have a bright center. Measure the change across each bar's edge.
    on_plane = [edge_contrast(u, 0.75) for u in (0.25, 0.75)]
    off_plane = [edge_contrast(u, 0.25) for u in (0.25, 0.75)]
    print(path.stem, "focused contrast", on_plane, "defocused contrast", off_plane, flush=True)
    assert min(on_plane) > 0.5 and min(on_plane) > 2 * max(abs(c) for c in off_plane)


def main():
    args = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
    with TemporaryDirectory() as directory:
        for engine in ENGINES:
            if any(arg in ENGINES for arg in args) and engine not in args:
                continue
            for projection in ('PERSP', 'ORTHO'):
                if any(arg in ('PERSP', 'ORTHO') for arg in args) and projection not in args:
                    continue
                scene = build_scene(engine, projection)
                for mode in ('TWO_POINTS', 'THREE_POINTS'):
                    scene.camera.data.dof.focus_plane_mode = mode
                    for jitter in ((False, True) if engine == 'BLENDER_EEVEE' else (False,)):
                        scene.eevee.use_bokeh_jittered = jitter
                        name = f"{engine}-{projection}-{mode}-{jitter}.png"
                        check_render(scene, Path(directory) / name)


if __name__ == "__main__":
    main()
