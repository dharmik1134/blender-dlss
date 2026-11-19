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

Studio tests (category ``openexr_studio``) use pre-rendered 3840x2160 fixtures, without rendering at test time:

- ``openexr_studio/<name>/frame_0001.exr``: a lossless, all-float32, single-part master
  with at least 68 channels: beauty, representative diffuse/glossy lighting, depth, normals and
  Cryptomatte object, material and asset (depth 6). Load the master outside the timer, then measure
  multilayer DWAA half, ZIP half, PIZ half and ZIP float writing and reading separately.
  The compact asset omits auxiliary passes from the original 124-channel workload; their timings are not equivalent.
- A 100-file ZIP-half repeat test: load the same master outside the timer, write 100 distinct output files,
  and fully decode each file before deleting it. Report total write + decode time, not fixture loading time.
  This repeats identical image content; it is not a varying-frame shot.
- ``openexr_sequence/<name>/{piz_half,dwaa_half}/frame_0001.exr`` through ``frame_0048.exr``:
  decode-only and sequencer playback of fixed 4K sequences. The first traversal warms caches; the second is scored.
  Supply the same sequence files to every build. Fixture creation is separate and untimed.

The same studio workloads are available at 1920x1080 in category ``openexr_studio_1080p``:

- Put matching masters in ``openexr_studio_1080p/<name>/frame_0001.exr``.
- Put matching sequences in ``openexr_sequence_1080p/<name>/{piz_half,dwaa_half}/``.
- Select ``categories = ["openexr_studio_1080p"]`` in the performance framework's config.py.
  Test names include ``1080p``; existing 4K paths, categories and names are unchanged.

Both resolutions use the same pass requirements, codecs, repeats and sequence length. A 1080p frame
has one quarter as many pixels as a 4K frame; a decoded 68-channel master needs about 0.56 GB of pixel
storage instead of 2.3 GB. Supply separately prepared 1080p fixtures: tests do not resize 4K masters
or sequences. In particular, Cryptomatte data must not be treated as ordinary colors when making fixtures.

These are heavyweight tests: one decoded 68-channel 4K master needs about 2.3 GB of pixel storage.
An untimed fixture-only engine loads the original passes into Blender's RenderResult; it does no scene rendering.
Channel counts are read from the written EXR header, not assumed; scene view layers can add more channels.
Explicit scene capture still exports the full pass set; a master can be reduced to the desired pass subset afterward.
Demo scenes and their textures must be supplied separately; they are not bundled with these tests.
The benchmark framework reports each codec and operation separately from the synthetic tests.
Registered synthetic, render and studio-frame read tests prepare the encoded file in one Blender
process, wait for it to exit, then measure opening in another process. Process startup and fixture
preparation are untimed. The write/read shot remains an intentional mixed workload.
Standalone combined modes still measure save then open; use --open-only in a fresh Blender invocation
to measure a prebuilt file without preceding encoding. Fresh process does not imply a cold OS file cache.

The same code can run outside the benchmark framework, e.g. for A/B comparisons of two builds:

  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --synthetic --output result.json [--repeats 5]
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --render --textures --output result.json
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --open-only image.exr --output open.json [--repeats 5 --warmup 2]
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --studio frames --fixture-dir masters_dir --output frames.json
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --studio shot --fixture-dir masters_dir --output shot.json
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --studio fixtures --fixture-dir masters_dir --output fixture.json
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --studio sequence --seq-dir sequence_dir --output fixture.json
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --studio playback --seq-dir sequence_dir --output playback.json

For 1080p, add ``--resolution 1080p`` to any ``--studio`` command and use separate fixture directories:

  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --studio fixtures --resolution 1080p --fixture-dir masters_1080p --output fixture_1080p.json
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --studio frames --resolution 1080p --fixture-dir masters_1080p --output frames_1080p.json
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --studio shot --resolution 1080p --fixture-dir masters_1080p --output shot_1080p.json
  blender --factory-startup -noaudio --background scene.blend --python openexr.py -- \\
      --studio sequence --resolution 1080p --seq-dir sequence_1080p --output sequence_fixture_1080p.json
  blender --factory-startup -noaudio --background --python openexr.py -- \\
      --studio playback --resolution 1080p --seq-dir sequence_1080p --output playback_1080p.json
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
STUDIO_COMPACT_PASSES = (
    "Combined", "Depth", "Normal",
    "Diffuse Color", "Diffuse Direct", "Diffuse Indirect",
    "Glossy Color", "Glossy Direct", "Glossy Indirect", "Emission", "Environment",
) + tuple(f"Crypto{kind}{index:02d}" for kind in ("Object", "Material", "Asset") for index in range(3))
SEQUENCE_FORMATS = (("piz_half", "PIZ", "16"), ("dwaa_half", "DWAA", "16"))
STUDIO_SAMPLES = 8
SHOT_LENGTH = 100
SHOT_DISTINCT = 1
STUDIO_FIXTURE_FRAMES = (1, 34, 67, 100)
SEQUENCE_LENGTH = 48
STUDIO_RESOLUTIONS = {"4k": (3840, 2160), "1080p": (1920, 1080)}


def _studio_dimensions(args):
    width, height = STUDIO_RESOLUTIONS[args.get("resolution", "4k")]
    percent = args.get("percent", 100)
    return width * percent // 100, height * percent // 100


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


def _read_file(filepath, repeats, warmup, *, studio=False):
    """Read an existing file without encoding; retain initial and scored opening samples."""
    import os
    import statistics
    import bpy
    import numpy as np

    if repeats < 1 or warmup < 0:
        raise ValueError("Read repeats must be positive and warmup must be non-negative")
    if not os.path.isfile(filepath):
        raise FileNotFoundError(filepath)
    with open(filepath, "rb") as stream:
        if stream.read(4) != b"\x76\x2f\x31\x01":
            raise ValueError(f"Not an OpenEXR file: {filepath}")

    def load():
        return bpy.data.images.load(filepath, check_existing=False)

    def decode(loaded):
        try:
            width, height = loaded.size
            # Size access decodes multilayer passes into a RenderResult, not an Image pixel buffer.
            if loaded.type == "MULTILAYER":
                return
            if not width or not height:
                raise RuntimeError(f"EXR decoded no pixels: {filepath}")
            pixels = np.empty(width * height * loaded.channels, np.float32)
            loaded.pixels.foreach_get(pixels)
        finally:
            bpy.data.images.remove(loaded)

    if studio:
        all_samples = [_studio_decode(filepath) for _ in range(warmup + repeats)]
    else:
        _, all_samples = _measure(decode, warmup + repeats, 0, setup=load)
    read_samples = all_samples[warmup:]
    return {"read": statistics.median(read_samples), "read_samples": read_samples,
            "warmup_samples": all_samples[:warmup], "first_read": all_samples[0],
            "file_bytes": os.path.getsize(filepath)}


def _save_and_load(image, scene, filepath, repeats, warmup):
    """Mixed save/open workflow for standalone runs and write-test setup."""
    write, write_samples = _measure(lambda _: image.save_render(filepath, scene=scene), repeats, warmup)
    return {"write": write, "write_samples": write_samples,
            **_read_file(filepath, repeats, warmup)}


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


def _synthetic_setup(args):
    import bpy

    bpy.ops.wm.read_homefile(use_empty=True, use_factory_startup=True)
    scene = bpy.context.scene
    image = _synthetic_image(args.get("size", SYNTHETIC_SIZE))
    _set_exr_format(scene.render.image_settings, args["codec"], args["depth"])
    return scene, image


def _run_synthetic(args):
    import tempfile

    scene, image = _synthetic_setup(args)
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
    scene.render.resolution_x, scene.render.resolution_y = STUDIO_RESOLUTIONS[args.get("resolution", "4k")]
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
        # Older Blender versions include motion passes with denoising_store_passes.
        if hasattr(layer.cycles, "denoising_store_motion_passes"):
            layer.cycles.denoising_store_motion_passes = True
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
        result, passes, metadata = {}, {}, {}
        while name := cstring(stream):
            attribute_type = cstring(stream)
            size_bytes = stream.read(4)
            if len(size_bytes) != 4:
                raise ValueError(f"Truncated EXR attribute: {filepath}")
            size = struct.unpack("<I", size_bytes)[0]
            if name.startswith(b"cryptomatte/") and attribute_type == b"string":
                metadata[name.decode("utf-8")] = stream.read(size).decode("utf-8")
                continue
            if name == b"compression" and attribute_type == b"compression":
                data = stream.read(size)
                if len(data) != 1:
                    raise ValueError(f"Invalid EXR compression: {filepath}")
                result["compression"] = data[0]
                continue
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
            while channel := cstring(channels):
                parts = channel.decode("utf-8").rsplit(".", 2)
                if len(parts) == 3:
                    layer, pass_name, channel_id = parts
                    passes.setdefault((layer, pass_name), set()).add(channel_id)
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
    result["passes"] = []
    for (layer, name), channels in passes.items():
        for order in ("RGBA", "rgba", "XYZW", "UVA"):
            if channels.issubset(set(order)):
                result["passes"].append({"layer": layer, "name": name,
                                         "chan_id": "".join(channel for channel in order if channel in channels)})
                break
        else:
            raise ValueError(f"Unsupported studio pass channel layout: {layer}.{name}: {channels}")
    result["cryptomatte"] = metadata
    return result


def _studio_fixture_scene():
    import bpy

    bpy.ops.wm.read_homefile(use_empty=True, use_factory_startup=True)
    scene = bpy.context.scene
    camera = bpy.data.objects.new("Fixture Camera", bpy.data.cameras.new("Fixture Camera"))
    scene.collection.objects.link(camera)
    scene.camera = camera
    scene.render.use_compositing = False
    scene.render.use_sequencer = False
    scene.render.image_settings.use_exr_interleave = True
    return scene


def _load_studio_fixture(filepath, args, *, pass_names=None):
    import bpy

    header = _studio_header(filepath)
    width, height = _studio_dimensions(args)
    if (header["width"], header["height"]) != (width, height):
        raise ValueError(f"Expected a {width}x{height} studio master: {filepath}")
    if header["channels"] < 68 or header["float_channels"] != header["channels"]:
        raise ValueError(f"Studio masters require at least 68 float32 channels: {filepath}")
    if header.get("compression") not in {0, 1, 2, 3, 4}:
        raise ValueError(f"Studio masters must use lossless NONE/RLE/ZIPS/ZIP/PIZ compression: {filepath}")
    render_passes = header["passes"]
    required = set(STUDIO_COMPACT_PASSES)
    missing = required - {render_pass["name"] for render_pass in render_passes}
    if missing:
        raise ValueError(f"Studio master is missing required render passes: {sorted(missing)}")
    if pass_names is not None:
        requested = set(pass_names)
        missing = requested - {render_pass["name"] for render_pass in render_passes}
        if missing:
            raise ValueError(f"Requested render passes are missing: {sorted(missing)}")
        if not required.issubset(requested):
            raise ValueError("Selected studio passes must preserve the compact production pass set")
        render_passes = [render_pass for render_pass in render_passes if render_pass["name"] in requested]
    scene = bpy.context.scene
    layer_names = {render_pass["layer"] for render_pass in render_passes}
    if not layer_names:
        raise ValueError(f"Studio master contains no named render passes: {filepath}")
    for name in sorted(layer_names):
        if name not in scene.view_layers:
            scene.view_layers.new(name)
    for layer in list(scene.view_layers):
        if layer.name not in layer_names:
            scene.view_layers.remove(layer)
    scene.render.resolution_x, scene.render.resolution_y = header["width"], header["height"]
    scene.render.resolution_percentage = 100
    loaded = False

    # Image loading uppercases channel IDs, turning Cryptomatte's data "rgba" into color "RGBA".
    # Load pixels into explicitly declared passes instead, preserving float32 Cryptomatte in half EXRs.
    class FixtureLoader(bpy.types.RenderEngine):
        bl_idname = "OPENEXR_FIXTURE_LOADER"
        bl_label = "OpenEXR fixture loader (no rendering)"

        def render(self, depsgraph):
            nonlocal loaded
            for render_pass in render_passes:
                channel_id = render_pass["chan_id"]
                self.add_pass(render_pass["name"], len(channel_id), channel_id, layer=render_pass["layer"])
            result = self.begin_result(0, 0, header["width"], header["height"])
            result.load_from_file(str(filepath))
            self.end_result(result)
            for name, value in header["cryptomatte"].items():
                self.get_result().stamp_data_add_field(name, value)
            loaded = True

    previous_engine = scene.render.engine
    bpy.utils.register_class(FixtureLoader)
    try:
        scene.render.engine = FixtureLoader.bl_idname
        bpy.ops.render.render()
        if not loaded:
            raise RuntimeError(f"Failed to load all production passes from {filepath}")
    finally:
        scene.render.engine = previous_engine
        bpy.utils.unregister_class(FixtureLoader)
    return bpy.data.images["Render Result"]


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
        width, height = _studio_dimensions(args)
        if (result["width"], result["height"]) != (width, height):
            raise RuntimeError(f"Studio render did not produce the requested {width}x{height} output")
    return result


def _run_studio_frame(args):
    from pathlib import Path

    scene = _studio_fixture_scene()
    image = _load_studio_fixture(Path(args["fixture_dir"]) / "frame_0001.exr", args)
    result = _studio_frame_io(scene, image, args)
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
    from pathlib import Path
    import os
    import tempfile
    import time

    length, distinct = args.get("shot_length", SHOT_LENGTH), args.get("distinct", SHOT_DISTINCT)
    if length < 1 or not 1 <= distinct <= len(STUDIO_FIXTURE_FRAMES):
        raise ValueError("Shot length must be positive and distinct master count must be 1..4")
    scene = _studio_fixture_scene()
    keys = STUDIO_FIXTURE_FRAMES[:distinct]
    image, slots = None, []
    _set_exr_format(scene.render.image_settings, "ZIP", "16", multilayer=True)
    frames, header = [], None
    for frame in keys:
        if image is not None:
            if len(image.render_slots) <= len(slots):
                image.render_slots.new()
            image.render_slots.active_index = next(i for i in range(len(image.render_slots)) if i not in slots)
        image = _load_studio_fixture(Path(args["fixture_dir"]) / f"frame_{frame:04d}.exr", args)
        slots.append(image.render_slots.active_index)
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


def _create_studio_fixtures(args):
    """Explicit, one-time preparation only; no benchmark calls this function."""
    from pathlib import Path

    root = Path(args["fixture_dir"])
    root.mkdir(parents=True, exist_ok=True)
    distinct = args.get("distinct", SHOT_DISTINCT)
    if not 1 <= distinct <= len(STUDIO_FIXTURE_FRAMES):
        raise ValueError("Distinct master count must be 1..4")
    keys = STUDIO_FIXTURE_FRAMES[:distinct]
    files = [root / f"frame_{frame:04d}.exr" for frame in keys]
    if any(filepath.exists() for filepath in files):
        raise FileExistsError(f"Refusing to overwrite studio masters: {root}")
    scene = _configure_studio(args)
    scene.render.use_persistent_data = True
    camera = _studio_camera(scene)
    _set_exr_format(scene.render.image_settings, "ZIP", "32", multilayer=True)
    for frame, filepath in zip(keys, files):
        _studio_camera_move(scene, frame, SHOT_LENGTH, camera)
        _studio_render().save_render(str(filepath), scene=scene)
        header = _studio_header(filepath)
        if header["float_channels"] != header["channels"]:
            raise RuntimeError(f"Production master lost float32 precision: {filepath}")
    return {"frames": list(keys), "fixture_dir": str(root)}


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
    expected_width, expected_height = _studio_dimensions(args)
    if (width, height) != (expected_width, expected_height):
        raise ValueError(
            f"Expected a {expected_width}x{expected_height} sequence, got {width}x{height}: {directory}")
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

def _write_read_fixture(scene, image, args):
    import os

    _set_exr_format(scene.render.image_settings, args["codec"], args["depth"],
                    multilayer=args.get("multilayer", False))
    image.save_render(args["filepath"], scene=scene)
    return {"file_bytes": os.path.getsize(args["filepath"])}


def _prepare_synthetic_read(args):
    scene, image = _synthetic_setup(args)
    return _write_read_fixture(scene, image, args)


def _prepare_render_read(args):
    scene, image = _render(args.get("samples", RENDER_SAMPLES))
    return _write_read_fixture(scene, image, args)


def _prepare_studio_read(args):
    from pathlib import Path

    scene = _studio_fixture_scene()
    image = _load_studio_fixture(Path(args["fixture_dir"]) / "frame_0001.exr", args)
    return _write_read_fixture(scene, image, dict(args, multilayer=True))


def _run_file_read(args):
    result = _read_file(args["filepath"], args.get("repeats", REPEATS), args.get("warmup", WARMUP))
    return {"time": result["read"], "first_open_time": result["first_read"], "file_bytes": result["file_bytes"]}


def _run_studio_file_read(args):
    result = _read_file(args["filepath"], args.get("repeats", 3), args.get("warmup", 1), studio=True)
    header = _studio_header(args["filepath"])
    width, height = _studio_dimensions(args)
    if (header["width"], header["height"]) != (width, height):
        raise RuntimeError(f"Studio fixture did not produce the requested {width}x{height} output")
    return {"time": result["read"], "first_open_time": result["first_read"], "file_bytes": result["file_bytes"],
            **{key: header[key] for key in ("channels", "half_channels", "float_channels", "width", "height")}}


def _run_prepared_read(env, prepare, read, args, blender_args=None):
    from pathlib import Path
    import tempfile

    with tempfile.TemporaryDirectory(prefix="openexr_read_") as tmp:
        args = dict(args, filepath=str(Path(tmp) / "fixture.exr"))
        env.run_in_blender(prepare, args, blender_args or [])
        if not Path(args["filepath"]).is_file():
            raise RuntimeError("OpenEXR fixture preparation did not produce a file")
        # run_in_blender is synchronous: the encoder exits before the reader starts.
        result, _ = env.run_in_blender(read, args)
    return result


def _run_synthetic_write(args):
    result = _run_synthetic(args)
    return {"time": result["write"], "file_bytes": result["file_bytes"]}


def _run_render_write(args):
    result = _run_render(args)
    return {"time": result["write"], "file_bytes": result["file_bytes"]}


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
            args = {"codec": self.codec, "depth": self.depth}
            if self.operation == "read":
                return _run_prepared_read(env, _prepare_synthetic_read, _run_file_read, args)
            result, _ = env.run_in_blender(_run_synthetic_write, args)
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
            args = {"codec": self.codec, "depth": self.depth, "multilayer": self.multilayer}
            if self.operation == "render_read":
                return _run_prepared_read(env, _prepare_render_read, _run_file_read, args, [str(self.filepath)])
            function = {"render_write": _run_render_write, "textures_decode": _run_textures_decode}[self.operation]
            result, _ = env.run_in_blender(function, args, [str(self.filepath)])
            return result

    class OpenEXRStudioTest(api.Test):
        def __init__(self, directory, operation, label="", codec="ZIP", depth="16", resolution="4k"):
            self.directory = directory
            self.operation = operation
            self.label = label
            self.codec = codec
            self.depth = depth
            self.resolution = resolution

        def name(self):
            case = f"multilayer_{self.label}_{self.operation}" if self.label else "repeat_100_zip_half"
            return f"{self.directory.name}_{self.resolution}_{case}"

        def category(self):
            return "openexr_studio" if self.resolution == "4k" else f"openexr_studio_{self.resolution}"

        def run(self, env, device_id, gpu_backend):
            args = {"operation": self.operation, "codec": self.codec, "depth": self.depth,
                    "fixture_dir": str(self.directory), "resolution": self.resolution}
            if self.operation == "read":
                return _run_prepared_read(env, _prepare_studio_read, _run_studio_file_read, args)
            function = _run_studio_shot if self.operation == "shot" else _run_studio_frame
            result, _ = env.run_in_blender(function, args)
            return {key: value for key, value in result.items() if isinstance(value, (int, float))}

    class OpenEXRPlaybackTest(api.Test):
        def __init__(self, directory, operation, resolution="4k"):
            self.directory = directory
            self.operation = operation
            self.resolution = resolution

        def name(self):
            return f"{self.directory.parent.name}_{self.resolution}_{self.directory.name}_{self.operation}"

        def category(self):
            return "openexr_studio" if self.resolution == "4k" else f"openexr_studio_{self.resolution}"

        def run(self, env, device_id, gpu_backend):
            args = {"directory": str(self.directory), "operation": self.operation, "resolution": self.resolution}
            result, _ = env.run_in_blender(_run_studio_playback, args)
            return {key: value for key, value in result.items() if isinstance(value, (int, float))}


def generate(env):
    tests = [OpenEXRSyntheticTest(codec, depth, operation)
             for codec, depth in SYNTHETIC_CASES for operation in ("write", "read")]
    for filepath in env.find_blend_files("openexr_render/*"):
        tests += [OpenEXRWorkloadTest(filepath, operation, codec, depth, multilayer)
                  for codec, depth, multilayer in RENDER_CASES for operation in ("render_write", "render_read")]
    for filepath in env.find_blend_files("openexr_textures/*"):
        tests.append(OpenEXRWorkloadTest(filepath, "textures_decode"))
    for resolution in STUDIO_RESOLUTIONS:
        suffix = "" if resolution == "4k" else f"_{resolution}"
        for directory in sorted((env.benchmarks_dir / f"openexr_studio{suffix}").glob("*")):
            if (directory / "frame_0001.exr").is_file():
                tests += [OpenEXRStudioTest(directory, operation, label, codec, depth, resolution)
                          for label, codec, depth in STUDIO_FORMATS for operation in ("write", "read")]
                tests.append(OpenEXRStudioTest(directory, "shot", resolution=resolution))
        for directory in sorted((env.benchmarks_dir / f"openexr_sequence{suffix}").glob("*/*")):
            if directory.is_dir() and directory.name in {label for label, _, _ in SEQUENCE_FORMATS}:
                tests += [OpenEXRPlaybackTest(directory, operation, resolution)
                          for operation in ("decode", "sequencer")]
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
    parser.add_argument("--open-only", metavar="FILE.exr", help="Read a prebuilt EXR without rendering or encoding")
    parser.add_argument("--studio", choices=("frames", "shot", "fixtures", "sequence", "playback"),
                        help="Run fixed-fixture studio I/O, or explicitly create fixtures once")
    parser.add_argument("--resolution", choices=STUDIO_RESOLUTIONS, default="4k",
                        help="Studio resolution (default: 4k); use matching prebuilt fixtures")
    parser.add_argument("--fixture-dir", help="External directory containing lossless float32 production masters")
    parser.add_argument("--seq-dir", help="External sequence fixture root containing piz_half and dwaa_half")
    parser.add_argument("--frames", type=int, default=SEQUENCE_LENGTH)
    parser.add_argument("--shot-length", type=int, default=SHOT_LENGTH)
    parser.add_argument("--distinct", type=int, default=SHOT_DISTINCT)
    parser.add_argument("--percent", type=int, default=100,
                        help="Percentage of the selected studio resolution (smoke tests only)")
    parser.add_argument("--repeats", type=int, default=REPEATS)
    parser.add_argument("--warmup", type=int, default=WARMUP)
    parser.add_argument("--samples", type=int, help="Cycles samples for explicit rendering/fixture creation only")
    args = parser.parse_args(argv)
    if args.repeats < 1 or args.warmup < 0 or args.frames < 1 or args.shot_length < 1 or args.distinct < 1:
        parser.error("Counts must be positive, except warmup which may be zero")
    if not 1 <= args.percent <= 100 or (args.samples is not None and args.samples < 1):
        parser.error("Percent must be 1..100 and samples must be positive")
    if args.resolution != "4k" and not args.studio:
        parser.error("--resolution is only supported with --studio")
    if args.studio and (args.synthetic or args.render or args.textures):
        parser.error("--studio must run separately from --synthetic, --render and --textures")
    if args.open_only and (args.synthetic or args.render or args.textures or args.studio):
        parser.error("--open-only must run separately from all encoding and scene workloads")
    if args.studio in {"sequence", "playback"} and not args.seq_dir:
        parser.error("--seq-dir is required for studio sequence/playback")
    if args.studio in {"frames", "shot", "fixtures"} and not args.fixture_dir:
        parser.error("--fixture-dir is required for studio frames/shot/fixtures")
    if args.distinct > len(STUDIO_FIXTURE_FRAMES):
        parser.error("--distinct cannot exceed the four production masters")
    samples = args.samples or (STUDIO_SAMPLES if args.studio in {"fixtures", "sequence"} else RENDER_SAMPLES)
    options = {"repeats": args.repeats, "warmup": args.warmup, "samples": samples,
               "percent": args.percent, "frames": args.frames, "shot_length": args.shot_length,
               "distinct": args.distinct, "seq_dir": args.seq_dir, "fixture_dir": args.fixture_dir,
               "open_only": args.open_only, "resolution": args.resolution}
    blend = bpy.data.filepath
    output = {"blender": bpy.app.version_string, "build_hash": bpy.app.build_hash.decode(),
              "machine": platform.machine(), "blend": blend, "options": options, "results": {}}
    if args.open_only:
        output["results"]["open_only"] = _read_file(args.open_only, args.repeats, args.warmup)
    # Run the texture test first: rendering replaces image buffers and would change what it measures.
    if args.textures:
        output["results"]["textures"] = _run_textures(options)
    if args.render:
        scene, result_image = _render(samples)
        for codec, depth, multilayer in RENDER_CASES:
            label = "multilayer" if multilayer else "single"
            output["results"][f"render_{label}_{codec.lower()}_{depth}bit"] = _save_render(
                scene, result_image, dict(options, codec=codec, depth=depth, multilayer=multilayer))
    # Synthetic tests reset the scene, so run them after all workloads using the input file.
    if args.synthetic:
        for codec, depth in SYNTHETIC_CASES:
            output["results"][f"exr_{codec.lower()}_{depth}bit"] = _run_synthetic(
                dict(options, codec=codec, depth=depth))
    studio_prefix = "studio" if args.resolution == "4k" else f"studio_{args.resolution}"
    if args.studio == "frames":
        from pathlib import Path
        scene = _studio_fixture_scene()
        image = _load_studio_fixture(Path(args.fixture_dir) / "frame_0001.exr", options)
        for label, codec, depth in STUDIO_FORMATS:
            output["results"][f"{studio_prefix}_multilayer_{label}"] = _studio_frame_io(
                scene, image, dict(options, codec=codec, depth=depth))
    elif args.studio == "shot":
        output["results"][f"{studio_prefix}_shot"] = _run_studio_shot(options)
    elif args.studio == "fixtures":
        output["results"][f"{studio_prefix}_masters"] = _create_studio_fixtures(options)
    elif args.studio == "sequence":
        output["results"][f"{studio_prefix}_sequence_fixture"] = _create_studio_sequence(options)
    elif args.studio == "playback":
        from pathlib import Path
        for label, _, _ in SEQUENCE_FORMATS:
            for operation in ("decode", "sequencer"):
                output["results"][f"{studio_prefix}_{label}_{operation}"] = _run_studio_playback(
                    dict(options, directory=str(Path(args.seq_dir) / label), operation=operation))
    with open(args.output, "w", encoding="utf-8") as stream:
        json.dump(output, stream, indent=2)


if __name__ == "__main__":
    main()
