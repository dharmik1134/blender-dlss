# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: Apache-2.0

"""Regression tests for energy-preserving transmission-only GGX closures."""

import argparse
import math
import os
import sys
import tempfile
from pathlib import Path

import bpy
from mathutils import Vector

OSL_SOURCE = r'''
#include "stdcycles.h"
closure color dielectric_bsdf(vector N, vector T, color reflection_tint,
                              color transmission_tint, float alpha_x, float alpha_y,
                              float ior, string distribution) [[int builtin = 1]];
shader refraction_energy(float Roughness = 0.5, float IOR = 1.5,
                         int Preserve = 1, float Film = 0,
                         output closure color BSDF = 0)
{
    float alpha = Roughness * Roughness;
    string distribution = Preserve != 0 ? "multi_ggx" : "ggx";
    if (raytype("camera"))
        BSDF = dielectric_bsdf(N, vector(1, 0, 0), color(0), color(1),
                               alpha, alpha, IOR, distribution,
                               "thinfilm_thickness", Film, "thinfilm_ior", 1.225);
    else
        BSDF = transparent();
}
'''


def main():
    os.environ.setdefault("OSL_LOAD_DLLS_FROM_PATH", "0")
    args = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser()
    parser.add_argument("--device", choices=("CPU", "OPTIX"), default="CPU")
    device = parser.parse_args(args).device

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'CYCLES'
    scene.cycles.shading_system = True
    scene.cycles.samples = 128
    scene.cycles.use_denoising = False
    scene.cycles.max_bounces = 8
    if device == "OPTIX":
        preferences = bpy.context.preferences.addons["cycles"].preferences
        preferences.compute_device_type = 'OPTIX'
        preferences.get_devices()
        for entry in preferences.devices:
            entry.use = entry.type == 'OPTIX'
        if not any(entry.use and entry.type == 'OPTIX' for entry in preferences.devices):
            raise RuntimeError("No OptiX device available")
        scene.cycles.device = 'GPU'
    else:
        scene.cycles.device = 'CPU'

    scene.render.resolution_x = 48
    scene.render.resolution_y = 48
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGB'
    scene.render.image_settings.color_depth = '32'
    scene.world = bpy.data.worlds.new("White environment")
    scene.world.use_nodes = True
    background = scene.world.node_tree.nodes.get("Background")
    background.inputs["Color"].default_value = (1, 1, 1, 1)
    background.inputs["Strength"].default_value = 1

    bpy.ops.object.camera_add()
    camera = bpy.context.object
    camera.rotation_euler = Vector((0, 0, -1)).to_track_quat('-Z', 'Y').to_euler()
    camera.data.type = 'ORTHO'
    camera.data.ortho_scale = 1
    camera.data.clip_end = 100000
    scene.camera = camera

    bpy.ops.mesh.primitive_plane_add(size=4)
    plane = bpy.context.object
    material = bpy.data.materials.new("Refraction energy")
    material.use_nodes = True
    material.node_tree.nodes.clear()
    shader = material.node_tree.nodes.new('ShaderNodeScript')
    shader.mode = 'EXTERNAL'
    output = material.node_tree.nodes.new('ShaderNodeOutputMaterial')
    plane.data.materials.append(material)

    with tempfile.TemporaryDirectory() as directory:
        directory = Path(directory)
        source = directory / "refraction_energy.osl"
        source.write_text(OSL_SOURCE, encoding="utf-8")
        shader.filepath = str(source)
        from cycles import osl
        osl.update_script_node(shader, lambda level, message: print(level, message))
        if "BSDF" not in shader.outputs:
            raise RuntimeError("OSL shader did not compile")
        material.node_tree.links.new(shader.outputs["BSDF"], output.inputs["Surface"])

        def render(roughness, ior, mu, preserve, film=0):
            camera.location = (0, 0, 4.0 / mu + 5.0)
            camera.data.clip_end = 12.0 / mu + 20.0
            plane.rotation_euler.y = math.acos(mu)
            plane.scale.x = 1.0 / mu
            shader.inputs["Roughness"].default_value = roughness
            shader.inputs["IOR"].default_value = ior
            shader.inputs["Preserve"].default_value = preserve
            shader.inputs["Film"].default_value = film
            scene.render.filepath = str(directory / "result.exr")
            bpy.ops.render.render(write_still=True)
            image = bpy.data.images.load(scene.render.filepath, check_existing=False)
            pixels = list(image.pixels)
            bpy.data.images.remove(image)
            values = pixels[0::4]
            if not all(math.isfinite(value) for value in values):
                raise AssertionError("Non-finite rendered pixel")
            return sum(values) / len(values)

        cases = (
            (0.946979777, 1.00286178, 0.000105501466),
            (0.0550586559, 0.999646842, 0.0708320887),
        )
        for roughness, ior, mu in cases:
            energy = render(roughness, ior, mu, 1)
            print(f"{device}: roughness={roughness}, ior={ior}, mu={mu}: {energy}")
            if energy > 1.0005:
                raise AssertionError(f"Refraction gained energy: {energy}")

        # The conservative bound must not disable all compensation.
        single = render(1.0, 2.5, 0.5, 0)
        compensated = render(1.0, 2.5, 0.5, 1)
        print(f"{device}: single={single}, compensated={compensated}")
        if compensated <= single * 1.005:
            raise AssertionError(f"Expected some compensation: {single}, {compensated}")

        # Thin-film Fresnel can transmit more than the uncoated bound permits.
        film_single = render(1.0, 1.5, 0.5, 0, film=400)
        film_compensated = render(1.0, 1.5, 0.5, 1, film=400)
        print(f"{device}: thin film single={film_single}, compensated={film_compensated}")
        if abs(film_single - film_compensated) > 1e-5:
            raise AssertionError(f"Unexpected thin-film compensation: {film_single}, {film_compensated}")

        tir = render(0.0, 0.5, math.cos(math.radians(80)), 1)
        if tir > 1e-5:
            raise AssertionError(f"Total internal reflection transmitted energy: {tir}")
        print(f"{device}: refraction energy regression tests passed")


if __name__ == "__main__":
    main()
