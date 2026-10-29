# SPDX-FileCopyrightText: 2025 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
Tests for USD Direct Job System

These tests verify the job scheduling and lifecycle management
for USD background conversion.
"""

import bpy
import os
import sys
import unittest
from pathlib import Path


def get_test_file_path(filename):
    """Get absolute path to a test USD file."""
    test_files_dir = Path(__file__).parent.parent / "files" / "usd"
    return str(test_files_dir / filename)


def require_test_file(test_case, filename):
    filepath = get_test_file_path(filename)
    if not os.path.exists(filepath):
        test_case.fail(f"In-repo USD test file not found: {filepath}")
    return filepath


def add_scene_source(test_case, name="UsdSource"):
    """Add a USD importer Collection and reference it from the scene as its background."""
    scene = bpy.context.scene
    collection = bpy.data.collections.new(name)
    scene.collection.children.link(collection)
    layer_collection = bpy.context.view_layer.layer_collection.children[name]
    bpy.context.view_layer.active_layer_collection = layer_collection
    test_case.assertEqual(bpy.ops.collection.importer_add(name="IO_FH_usd"), {'FINISHED'})
    scene.usd_background_collection = collection
    return collection.importer


class TestUSDDirectJobScheduling(unittest.TestCase):
    """Importer settings of a scene-referenced Collection."""

    def setUp(self):
        bpy.ops.wm.read_homefile(use_empty=True)
        self.scene = bpy.context.scene
        self.importer = add_scene_source(self)

    def test_stage_filepath_change_clears_stale_prim(self):
        """Verify changing files replaces the prim of the previous file."""
        first_path = require_test_file(self, "compare/prim-hierarchy.usda")
        second_path = require_test_file(self, "usd_dome_light_1_stageY_poleDefault.usda")

        self.importer.display_disabled = True
        self.importer.filepath = first_path

        self.importer.stage_prim_path = "/World/Plane"
        self.importer.filepath = second_path

        self.assertEqual(self.importer.stage_prim_path, "/root")
        self.assertTrue(self.importer.prim_paths)
        self.assertTrue(all(prim.path.startswith("/root") for prim in self.importer.prim_paths))

    def test_stage_filepath_same_path_preserves_selected_prim(self):
        """Verify reassigning the same file does not discard the selected prim."""
        test_path = require_test_file(self, "compare/prim-hierarchy.usda")

        self.importer.display_disabled = True
        self.importer.filepath = test_path
        self.importer.stage_prim_path = "/World/Plane"
        self.importer.filepath = test_path

        self.assertEqual(self.importer.stage_prim_path, "/World/Plane")

    def test_importer_default_prim_fills_once_and_stays_cleared(self):
        """The default prim is applied when the path changes and left alone afterwards."""
        first_path = require_test_file(self, "compare/prim-hierarchy.usda")
        second_path = require_test_file(self, "usd_dome_light_1_stageY_poleDefault.usda")

        self.importer.display_disabled = True
        self.importer.filepath = first_path
        self.assertEqual(self.importer.stage_prim_path, "/World")

        self.importer.stage_prim_path = ""
        self.assertEqual(len(self.importer.prim_paths) > 0, True)
        self.assertEqual(self.importer.stage_prim_path, "")

        self.importer.filepath = second_path
        self.assertEqual(self.importer.stage_prim_path, "/root")

    def test_importer_reload_picks_up_changed_file(self):
        """Reload drops the cached stage so edits on disk reach the prim list."""
        import tempfile
        with tempfile.TemporaryDirectory() as tmp_dir:
            path = os.path.join(tmp_dir, "reload.usda")

            def write_stage(prim_name):
                with open(path, "w") as f:
                    f.write('#usda 1.0\n(\n    defaultPrim = "%s"\n)\n\n'
                            'def Xform "%s"\n{\n}\n' % (prim_name, prim_name))

            write_stage("Before")
            self.importer.display_disabled = True
            self.importer.filepath = path
            self.assertIn("/Before", [prim.path for prim in self.importer.prim_paths])

            write_stage("After")
            os.utime(path, (os.stat(path).st_atime + 10, os.stat(path).st_mtime + 10))
            self.assertEqual(bpy.ops.collection.usd_importer_reload(), {'FINISHED'})
            paths = [prim.path for prim in self.importer.prim_paths]
            self.assertIn("/After", paths)
            self.assertNotIn("/Before", paths)

    def test_scene_save_load_preserves_settings(self):
        """Verify the scene reference and importer stage settings survive saving/loading."""
        self.importer.display_disabled = True
        self.importer.auto_update = True
        self.importer.filepath = "/test/stage.usd"
        self.importer.stage_prim_path = "/Root"

        import tempfile
        with tempfile.NamedTemporaryFile(suffix=".blend", delete=False) as tmp:
            tmp_path = tmp.name

        try:
            bpy.ops.wm.save_as_mainfile(filepath=tmp_path)
            bpy.ops.wm.open_mainfile(filepath=tmp_path)

            importer = bpy.context.scene.usd_background_collection.importer
            self.assertTrue(importer.display_disabled)
            self.assertTrue(importer.auto_update)
            self.assertEqual(importer.filepath, "/test/stage.usd")
            self.assertEqual(importer.stage_prim_path, "/Root")
        finally:
            if os.path.exists(tmp_path):
                os.unlink(tmp_path)


class TestUSDDirectStageLoad(unittest.TestCase):
    """Stage load reporting; in --background the load completes synchronously."""

    def setUp(self):
        bpy.ops.wm.read_homefile(use_empty=True)
        self.scene = bpy.context.scene
        self.importer = add_scene_source(self)

    def tearDown(self):
        self.importer.display_disabled = True

    def start_stage_load(self):
        test_file = require_test_file(self, "compare/prim-hierarchy.usda")
        self.importer.display_disabled = False
        self.importer.filepath = test_file
        self.assertEqual(self.importer.error_state, "NONE")

    def assert_loaded(self, expected_prims):
        _ = bpy.context.evaluated_depsgraph_get()
        self.assertEqual(self.importer.error_state, "NONE")
        self.assertEqual(self.importer.load_state, "LOADED")
        self.assertEqual(self.importer.loaded_prims, expected_prims)
        self.assertEqual(self.importer.total_prims, expected_prims)

    def test_stage_load_reports_prim_counts(self):
        self.start_stage_load()
        self.assert_loaded(3)

    def test_settings_change_reloads_selected_prim(self):
        self.start_stage_load()
        self.assert_loaded(3)

        self.importer.stage_prim_path = "/World/Plane"
        self.assert_loaded(1)
        self.assertEqual(self.importer.stage_prim_path, "/World/Plane")


class TestUSDDirectImporterSettings(unittest.TestCase):
    """Display settings and load status on the Collection importer."""

    def setUp(self):
        bpy.ops.wm.read_homefile(use_empty=True)
        self.collection = bpy.data.collections.new("USDImport")
        bpy.context.scene.collection.children.link(self.collection)
        layer_collection = bpy.context.view_layer.layer_collection.children["USDImport"]
        bpy.context.view_layer.active_layer_collection = layer_collection
        self.assertEqual(bpy.ops.collection.importer_add(name="IO_FH_usd"), {'FINISHED'})
        self.importer = self.collection.importer

    def test_importer_display_settings_save_and_load(self):
        self.importer.display_disabled = True
        self.importer.auto_update = True
        self.importer.display_purpose = {'PROXY', 'GUIDE'}

        import tempfile
        with tempfile.NamedTemporaryFile(suffix=".blend", delete=False) as tmp:
            tmp_path = tmp.name
        try:
            bpy.ops.wm.save_as_mainfile(filepath=tmp_path)
            bpy.ops.wm.open_mainfile(filepath=tmp_path)
            importer = bpy.data.collections["USDImport"].importer
            self.assertTrue(importer.display_disabled)
            self.assertTrue(importer.auto_update)
            self.assertEqual(importer.display_purpose, {'PROXY', 'GUIDE'})
        finally:
            if os.path.exists(tmp_path):
                os.unlink(tmp_path)

    def test_importer_load_status_is_readonly(self):
        for name, value in (("error_state", "NONE"), ("load_state", "LOADING"),
                            ("loaded_prims", 1), ("total_prims", 1)):
            with self.assertRaises(AttributeError, msg=name):
                setattr(self.importer, name, value)
        self.assertEqual(self.importer.error_state, "NONE")
        self.assertEqual(self.importer.load_state, "IDLE")

    def test_importer_purpose_never_empty(self):
        self.assertEqual(self.importer.display_purpose, {'RENDER'})
        self.importer.display_purpose = set()
        self.assertEqual(self.importer.display_purpose, {'RENDER'})


class TestUSDDirectSceneBackgroundCollection(unittest.TestCase):
    """Scene.usd_background_collection references a USD importer Collection."""

    def setUp(self):
        bpy.ops.wm.read_homefile(use_empty=True)
        self.scene = bpy.context.scene

    def _make_collection(self, name, importer_name):
        collection = bpy.data.collections.new(name)
        self.scene.collection.children.link(collection)
        layer_collection = bpy.context.view_layer.layer_collection.children[name]
        bpy.context.view_layer.active_layer_collection = layer_collection
        if importer_name:
            self.assertEqual(bpy.ops.collection.importer_add(name=importer_name), {'FINISHED'})
        return collection

    def test_scene_background_collection_poll_rejects_non_usd_collections(self):
        self.assertIsNone(self.scene.usd_background_collection)
        usd = self._make_collection("UsdSource", "IO_FH_usd")
        fbx = self._make_collection("FbxSource", "IO_FH_fbx")
        plain = self._make_collection("Plain", None)

        for rejected in (fbx, plain):
            with self.assertRaises(RuntimeError, msg=rejected.name):
                self.scene.usd_background_collection = rejected
            self.assertIsNone(self.scene.usd_background_collection)

        self.scene.usd_background_collection = usd
        self.assertEqual(self.scene.usd_background_collection, usd)
        self.scene.usd_background_collection = None
        self.assertIsNone(self.scene.usd_background_collection)

    def test_scene_background_collection_survives_save_and_load(self):
        usd = self._make_collection("UsdSource", "IO_FH_usd")
        self.scene.usd_background_collection = usd
        # Unlinked from the hierarchy: the scene reference alone must keep it alive.
        self.scene.collection.children.unlink(usd)

        import tempfile
        with tempfile.NamedTemporaryFile(suffix=".blend", delete=False) as tmp:
            tmp_path = tmp.name
        try:
            bpy.ops.wm.save_as_mainfile(filepath=tmp_path)
            bpy.ops.wm.open_mainfile(filepath=tmp_path)
            scene = bpy.context.scene
            self.assertIsNotNone(scene.usd_background_collection)
            self.assertEqual(scene.usd_background_collection.name, "UsdSource")
            self.assertIsNotNone(scene.usd_background_collection.importer)
        finally:
            if os.path.exists(tmp_path):
                os.unlink(tmp_path)

    def test_importer_path_set_before_any_placement_fills_prim_and_loads_later(self):
        """A path set while no scene shows the Collection still fills the prim list."""
        import tempfile
        collection = self._make_collection("UsdSource", "IO_FH_usd")
        importer = collection.importer
        importer.filepath = require_test_file(self, "compare/prim-hierarchy.usda")
        self.assertTrue(importer.stage_prim_path)
        self.assertTrue(importer.prim_paths)

        self.scene.usd_background_collection = collection
        _ = bpy.context.evaluated_depsgraph_get()
        self.assertEqual(importer.load_state, "LOADED")

        with tempfile.NamedTemporaryFile(suffix=".blend", delete=False) as tmp:
            tmp_path = tmp.name
        try:
            bpy.ops.wm.save_as_mainfile(filepath=tmp_path)
            bpy.ops.wm.open_mainfile(filepath=tmp_path)
            _ = bpy.context.evaluated_depsgraph_get()
            reopened = bpy.context.scene.usd_background_collection.importer
            # The initial-load scan runs only with the USD Direct system (GUI); it requests every
            # placed source whose settings are enabled and have a stage prim.
            self.assertTrue(reopened.stage_prim_path)
            self.assertFalse(reopened.display_disabled)
        finally:
            if os.path.exists(tmp_path):
                os.unlink(tmp_path)


def suite():
    """Return test suite for USD Direct job system."""
    loader = unittest.TestLoader()
    suite = unittest.TestSuite()
    suite.addTests(loader.loadTestsFromTestCase(TestUSDDirectJobScheduling))
    suite.addTests(loader.loadTestsFromTestCase(TestUSDDirectStageLoad))
    suite.addTests(loader.loadTestsFromTestCase(TestUSDDirectImporterSettings))
    suite.addTests(loader.loadTestsFromTestCase(TestUSDDirectSceneBackgroundCollection))
    return suite


if __name__ == "__main__":
    runner = unittest.TextTestRunner(verbosity=2)
    result = runner.run(suite())
    sys.exit(0 if result.wasSuccessful() else 1)
