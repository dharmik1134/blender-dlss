# SPDX-FileCopyrightText: 2009-2022 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later


import pathlib
import sys
import tempfile
import unittest
import bpy
from mathutils import Vector
import logging


logging.basicConfig( stream=sys.stderr )
logger = logging.getLogger("test")
logger.setLevel( logging.WARNING )

def select_nodes(tree, selected_nodes, active_node=None):
    for node in tree.nodes:
        node.select = False
    for node in selected_nodes:
        node.select = True
    tree.nodes.active = active_node if active_node else (selected_nodes[0] if selected_nodes else None)


# Provide a valid context override to run node editor operators
def node_editor_context_override(context, active_object, tree, selected_nodes=[], active_node=None):
    window = context.window if context.window else next(
        window for window in context.window_manager.windows if window.screen is not None)
    screen = context.screen if context.screen else window.screen
    area = next(area for area in screen.areas if area.type == 'NODE_EDITOR')
    region = next(region for region in area.regions if region.type == 'WINDOW')
    space = area.spaces[0]

    # Explicitly set the space tree, otherwise requires a context update to ensure
    # that the space tree matches the active modifier tree.
    space.node_tree = tree
    # Relying on context.selected_nodes and context.active_node does not work for many/most node operators
    # because they rely on actual selected/active nodes in the tree, rather than the context.
    select_nodes(tree, selected_nodes, active_node)

    context_override = context.copy()
    context_override["window"] = window
    context_override["screen"] = screen
    context_override["area"] = area
    context_override["region"] = region
    context_override["space_data"] = space
    context_override["selected_nodes"] = selected_nodes
    context_override["active_node"] = tree.nodes.active
    context_override["active_object"] = active_object
    return context.temp_override(**context_override)


class GeoNodeExportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tempdir = tempfile.TemporaryDirectory()
        cls.tempdir = pathlib.Path(cls._tempdir.name)

    def setUp(self):
        self.temp_files = []

    def tearDown(self):
        self._tempdir.cleanup()
        for file in self.temp_files:
            file.unlink()
        self.temp_files = []

    def run_export_test(self, node_name, **kwargs):
        ob = bpy.data.objects["test_object"]
        self.assertIsNotNone(ob)
        modifier = ob.modifiers["ExportTest"]
        self.assertIsNotNone(modifier)
        tree = modifier.node_group
        self.assertIsNotNone(tree)
        node = tree.nodes[node_name]
        self.assertIsNotNone(node)

        with node_editor_context_override(bpy.context, ob, tree, selected_nodes=[node]):
            export_id, valid_id = bpy.context.space_data.find_nested_node_id(modifier, node)
            self.assertTrue(valid_id)
            bpy.ops.object.geometry_node_export_single(
                session_uid=ob.session_uid,
                modifier_name=modifier.name,
                export_id=export_id,
                **kwargs
            )

    def add_temp_files(self, relpaths):
        expected_filepaths = [pathlib.Path(bpy.path.abspath(p)) for p in relpaths]
        # Add all files for cleanup before asserting to ensure they all get removed.
        for p in expected_filepaths:
            if p.exists():
                self.temp_files.append(p)
        return expected_filepaths

    def validate_text_file(self, filepath, text, expected_exists=True):
        self.assertEqual(filepath.exists(), expected_exists)
        if expected_exists:
            with filepath.open() as f:
                self.assertEqual(f.read(), text)

    def validate_obj_file(self, filepath, expected_exists=True):
        self.assertEqual(filepath.exists(), expected_exists)
        # if expected_exists:
        #    with expected_filepath.open() as f:
        #        self.assertEqual(f.read(), text)

    def validate_mtl_file(self, filepath, expected_exists=True):
        self.assertEqual(filepath.exists(), expected_exists)
        # if expected_exists:
        # with expected_filepath.open() as f:
        #     self.assertEqual(f.read(), text)


    #### Text export.

    def test_text_empty_path(self):
        with self.assertRaises(RuntimeError) as cm:
            self.run_export_test("empty_path.text")
        self.assertEqual(cm.exception.args[0], "Error: Cannot open file \n")

    def test_text_invalid_path(self):
        with self.assertRaises(RuntimeError):
            self.run_export_test("invalid_path.text")

    def test_text_empty_data(self):
        self.run_export_test("empty_data.text", frames_mode='CURRENT_FRAME')
        txt = self.add_temp_files(["//test.txt"])[0]
        self.validate_text_file(txt, "")

    def test_text_current_frame(self):
        self.run_export_test("single_path.text", frames_mode='CURRENT_FRAME')
        txt = self.add_temp_files(["//test.txt"])[0]
        self.validate_text_file(txt, "hello")

    def test_text_scene_range(self):
        self.assertEqual(bpy.context.scene.frame_start, 1)
        self.assertEqual(bpy.context.scene.frame_end, 10)
        self.run_export_test("anim_path.text", frames_mode='SCENE_RANGE')
        files = self.add_temp_files(f"//test_{frame}.txt" for frame in range(1, 11))
        for f in files:
            self.validate_text_file(f, "hello")

    def test_text_custom_range(self):
        self.run_export_test(f"anim_path.text", frames_mode='CUSTOM_RANGE', start_frame=5, end_frame=15)
        files = self.add_temp_files(f"//test_{frame}.txt" for frame in range(5, 16))
        for f in files:
            self.validate_text_file(f, "hello")

    def test_text_path_too_long(self):
        with self.assertRaises(RuntimeError) as cm:
            self.run_export_test("path_too_long.text")
        self.assertEqual(cm.exception.args[0], "Error: File path too long\n")

    def test_text_overwrite_error(self):
        self.run_export_test("single_path.text")
        txt = self.add_temp_files(["//test.txt"])[0]
        self.validate_text_file(txt, "hello")
        with self.assertRaises(RuntimeError) as cm:
            self.run_export_test("single_path.text")
        self.assertEqual(cm.exception.args[0], "Error: File exists, overwrite disabled\n")

    def test_text_overwrite_allowed(self):
        self.run_export_test("single_path.text")
        txt = self.add_temp_files(["//test.txt"])[0]
        self.validate_text_file(txt, "hello")
        self.run_export_test("single_path.text", overwrite=True)
        self.validate_text_file(txt, "hello")


    #### OBJ export.

    def test_obj_empty_path(self):
        with self.assertRaises(RuntimeError) as cm:
            self.run_export_test(f"empty_path.obj")
        self.assertEqual(cm.exception.args[0], "Error: Cannot open file \n")

    def test_obj_invalid_path(self):
        with self.assertRaises(RuntimeError):
            self.run_export_test("invalid_path.obj")

    def test_obj_empty_data(self):
        self.run_export_test("empty_data.obj", frames_mode='CURRENT_FRAME')
        obj, mtl = self.add_temp_files(["//test.obj", "//test.mtl"])
        self.validate_obj_file(obj, False)
        self.validate_mtl_file(mtl, False)

    def test_obj_current_frame(self):
        self.run_export_test("single_path.obj", frames_mode='CURRENT_FRAME')
        obj, mtl = self.add_temp_files(["//test.obj", "//test.mtl"])
        self.validate_obj_file(obj)
        self.validate_mtl_file(mtl)

    def test_obj_scene_range(self):
        self.assertEqual(bpy.context.scene.frame_start, 1)
        self.assertEqual(bpy.context.scene.frame_end, 10)
        self.run_export_test("anim_path.obj", frames_mode='SCENE_RANGE')
        obj_files = self.add_temp_files(f"//test_{frame}.obj" for frame in range(1, 11))
        mtl_files = self.add_temp_files(f"//test_{frame}.mtl" for frame in range(1, 11))
        for obj, mtl in zip(obj_files, mtl_files):
            self.validate_obj_file(obj)
            self.validate_mtl_file(mtl)

    def test_obj_custom_range(self):
        self.run_export_test(f"anim_path.obj", frames_mode='CUSTOM_RANGE', start_frame=5, end_frame=15)
        obj_files = self.add_temp_files(f"//test_{frame}.obj" for frame in range(5, 16))
        mtl_files = self.add_temp_files(f"//test_{frame}.mtl" for frame in range(5, 16))
        logger.info(f"MTL FILES: {mtl_files}")
        for obj, mtl in zip(obj_files, mtl_files):
            self.validate_obj_file(obj)
            self.validate_mtl_file(mtl)


def main():
    import sys
    sys.argv = [__file__] + (sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])
    unittest.main()


if __name__ == "__main__":
    main()
