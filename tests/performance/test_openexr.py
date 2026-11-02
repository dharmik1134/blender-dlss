# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: Apache-2.0

"""Run with: python -m unittest discover -s tests/performance -p test_openexr.py"""

from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from tests import openexr


class ReadEnvironment:
    def __init__(self, fail_read=False, create_fixture=True):
        self.calls = []
        self.fail_read = fail_read
        self.create_fixture = create_fixture

    def run_in_blender(self, function, args, blender_args=None):
        self.calls.append((function, args, blender_args))
        filepath = Path(args["filepath"])
        if len(self.calls) == 1:
            if self.create_fixture:
                filepath.write_bytes(b"\x76\x2f\x31\x01")
            return {}, []
        if not filepath.is_file():
            raise AssertionError("Reader started without a prepared fixture")
        if self.fail_read:
            raise RuntimeError("Reader failed")
        return {"time": 0.1, "file_bytes": filepath.stat().st_size}, []


class OpenEXRReadIsolationTest(unittest.TestCase):
    def test_registered_read_cases_prepare_then_launch_reader_without_scene(self):
        cases = (
            (openexr.OpenEXRSyntheticTest("DWAA", "16", "read"),
             openexr._prepare_synthetic_read, openexr._run_file_read, []),
            (openexr.OpenEXRWorkloadTest(Path("scene.blend"), "render_read", "PIZ", "16", False),
             openexr._prepare_render_read, openexr._run_file_read, ["scene.blend"]),
            (openexr.OpenEXRStudioTest(Path("masters"), "read", "zip_float", "ZIP", "32"),
             openexr._prepare_studio_read, openexr._run_studio_file_read, []),
        )
        for test, prepare, reader, scene_args in cases:
            with self.subTest(test=test.name()):
                env = ReadEnvironment()
                self.assertEqual(test.run(env, "CPU", ""), {"time": 0.1, "file_bytes": 4})
                self.assertEqual(len(env.calls), 2)
                self.assertIs(env.calls[0][0], prepare)
                self.assertEqual(env.calls[0][2], scene_args)
                self.assertIs(env.calls[1][0], reader)
                self.assertIsNone(env.calls[1][2])
                self.assertEqual(env.calls[0][1]["filepath"], env.calls[1][1]["filepath"])
                self.assertFalse(Path(env.calls[1][1]["filepath"]).exists())

    def test_preparation_and_reader_failures_do_not_leave_fixtures(self):
        for env in (ReadEnvironment(fail_read=True), ReadEnvironment(create_fixture=False)):
            with self.subTest(env=env):
                with self.assertRaises(RuntimeError):
                    openexr.OpenEXRSyntheticTest("DWAA", "16", "read").run(env, "CPU", "")
                self.assertFalse(Path(env.calls[0][1]["filepath"]).parent.exists())
                self.assertEqual(len(env.calls), 2 if env.create_fixture else 1)

    def test_open_only_retains_initial_samples_without_encoding(self):
        with tempfile.TemporaryDirectory() as tmp:
            filepath = Path(tmp) / "fixture.exr"
            filepath.write_bytes(b"\x76\x2f\x31\x01")
            images = SimpleNamespace(load=lambda *args, **kwargs: None, remove=lambda image: None)
            with patch.dict(sys.modules, {"bpy": SimpleNamespace(data=SimpleNamespace(images=images)),
                                          "numpy": SimpleNamespace()}), \
                    patch.object(openexr, "_measure", return_value=(2, [10, 4, 2, 1])) as measure, \
                    patch.object(openexr, "_render", side_effect=AssertionError("Unexpected rendering")), \
                    patch.object(openexr, "_set_exr_format", side_effect=AssertionError("Unexpected encoding")):
                result = openexr._read_file(str(filepath), repeats=2, warmup=2)
            self.assertEqual(result["warmup_samples"], [10, 4])
            self.assertEqual(result["read_samples"], [2, 1])
            self.assertEqual(result["first_read"], 10)
            self.assertEqual(result["read"], 1.5)
            self.assertEqual(measure.call_args.args[1:], (4, 0))

    def test_open_only_cli_rejects_mixed_workloads(self):
        for flag in ("--render", "--synthetic", "--textures"):
            argv = ["blender", "--", "--open-only", "fixture.exr", "--output", "unused.json", flag]
            with self.subTest(flag=flag), patch.object(sys, "argv", argv), \
                    patch.dict(sys.modules, {"bpy": SimpleNamespace()}), \
                    patch("sys.stderr"), self.assertRaises(SystemExit) as error:
                openexr.main()
            self.assertEqual(error.exception.code, 2)

    def test_multilayer_decode_needs_no_single_image_pixels(self):
        with tempfile.TemporaryDirectory() as tmp:
            filepath = Path(tmp) / "fixture.exr"
            filepath.write_bytes(b"\x76\x2f\x31\x01")
            for image_type in ("MULTILAYER", "IMAGE"):
                image = SimpleNamespace(type=image_type, size=(0, 0))
                images = SimpleNamespace(load=Mock(return_value=image), remove=Mock())
                with self.subTest(image_type=image_type), \
                        patch.dict(sys.modules, {"bpy": SimpleNamespace(data=SimpleNamespace(images=images)),
                                                 "numpy": SimpleNamespace()}):
                    if image_type == "MULTILAYER":
                        result = openexr._read_file(str(filepath), repeats=1, warmup=0)
                        self.assertEqual(len(result["read_samples"]), 1)
                    else:
                        with self.assertRaisesRegex(RuntimeError, "decoded no pixels"):
                            openexr._read_file(str(filepath), repeats=1, warmup=0)
                    images.remove.assert_called_once_with(image)


if __name__ == "__main__":
    unittest.main()
