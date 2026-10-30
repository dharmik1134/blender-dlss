# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: Apache-2.0

"""
OpenEXR read/write performance (OpenEXR, Imath, libdeflate and OpenJPH).

Synthetic tests (category ``openexr``) need no files: a generated 2048x2048 RGBA float image is saved
with each EXR codec and read back, following ``tests/python/bl_imbuf_save.py`` (``test_save_exr``).

Workload tests use real scenes from the benchmarks directory:

- ``openexr_render/<name>/<name>.blend``: render with Cycles on the CPU at low samples (not timed), then
  time saving the render result as multi-layer ZIP (32-bit) and single-image ZIP, PIZ and DWAA (16-bit)
  EXRs and reading them back. These match the studio workloads measured with Lone Monk and Italian Flat.
- ``openexr_textures/<name>/<name>.blend``: time decoding the EXR images used by the file
  (packed or external), with Blender's pixel copy reported separately.

Demo scenes and their textures must be supplied separately; they are not bundled with these tests.
The benchmark framework reports each codec and operation separately from the synthetic tests.

The same code can run outside the benchmark framework, e.g. for A/B comparisons of two builds:

  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --synthetic --output result.json [--repeats 5]
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --render --textures --output result.json
"""

try:
    import api
except ImportError:
    # Running directly inside Blender, outside the benchmark framework.
    api = None

# (codec, color depth). HTJ2K uses OpenJPH; the other codecs use OpenEXR, libdeflate and Imath.
SYNTHETIC_CASES = (
    ("ZIP", "16"), ("ZIP", "32"), ("PIZ", "16"), ("DWAA", "16"), ("DWAB", "16"), ("HTJ2K", "16"), ("HTJ2K", "32"),
)
# (codec, color depth, multilayer) for real render outputs.
RENDER_CASES = (
    ("ZIP", "32", True), ("ZIP", "16", False), ("PIZ", "16", False), ("DWAA", "16", False),
)
SYNTHETIC_SIZE = 2048
REPEATS = 5
WARMUP = 2
RENDER_SAMPLES = 4


def _measure(fn, repeats, warmup, setup=None):
    """Median and samples of `fn`; `setup()` runs untimed before each call and its result is passed to `fn`."""
    import statistics
    import time

    samples = []
    for i in range(warmup + repeats):
        value = setup() if setup else None
        start = time.perf_counter()
        fn(value)
        elapsed = time.perf_counter() - start
        if i >= warmup:
            samples.append(elapsed)
    return statistics.median(samples), samples


def _set_exr_format(settings, codec, depth, multilayer=False):
    if hasattr(settings, "media_type"):
        # Blender 5.0+: the media type limits which file formats can be selected.
        settings.media_type = "MULTI_LAYER_IMAGE" if multilayer else "IMAGE"
    settings.file_format = "OPEN_EXR_MULTILAYER" if multilayer else "OPEN_EXR"
    settings.color_mode = "RGBA"
    settings.color_depth = depth
    settings.exr_codec = codec
    if codec in {"DWAA", "DWAB"}:
        settings.quality = 97


def _save_and_load(image, scene, filepath, repeats, warmup):
    """Time saving `image` with the scene's image settings, then loading and decoding the written file."""
    import os
    import bpy
    import numpy as np

    write, write_samples = _measure(lambda _: image.save_render(filepath, scene=scene), repeats, warmup)

    def load():
        return bpy.data.images.load(filepath, check_existing=False)

    def decode(loaded):
        width, height = loaded.size
        pixels = np.empty(width * height * loaded.channels, np.float32)
        loaded.pixels.foreach_get(pixels)
        bpy.data.images.remove(loaded)

    read, read_samples = _measure(decode, repeats, warmup, setup=load)
    return {"write": write, "write_samples": write_samples, "read": read, "read_samples": read_samples,
            "file_bytes": os.path.getsize(filepath)}


def _synthetic_image(size):
    import bpy
    import numpy as np

    rng = np.random.default_rng(1234)
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    base = 0.5 + 0.5 * np.sin(x * 0.013 + y * 0.007)
    rgba = np.empty((size, size, 4), np.float32)
    rgba[..., 0] = base * 2.0 + rng.normal(0, 0.02, base.shape)
    rgba[..., 1] = np.cos(x * 0.004) ** 2 + rng.normal(0, 0.02, base.shape)
    rgba[..., 2] = (x + y) / (2 * size) * 4.0
    rgba[..., 3] = 1.0
    image = bpy.data.images.new("openexr_perf", size, size, alpha=True, float_buffer=True)
    image.pixels.foreach_set(rgba.ravel())
    return image


def _run_synthetic(args):
    import tempfile
    import bpy

    bpy.ops.wm.read_homefile(use_empty=True, use_factory_startup=True)
    scene = bpy.context.scene
    image = _synthetic_image(args.get("size", SYNTHETIC_SIZE))
    _set_exr_format(scene.render.image_settings, args["codec"], args["depth"])
    with tempfile.TemporaryDirectory() as tmp:
        result = _save_and_load(image, scene, f"{tmp}/synthetic.exr",
                                args.get("repeats", REPEATS), args.get("warmup", WARMUP))
    return result


def _render(samples):
    import bpy

    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = samples
    scene.cycles.use_adaptive_sampling = False
    scene.cycles.use_denoising = False
    scene.render.use_compositing = False
    scene.render.use_sequencer = False
    bpy.ops.render.render()
    return scene, bpy.data.images["Render Result"]


def _save_render(scene, result_image, args):
    import tempfile

    _set_exr_format(scene.render.image_settings, args.get("codec", "ZIP"), args.get("depth", "32"),
                    multilayer=args.get("multilayer", True))
    with tempfile.TemporaryDirectory() as tmp:
        result = _save_and_load(result_image, scene, f"{tmp}/render.exr",
                                args.get("repeats", REPEATS), args.get("warmup", WARMUP))
    return result


def _run_render(args):
    scene, result_image = _render(args.get("samples", RENDER_SAMPLES))
    return _save_render(scene, result_image, args)


def _run_textures(args):
    import os
    import bpy
    import numpy as np

    images = [image for image in bpy.data.images
              if image.filepath.lower().endswith(".exr") and
              (image.packed_file is not None or os.path.exists(bpy.path.abspath(image.filepath)))]
    if not images:
        raise RuntimeError("File contains no EXR images")
    buffers = {image.name: np.empty(image.size[0] * image.size[1] * image.channels, np.float32) for image in images}

    def decode(_):
        # Freeing the buffers makes the next pixel read decode the EXR again.
        for image in images:
            image.buffers_free()
            image.pixels.foreach_get(buffers[image.name])

    def copy_only(_):
        for image in images:
            image.pixels.foreach_get(buffers[image.name])

    repeats, warmup = args.get("repeats", REPEATS), args.get("warmup", WARMUP)
    decode_time, decode_samples = _measure(decode, repeats, warmup)
    copy_time, copy_samples = _measure(copy_only, repeats, warmup)
    return {"decode": decode_time, "decode_samples": decode_samples,
            "copy": copy_time, "copy_samples": copy_samples, "images": len(images),
            "pixels": sum(image.size[0] * image.size[1] for image in images)}


# Entry points called by the benchmark framework (inside Blender). They return a single time per test.

def _run_synthetic_write(args):
    result = _run_synthetic(args)
    return {"time": result["write"], "file_bytes": result["file_bytes"]}


def _run_synthetic_read(args):
    return {"time": _run_synthetic(args)["read"]}


def _run_render_write(args):
    result = _run_render(args)
    return {"time": result["write"], "file_bytes": result["file_bytes"]}


def _run_render_read(args):
    return {"time": _run_render(args)["read"]}


def _run_textures_decode(args):
    result = _run_textures(args)
    return {"time": result["decode"], "copy_time": result["copy"]}


if api is not None:
    class OpenEXRSyntheticTest(api.Test):
        def __init__(self, codec, depth, operation):
            self.codec = codec
            self.depth = depth
            self.operation = operation

        def name(self):
            return f"exr_{self.codec.lower()}_{self.depth}bit_{self.operation}"

        def category(self):
            return "openexr"

        def run(self, env, device_id, gpu_backend):
            function = _run_synthetic_write if self.operation == "write" else _run_synthetic_read
            result, _ = env.run_in_blender(function, {"codec": self.codec, "depth": self.depth})
            return result

    class OpenEXRWorkloadTest(api.Test):
        def __init__(self, filepath, operation, codec="ZIP", depth="32", multilayer=True):
            self.filepath = filepath
            self.operation = operation
            self.codec = codec
            self.depth = depth
            self.multilayer = multilayer

        def name(self):
            if self.operation.startswith("render_") and not self.multilayer:
                return f"{self.filepath.stem}_single_{self.codec.lower()}_{self.depth}bit_{self.operation}"
            return f"{self.filepath.stem}_{self.operation}"

        def category(self):
            return "openexr_workload"

        def run(self, env, device_id, gpu_backend):
            function = {"render_write": _run_render_write, "render_read": _run_render_read,
                        "textures_decode": _run_textures_decode}[self.operation]
            args = {"codec": self.codec, "depth": self.depth, "multilayer": self.multilayer}
            result, _ = env.run_in_blender(function, args, [str(self.filepath)])
            return result


def generate(env):
    tests = [OpenEXRSyntheticTest(codec, depth, operation)
             for codec, depth in SYNTHETIC_CASES for operation in ("write", "read")]
    for filepath in env.find_blend_files("openexr_render/*"):
        tests += [OpenEXRWorkloadTest(filepath, operation, codec, depth, multilayer)
                  for codec, depth, multilayer in RENDER_CASES for operation in ("render_write", "render_read")]
    for filepath in env.find_blend_files("openexr_textures/*"):
        tests.append(OpenEXRWorkloadTest(filepath, "textures_decode"))
    return tests


def main():
    """Standalone mode: write all measurements with their samples to a JSON file."""
    import argparse
    import json
    import platform
    import sys
    import bpy

    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True)
    parser.add_argument("--synthetic", action="store_true", help="Run all synthetic codec cases")
    parser.add_argument("--render", action="store_true", help="Render once and time all studio EXR codec cases")
    parser.add_argument("--textures", action="store_true", help="Time decoding the open file's EXR images")
    parser.add_argument("--repeats", type=int, default=REPEATS)
    parser.add_argument("--warmup", type=int, default=WARMUP)
    parser.add_argument("--samples", type=int, default=RENDER_SAMPLES, help="Cycles samples for --render")
    args = parser.parse_args(argv)
    options = {"repeats": args.repeats, "warmup": args.warmup, "samples": args.samples}
    blend = bpy.data.filepath
    output = {"blender": bpy.app.version_string, "build_hash": bpy.app.build_hash.decode(),
              "machine": platform.machine(), "blend": blend, "options": options, "results": {}}
    if args.synthetic:
        for codec, depth in SYNTHETIC_CASES:
            output["results"][f"exr_{codec.lower()}_{depth}bit"] = _run_synthetic(
                dict(options, codec=codec, depth=depth))
    # Run the texture test first: rendering replaces image buffers and would change what it measures.
    if args.textures:
        output["results"]["textures"] = _run_textures(options)
    if args.render:
        scene, result_image = _render(args.samples)
        for codec, depth, multilayer in RENDER_CASES:
            label = "multilayer" if multilayer else "single"
            output["results"][f"render_{label}_{codec.lower()}_{depth}bit"] = _save_render(
                scene, result_image, dict(options, codec=codec, depth=depth, multilayer=multilayer))
    with open(args.output, "w", encoding="utf-8") as stream:
        json.dump(output, stream, indent=2)


if __name__ == "__main__":
    main()
