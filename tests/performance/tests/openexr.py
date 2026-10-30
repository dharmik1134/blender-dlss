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

Studio tests (category ``openexr_studio``) use the same ``openexr_render`` scenes, forced to 3840x2160:

- Multi-layer DWAA half, ZIP half, PIZ half and ZIP float, with lighting/data passes, Cryptomatte object,
  material and asset (depth 6), denoising data and lights/world light groups. Rendering is untimed.
  Use the original scenes' interleaved (single-part) EXR layout explicitly, rather than a build's multipart default.
- A 100-frame ZIP-half shot: render four camera positions into slots, cycle those slots through 100 distinct
  output files, and fully decode each file before deleting it. Report total write + decode time, not render time.
- ``openexr_sequence/<name>/{piz_half,dwaa_half}/frame_0001.exr`` through ``frame_0048.exr``:
  decode-only and sequencer playback of fixed 4K sequences. The first traversal warms caches; the second is scored.
  Supply the same sequence files to every build. Fixture creation is separate and untimed.

These are heavyweight tests: four 124-channel 4K render slots alone need about 16 GB of pixel storage.
Channel counts are read from the written EXR header, not assumed; scene view layers can add more channels.
Demo scenes and their textures must be supplied separately; they are not bundled with these tests.
The benchmark framework reports each codec and operation separately from the synthetic tests.

The same code can run outside the benchmark framework, e.g. for A/B comparisons of two builds:

  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --synthetic --output result.json [--repeats 5]
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --render --textures --output result.json
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --studio frames --output frames.json
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --studio shot --output shot.json
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --studio sequence --seq-dir sequence_dir --output fixture.json
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --studio playback --seq-dir sequence_dir --output playback.json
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
STUDIO_FORMATS = (
    ("dwaa_half", "DWAA", "16"), ("zip_half", "ZIP", "16"),
    ("piz_half", "PIZ", "16"), ("zip_float", "ZIP", "32"),
)
SEQUENCE_FORMATS = (("piz_half", "PIZ", "16"), ("dwaa_half", "DWAA", "16"))
STUDIO_SAMPLES = 8
SHOT_LENGTH = 100
SHOT_DISTINCT = 4
SEQUENCE_LENGTH = 48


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


def _configure_studio(args, passes=True):
    import bpy

    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.render.resolution_x, scene.render.resolution_y = 3840, 2160
    scene.render.resolution_percentage = args.get("percent", 100)
    scene.render.use_motion_blur = False
    scene.render.use_border = False
    scene.render.use_compositing = False
    scene.render.use_sequencer = False
    scene.render.image_settings.use_exr_interleave = True
    scene.cycles.device = "CPU"
    scene.cycles.samples = args.get("samples", STUDIO_SAMPLES)
    scene.cycles.use_adaptive_sampling = False
    scene.cycles.use_denoising = True
    scene.cycles.denoiser = "OPENIMAGEDENOISE"
    if passes:
        layer = bpy.context.view_layer
        for name in (
                "combined", "z", "mist", "normal", "position", "vector", "uv",
                "diffuse_direct", "diffuse_indirect", "diffuse_color",
                "glossy_direct", "glossy_indirect", "glossy_color",
                "transmission_direct", "transmission_indirect", "transmission_color",
                "emit", "environment", "ambient_occlusion",
                "cryptomatte_object", "cryptomatte_material", "cryptomatte_asset"):
            setattr(layer, "use_pass_" + name, True)
        layer.pass_cryptomatte_depth = 6
        layer.cycles.use_pass_volume_direct = True
        layer.cycles.use_pass_volume_indirect = True
        layer.cycles.denoising_store_passes = True
        for group in ("lights", "world"):
            if group not in layer.lightgroups:
                layer.lightgroups.add(name=group)
        for obj in scene.objects:
            emission = any(slot.material and slot.material.node_tree and
                           any(node.type == "EMISSION" for node in slot.material.node_tree.nodes)
                           for slot in getattr(obj, "material_slots", []))
            if obj.type == "LIGHT" or emission:
                obj.lightgroup = "lights"
        if scene.world:
            scene.world.lightgroup = "world"
    return scene


def _studio_render():
    import bpy

    bpy.ops.render.render()
    return bpy.data.images["Render Result"]


def _studio_decode(filepath):
    """Match the original studio timer: pixel access includes decoding, but not datablock creation/removal."""
    import time
    import bpy
    import numpy as np

    image = bpy.data.images.load(str(filepath), check_existing=False)
    try:
        start = time.perf_counter()
        width, height = image.size
        # Multilayer loading decodes all passes into a RenderResult, without exposing a default pixel buffer.
        if image.type != "MULTILAYER":
            pixels = np.empty(width * height * image.channels, np.float32)
            image.pixels.foreach_get(pixels)
            if not width or not height or not pixels.size:
                raise RuntimeError(f"EXR decoded no pixels: {filepath}")
        elapsed = time.perf_counter() - start
        return elapsed
    finally:
        bpy.data.images.remove(image)


def _studio_header(filepath):
    """Read the single-part EXR's channel counts and dimensions without decoding pixels."""
    import struct

    def cstring(stream):
        value = bytearray()
        while True:
            byte = stream.read(1)
            if not byte:
                raise ValueError(f"Truncated EXR header: {filepath}")
            if byte == b"\0":
                return bytes(value)
            value.extend(byte)

    with open(filepath, "rb") as stream:
        magic, version = stream.read(4), stream.read(4)
        if magic != b"\x76\x2f\x31\x01" or len(version) != 4:
            raise ValueError(f"Invalid EXR header: {filepath}")
        if struct.unpack("<I", version)[0] & (1 << 12):
            raise ValueError(f"Studio fixtures require single-part EXRs: {filepath}")
        result = {}
        while name := cstring(stream):
            attribute_type = cstring(stream)
            size_bytes = stream.read(4)
            if len(size_bytes) != 4:
                raise ValueError(f"Truncated EXR attribute: {filepath}")
            size = struct.unpack("<I", size_bytes)[0]
            if name == b"dataWindow" and attribute_type == b"box2i":
                data = stream.read(size)
                if len(data) != 16:
                    raise ValueError(f"Invalid EXR data window: {filepath}")
                xmin, ymin, xmax, ymax = struct.unpack("<4i", data)
                result.update(width=xmax - xmin + 1, height=ymax - ymin + 1)
                continue
            if name != b"channels" or attribute_type != b"chlist":
                stream.seek(size, 1)
                continue
            from io import BytesIO
            channels = BytesIO(stream.read(size))
            counts = {0: 0, 1: 0, 2: 0}
            while cstring(channels):
                entry = channels.read(16)
                if len(entry) != 16:
                    raise ValueError(f"Truncated EXR channel: {filepath}")
                pixel_type = struct.unpack("<I", entry[:4])[0]
                if pixel_type not in counts:
                    raise ValueError(f"Invalid EXR pixel type: {pixel_type}")
                counts[pixel_type] += 1
            result.update(channels=sum(counts.values()), half_channels=counts[1], float_channels=counts[2])
    if not result.get("channels") or not result.get("width") or not result.get("height"):
        raise ValueError(f"EXR has no channels or dimensions: {filepath}")
    return result


def _studio_frame_io(scene, image, args):
    import os
    import statistics
    import tempfile

    _set_exr_format(scene.render.image_settings, args["codec"], args["depth"], multilayer=True)
    repeats, warmup = args.get("repeats", 3), args.get("warmup", 1)
    with tempfile.TemporaryDirectory() as tmp:
        filepath = os.path.join(tmp, "frame.exr")
        write, write_samples = _measure(lambda _: image.save_render(filepath, scene=scene), repeats, warmup)
        read_samples = [_studio_decode(filepath) for _ in range(warmup + repeats)][warmup:]
        result = {"write": write, "read": statistics.median(read_samples),
                  "write_samples": write_samples, "read_samples": read_samples,
                  "file_bytes": os.path.getsize(filepath), **_studio_header(filepath)}
        percent = args.get("percent", 100)
        if (result["width"], result["height"]) != (3840 * percent // 100, 2160 * percent // 100):
            raise RuntimeError(f"Studio render did not produce the requested {percent}% 4K output")
    return result


def _run_studio_frame(args):
    scene = _configure_studio(args)
    result = _studio_frame_io(scene, _studio_render(), args)
    operation = args["operation"]
    return {"time": result[operation], **{key: result[key] for key in
            ("file_bytes", "channels", "half_channels", "float_channels", "width", "height")}}


def _studio_camera(scene):
    from mathutils import Vector

    if scene.camera is None:
        raise RuntimeError("Studio shot/sequence requires a scene camera")
    camera = scene.camera
    return (camera.location.copy(), camera.rotation_euler.copy(),
            camera.matrix_world.to_quaternion() @ Vector((0.0, 0.0, -1.0)))


def _studio_camera_move(scene, frame, length, camera):
    import math

    location, rotation, forward = camera
    t = (frame - 1) / max(length - 1, 1)
    scene.camera.location = location + forward * (0.6 * t)
    scene.camera.rotation_euler = (rotation.x, rotation.y, rotation.z + math.radians(8.0) * (t - 0.5))


def _run_studio_shot(args):
    import os
    import tempfile
    import time

    length, distinct = args.get("shot_length", SHOT_LENGTH), args.get("distinct", SHOT_DISTINCT)
    if length < 1 or distinct < 1:
        raise ValueError("Shot length and distinct frame count must be positive")
    scene = _configure_studio(dict(args, samples=args.get("samples", RENDER_SAMPLES)))
    scene.render.use_persistent_data = True
    camera = _studio_camera(scene)
    keys = sorted({1 + round(i * (length - 1) / max(distinct - 1, 1)) for i in range(distinct)})
    slots, image = [], None
    for frame in keys:
        if image is not None:
            if len(image.render_slots) <= len(slots):
                image.render_slots.new()
            image.render_slots.active_index = next(i for i in range(len(image.render_slots)) if i not in slots)
        _studio_camera_move(scene, frame, length, camera)
        image = _studio_render()
        slots.append(image.render_slots.active_index)
    _set_exr_format(scene.render.image_settings, "ZIP", "16", multilayer=True)
    frames, header = [], None
    with tempfile.TemporaryDirectory() as tmp:
        for frame in range(1, length + 1):
            source = (frame - 1) % len(slots)
            image.render_slots.active_index = slots[source]
            filepath = os.path.join(tmp, f"shot_{frame:04d}.exr")
            start = time.perf_counter()
            image.save_render(filepath, scene=scene)
            write = time.perf_counter() - start
            read = _studio_decode(filepath)
            if header is None:
                header = _studio_header(filepath)
            frames.append({"frame": frame, "source": keys[source], "write": write, "read": read,
                           "file_bytes": os.path.getsize(filepath)})
            os.remove(filepath)
    write, read = sum(frame["write"] for frame in frames), sum(frame["read"] for frame in frames)
    return {"time": write + read, "write_time": write, "read_time": read,
            "frames": length, "distinct_frames": keys, "frame_samples": frames,
            "file_bytes": sum(frame["file_bytes"] for frame in frames), **header}


def _create_studio_sequence(args):
    from pathlib import Path

    length = args.get("frames", SEQUENCE_LENGTH)
    if length < 1:
        raise ValueError("Sequence length must be positive")
    root = Path(args["seq_dir"])
    root.mkdir(parents=True, exist_ok=True)
    for label, _, _ in SEQUENCE_FORMATS:
        if (root / label).exists():
            raise FileExistsError(f"Refusing to overwrite sequence fixture: {root / label}")
    scene = _configure_studio(args, passes=False)
    scene.render.use_persistent_data = True
    camera = _studio_camera(scene)
    for label, _, _ in SEQUENCE_FORMATS:
        (root / label).mkdir()
    for frame in range(1, length + 1):
        _studio_camera_move(scene, frame, length, camera)
        image = _studio_render()
        for label, codec, depth in SEQUENCE_FORMATS:
            _set_exr_format(scene.render.image_settings, codec, depth)
            image.save_render(str(root / label / f"frame_{frame:04d}.exr"), scene=scene)
    return {"frames": length, "seq_dir": str(root)}


def _run_studio_playback(args):
    from pathlib import Path
    import time
    import bpy

    directory = Path(args["directory"])
    length = args.get("frames", SEQUENCE_LENGTH)
    files = sorted(directory.glob("frame_*.exr"))
    expected = [directory / f"frame_{frame:04d}.exr" for frame in range(1, length + 1)]
    if length < 1 or files != expected:
        raise ValueError(f"Expected contiguous frame_0001.exr through frame_{length:04d}.exr in {directory}")
    image = bpy.data.images.load(str(files[0]), check_existing=False)
    try:
        width, height = image.size
    finally:
        bpy.data.images.remove(image)
    percent = args.get("percent", 100)
    if (width, height) != (3840 * percent // 100, 2160 * percent // 100):
        raise ValueError(f"Expected a {percent}% 4K sequence, got {width}x{height}: {directory}")
    operation = args["operation"]
    if operation == "sequencer":
        bpy.ops.wm.read_homefile(use_empty=True, use_factory_startup=True)
        scene = bpy.context.scene
        scene.render.resolution_x, scene.render.resolution_y, scene.render.resolution_percentage = width, height, 100
        scene.render.use_sequencer, scene.render.use_compositing = True, False
        scene.frame_start, scene.frame_end = 1, length
        editor = scene.sequence_editor_create()
        editor.use_cache_raw = False
        editor.use_cache_final = False
        strips = editor.strips if hasattr(editor, "strips") else editor.sequences
        strip = strips.new_image(name=directory.name, filepath=str(files[0]), channel=1, frame_start=1)
        for filepath in files[1:]:
            strip.elements.append(filepath.name)
    elif operation != "decode":
        raise ValueError(f"Unknown studio playback operation: {operation}")
    traversals = []
    for _ in range(2):
        samples = []
        for frame, filepath in enumerate(files, 1):
            if operation == "decode":
                samples.append(_studio_decode(filepath))
            else:
                scene.frame_set(frame)
                start = time.perf_counter()
                bpy.ops.render.render()
                samples.append(time.perf_counter() - start)
        traversals.append(samples)
    elapsed = sum(traversals[1])
    return {"time": elapsed, "fps": length / elapsed, "first_pass_time": sum(traversals[0]),
            "frame_samples": traversals[1], "first_pass_samples": traversals[0],
            "frames": length, "file_bytes": sum(filepath.stat().st_size for filepath in files),
            **_studio_header(files[0])}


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

    class OpenEXRStudioTest(api.Test):
        def __init__(self, filepath, operation, label="", codec="ZIP", depth="16"):
            self.filepath = filepath
            self.operation = operation
            self.label = label
            self.codec = codec
            self.depth = depth

        def name(self):
            case = f"multilayer_{self.label}" if self.label else "shot_100_zip_half"
            return f"{self.filepath.stem}_4k_{case}_{self.operation}"

        def category(self):
            return "openexr_studio"

        def run(self, env, device_id, gpu_backend):
            function = _run_studio_shot if self.operation == "shot" else _run_studio_frame
            args = {"operation": self.operation, "codec": self.codec, "depth": self.depth}
            result, _ = env.run_in_blender(function, args, [str(self.filepath)])
            return {key: value for key, value in result.items() if isinstance(value, (int, float))}

    class OpenEXRPlaybackTest(api.Test):
        def __init__(self, directory, operation):
            self.directory = directory
            self.operation = operation

        def name(self):
            return f"{self.directory.parent.name}_4k_{self.directory.name}_{self.operation}"

        def category(self):
            return "openexr_studio"

        def run(self, env, device_id, gpu_backend):
            args = {"directory": str(self.directory), "operation": self.operation}
            result, _ = env.run_in_blender(_run_studio_playback, args)
            return {key: value for key, value in result.items() if isinstance(value, (int, float))}


def generate(env):
    tests = [OpenEXRSyntheticTest(codec, depth, operation)
             for codec, depth in SYNTHETIC_CASES for operation in ("write", "read")]
    for filepath in env.find_blend_files("openexr_render/*"):
        tests += [OpenEXRWorkloadTest(filepath, operation, codec, depth, multilayer)
                  for codec, depth, multilayer in RENDER_CASES for operation in ("render_write", "render_read")]
        tests += [OpenEXRStudioTest(filepath, operation, label, codec, depth)
                  for label, codec, depth in STUDIO_FORMATS for operation in ("write", "read")]
        tests.append(OpenEXRStudioTest(filepath, "shot"))
    for filepath in env.find_blend_files("openexr_textures/*"):
        tests.append(OpenEXRWorkloadTest(filepath, "textures_decode"))
    for directory in sorted((env.benchmarks_dir / "openexr_sequence").glob("*/*")):
        if directory.is_dir() and directory.name in {label for label, _, _ in SEQUENCE_FORMATS}:
            tests += [OpenEXRPlaybackTest(directory, operation) for operation in ("decode", "sequencer")]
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
    parser.add_argument("--studio", choices=("frames", "shot", "sequence", "playback"),
                        help="Run the original 4K production-pass or sequence workload")
    parser.add_argument("--seq-dir", help="External sequence fixture root containing piz_half and dwaa_half")
    parser.add_argument("--frames", type=int, default=SEQUENCE_LENGTH)
    parser.add_argument("--shot-length", type=int, default=SHOT_LENGTH)
    parser.add_argument("--distinct", type=int, default=SHOT_DISTINCT)
    parser.add_argument("--percent", type=int, default=100, help="Studio resolution percentage (smoke tests only)")
    parser.add_argument("--repeats", type=int, default=REPEATS)
    parser.add_argument("--warmup", type=int, default=WARMUP)
    parser.add_argument("--samples", type=int, help="Cycles samples (studio frames/sequence: 8, render/shot: 4)")
    args = parser.parse_args(argv)
    if args.repeats < 1 or args.warmup < 0 or args.frames < 1 or args.shot_length < 1 or args.distinct < 1:
        parser.error("Counts must be positive, except warmup which may be zero")
    if not 1 <= args.percent <= 100 or (args.samples is not None and args.samples < 1):
        parser.error("Percent must be 1..100 and samples must be positive")
    if args.studio and (args.synthetic or args.render or args.textures):
        parser.error("--studio must run separately from --synthetic, --render and --textures")
    if args.studio in {"sequence", "playback"} and not args.seq_dir:
        parser.error("--seq-dir is required for studio sequence/playback")
    samples = args.samples or (STUDIO_SAMPLES if args.studio in {"frames", "sequence"} else RENDER_SAMPLES)
    options = {"repeats": args.repeats, "warmup": args.warmup, "samples": samples,
               "percent": args.percent, "frames": args.frames, "shot_length": args.shot_length,
               "distinct": args.distinct, "seq_dir": args.seq_dir}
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
        scene, result_image = _render(samples)
        for codec, depth, multilayer in RENDER_CASES:
            label = "multilayer" if multilayer else "single"
            output["results"][f"render_{label}_{codec.lower()}_{depth}bit"] = _save_render(
                scene, result_image, dict(options, codec=codec, depth=depth, multilayer=multilayer))
    if args.studio == "frames":
        scene = _configure_studio(options)
        image = _studio_render()
        for label, codec, depth in STUDIO_FORMATS:
            output["results"][f"studio_multilayer_{label}"] = _studio_frame_io(
                scene, image, dict(options, codec=codec, depth=depth))
    elif args.studio == "shot":
        output["results"]["studio_shot"] = _run_studio_shot(options)
    elif args.studio == "sequence":
        output["results"]["studio_sequence_fixture"] = _create_studio_sequence(options)
    elif args.studio == "playback":
        from pathlib import Path
        for label, _, _ in SEQUENCE_FORMATS:
            for operation in ("decode", "sequencer"):
                output["results"][f"studio_{label}_{operation}"] = _run_studio_playback(
                    dict(options, directory=str(Path(args.seq_dir) / label), operation=operation))
    with open(args.output, "w", encoding="utf-8") as stream:
        json.dump(output, stream, indent=2)


if __name__ == "__main__":
    main()
