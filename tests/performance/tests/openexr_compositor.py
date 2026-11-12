# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: Apache-2.0

"""
Interactive compositor playback of OpenEXR image sequences.

Uses the sequence fixtures of the OpenEXR studio tests (see ``openexr.py``):

- ``openexr_sequence/<name>/<codec>/frame_0001.exr`` ... (4K, category ``openexr_compositor``).
- ``openexr_sequence_1080p/<name>/<codec>/frame_0001.exr`` ... (category ``openexr_compositor_1080p``).

Any codec directory is used, e.g. ``piz_half``, ``dwaa_half`` or ``dwab_half``.

The test runs with a window, like ``eevee.py``. An Image node (EXR sequence, auto refresh) feeds a Viewer node
and the compositor node editor shows the backdrop, so the interactive compositor runs for every frame. Playback
runs unlimited (scene FPS 1000, no frame dropping) for several play-throughs after the first frame is composited.

- ``fps``: first play-through, where every frame is decoded and composited. This is what users see first and
  after every node edit, which clears the cache.
- ``replay_fps``: mean of the later play-throughs.

``..._compositor_<window>`` tests keep the compositor frames cache at the factory default (off).
``..._compositor_cached_<window>`` tests enable it, so later play-throughs replay cached frames.

The window size changes how much of the backdrop is drawn. Each test runs once per window size, by default
1024x768 (the size used by other interactive performance tests) and 1920x1080. Set the environment variable
``BLENDER_OPENEXR_COMPOSITOR_WINDOWS`` to a comma-separated list of ``<width>x<height>`` sizes and/or
``maximized`` to choose others, e.g. ``1024x768,1920x1080,maximized``. The window size Blender actually
created is reported as ``window_width`` and ``window_height``, since maximized depends on the display.

The same code can run outside the benchmark framework, for A/B comparisons of two builds:

  blender --factory-startup -noaudio [--window-geometry 0 0 1920 1080 | --window-maximized] \\
      --python openexr_compositor.py -- \\
      --seq-dir sequence_dir/piz_half --device GPU --output result.json [--cache on] [--plays 3]
"""

try:
    import api
except ImportError:
    # Running directly inside Blender, outside the benchmark framework.
    api = None

LOG_KEY = "OPENEXR_COMPOSITOR: "
PLAYS = 3
SETUP_TIMEOUT_SECONDS = 120
STALL_TIMEOUT_SECONDS = 60
RESOLUTIONS = {"4k": (3840, 2160), "1080p": (1920, 1080)}
WINDOWS_ENVIRONMENT_VARIABLE = "BLENDER_OPENEXR_COMPOSITOR_WINDOWS"
DEFAULT_WINDOWS = ("1024x768", "1920x1080")


def _window_names():
    import os
    import re

    value = os.environ.get(WINDOWS_ENVIRONMENT_VARIABLE, "")
    names = [name.strip().lower() for name in value.split(",") if name.strip()] or list(DEFAULT_WINDOWS)
    for name in names:
        if name != "maximized" and not re.fullmatch(r"[1-9][0-9]*x[1-9][0-9]*", name):
            raise ValueError(f"{WINDOWS_ENVIRONMENT_VARIABLE}: expected <width>x<height> or maximized, got {name!r}")
    return list(dict.fromkeys(names))


def _window_arguments(window):
    # Passed after the framework's own --window-geometry, which they override.
    if window == "maximized":
        return ["--window-maximized"]
    width, height = window.split("x")
    return ["--window-geometry", "0", "0", width, height]


def _run(args):
    import functools
    import time
    import bpy

    state = {"args": args, "start": time.perf_counter(), "stage": "setup", "frames": [], "composites": [],
             "composite_start": None, "plays": 0, "kicked": False}
    bpy.app.timers.register(functools.partial(_setup, state), first_interval=1.0)


def _setup(state):
    import functools
    from pathlib import Path
    import bpy

    args = state["args"]
    try:
        directory = Path(args["directory"])
        files = sorted(directory.glob("frame_*.exr"))
        expected = [directory / f"frame_{frame:04d}.exr" for frame in range(1, len(files) + 1)]
        if len(files) < 2 or files != expected:
            raise ValueError(f"Expected contiguous frame_0001.exr, frame_0002.exr, ... in {directory}")

        context = bpy.context
        scene = context.scene
        image = bpy.data.images.load(str(files[0]), check_existing=False)
        # Read the size before switching to a sequence: a sequence has no size until a frame is loaded.
        width, height = image.size
        image.source = 'SEQUENCE'
        if args.get("resolution") and (width, height) != RESOLUTIONS[args["resolution"]]:
            raise ValueError(f"Expected a {args['resolution']} sequence, got {width}x{height}: {directory}")

        render = scene.render
        render.resolution_x, render.resolution_y, render.resolution_percentage = width, height, 100
        render.compositor_device = args["device"]
        if args.get("cache") is not None:
            render.use_compositor_frames_cache = args["cache"]
        render.use_compositing, render.use_sequencer = True, False
        render.fps = 1000
        scene.sync_mode = 'NONE'
        scene.frame_start, scene.frame_end, scene.frame_current = 1, len(files), 1

        tree = bpy.data.node_groups.new("OpenEXR Compositor", 'CompositorNodeTree')
        if hasattr(scene, "compositor_effects"):
            scene.compositor_effects.new("OpenEXR Compositor").node_group = tree
        else:
            scene.compositing_node_group = tree
        node = tree.nodes.new('CompositorNodeImage')
        node.image = image
        node.frame_duration, node.frame_start, node.frame_offset = len(files), 1, 0
        node.use_auto_refresh = True
        viewer = tree.nodes.new('CompositorNodeViewer')
        tree.links.new(node.outputs[0], viewer.inputs[0])

        # Show the Viewer output as backdrop in the largest area, so it is composited on every frame.
        window = context.window or context.window_manager.windows[0]
        area = max(window.screen.areas, key=lambda area: area.width * area.height)
        area.type = 'NODE_EDITOR'
        space = area.spaces.active
        space.tree_type = 'CompositorNodeTree'
        space.node_tree = tree
        space.show_backdrop = True

        state["handlers"] = (
            (bpy.app.handlers.composite_pre, functools.partial(_composite_pre, state)),
            (bpy.app.handlers.composite_post, functools.partial(_composite_post, state)),
            (bpy.app.handlers.frame_change_post, functools.partial(_frame_change, state)),
        )
        for handlers, handler in state["handlers"]:
            handlers.append(handler)
        state["stage"] = "wait_viewer"
        bpy.app.timers.register(functools.partial(_wait_viewer, state), first_interval=0.2)
    except Exception as ex:
        _finish(state, error=f"setup: {ex!r}")
    return None


def _composite_pre(state, *_):
    import time
    state["composite_start"] = time.perf_counter()


def _composite_post(state, *_):
    import time
    if state["composite_start"] is not None:
        state["composites"].append(time.perf_counter() - state["composite_start"])
        state["composite_start"] = None


def _frame_change(state, scene, *_):
    import functools
    import time
    import bpy

    if state["stage"] != "record":
        return
    state["frames"].append((time.perf_counter(), scene.frame_current))
    if scene.frame_current == scene.frame_end:
        state["plays"] += 1
        if state["plays"] >= state["args"].get("plays", PLAYS):
            state["stage"] = "finishing"
            # Quitting from inside the frame change handler is not safe.
            bpy.app.timers.register(functools.partial(_finish, state), first_interval=0.01)


def _wait_viewer(state):
    import functools
    import time
    import bpy

    try:
        scene = bpy.context.scene
        if time.perf_counter() - state["start"] > SETUP_TIMEOUT_SECONDS:
            _finish(state, error="timeout waiting for the first composite")
            return None
        # Wait until frame 1 has been composited once (cold) before recording.
        if not state["composites"]:
            if not state["kicked"]:
                state["kicked"] = True
                scene.frame_set(2)
                scene.frame_set(1)
            return 0.2
        state["composites"].clear()
        state["frames"].clear()
        state["stage"] = "record"
        scene.frame_set(1)
        state["frames"].append((time.perf_counter(), 1))
        bpy.app.timers.register(functools.partial(_watchdog, state), first_interval=5.0)
        bpy.ops.screen.animation_play()
    except Exception as ex:
        _finish(state, error=f"start: {ex!r}")
    return None


def _watchdog(state):
    import time

    if state["stage"] != "record":
        return None
    if state["frames"] and time.perf_counter() - state["frames"][-1][0] > STALL_TIMEOUT_SECONDS:
        _finish(state, error="playback stalled")
        return None
    return 5.0


def _results(state, scene):
    import bpy

    # Split frame timestamps into play-throughs at the wrap from the last frame to the first.
    plays = []
    current = []
    for timestamp, frame in state["frames"]:
        current.append(timestamp)
        if frame == scene.frame_end:
            plays.append(current)
            current = []
    fps = [(len(play) - 1) / (play[-1] - play[0]) for play in plays if len(play) > 1 and play[-1] > play[0]]
    if not fps:
        raise RuntimeError("No complete play-through was recorded")
    composites = state["composites"]
    window = bpy.context.window_manager.windows[0]
    result = {"fps": fps[0], "first_play_time": plays[0][-1] - plays[0][0],
              "frames": scene.frame_end - scene.frame_start + 1, "composites": len(composites),
              "window_width": window.width, "window_height": window.height}
    if len(fps) > 1:
        result["replay_fps"] = sum(fps[1:]) / len(fps[1:])
    if composites:
        result["composite_time"] = sum(composites) / len(composites)
    return result, fps


def _finish(state, error=None):
    import json
    import bpy

    if state["stage"] == "finished":
        return None
    state["stage"] = "finished"
    try:
        bpy.ops.screen.animation_cancel(restore_frame=False)
    except Exception:
        pass
    for handlers, handler in state.get("handlers", ()):
        if handler in handlers:
            handlers.remove(handler)

    scene = bpy.context.scene
    output = {"error": error} if error else {}
    plays = []
    if not error:
        try:
            output, plays = _results(state, scene)
        except Exception as ex:
            output = {"error": repr(ex)}
    print(f"{LOG_KEY}{json.dumps(output)}", flush=True)

    args = state["args"]
    if args.get("output"):
        with open(args["output"], "w", encoding="utf-8") as stream:
            json.dump({"blender": bpy.app.version_string, "build_hash": bpy.app.build_hash.decode(),
                       "directory": args["directory"], "device": args["device"],
                       "frames_cache": scene.render.use_compositor_frames_cache,
                       "plays_fps": plays, "result": output}, stream, indent=2)
    bpy.ops.wm.quit_blender()
    return None


if api is not None:
    class OpenEXRCompositorTest(api.Test):
        def __init__(self, directory, resolution, cache, window):
            self.directory = directory
            self.resolution = resolution
            self.cache = cache
            self.window = window

        def name(self):
            suffix = "_cached" if self.cache else ""
            return (f"{self.directory.parent.name}_{self.resolution}_{self.directory.name}_compositor"
                    f"{suffix}_{self.window}")

        def category(self):
            return "openexr_compositor" if self.resolution == "4k" else f"openexr_compositor_{self.resolution}"

        def use_device(self):
            return True

        def supported_device_types(self):
            return ["CPU", "METAL", "VULKAN", "OPENGL"]

        def use_background(self):
            return False

        def run(self, env, device_id, gpu_backend):
            import json

            device_type = device_id.split('_')[0]
            blender_args = []
            if device_type != 'CPU':
                blender_args = api.test.Test.blender_gpu_arguments(device_id, gpu_backend)
            blender_args += _window_arguments(self.window)
            args = {"directory": str(self.directory), "resolution": self.resolution,
                    "device": 'CPU' if device_type == 'CPU' else 'GPU', "cache": True if self.cache else None}

            _, log = env.run_in_blender(_run, args, blender_args, foreground=True)
            for line in log:
                if line.startswith(LOG_KEY):
                    result = json.loads(line[len(LOG_KEY):])
                    if "error" in result:
                        raise Exception(result["error"])
                    return result

            raise Exception("No compositor playback result found in log.")

    def generate(env):
        windows = _window_names()
        tests = []
        for resolution in RESOLUTIONS:
            suffix = "" if resolution == "4k" else f"_{resolution}"
            for directory in sorted((env.benchmarks_dir / f"openexr_sequence{suffix}").glob("*/*")):
                if (directory / "frame_0001.exr").is_file():
                    tests += [OpenEXRCompositorTest(directory, resolution, cache, window)
                              for cache in (False, True) for window in windows]
        return tests


def main():
    """Standalone mode: run one sequence and write the result to a JSON file."""
    import argparse
    import sys

    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seq-dir", required=True, help="Directory with frame_0001.exr, frame_0002.exr, ...")
    parser.add_argument("--device", choices=("CPU", "GPU"), default="GPU")
    parser.add_argument("--cache", choices=("default", "on", "off"), default="default",
                        help="Compositor frames cache (default: keep the scene setting)")
    parser.add_argument("--plays", type=int, default=PLAYS)
    parser.add_argument("--output", required=True)
    args = parser.parse_args(argv)
    if args.plays < 1:
        parser.error("--plays must be positive")
    _run({"directory": args.seq_dir, "device": args.device, "plays": args.plays, "output": args.output,
          "cache": {"default": None, "on": True, "off": False}[args.cache]})


if __name__ == "__main__":
    main()
