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
logger.setLevel( logging.DEBUG )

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
        pass

    def tearDown(self):
        self._tempdir.cleanup()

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

    def run_exporter_type_tests(self, name, file_ending):
        with self.subTest(name="empty_path"):
            with self.assertRaises(RuntimeError) as cm:
                self.run_export_test(f"empty_path.{name}")
            self.assertEqual(cm.exception.args[0], "Error: Cannot open file \n")

        with self.subTest(name="invalid_path"):
            with self.assertRaises(RuntimeError):
                self.run_export_test(f"invalid_path.{name}")

        with self.subTest(name="current_frame"):
            self.run_export_test("single_path.text", frames_mode='CURRENT_FRAME')

            expected_filepath = pathlib.Path(bpy.path.abspath(f"//test.{file_ending}"))
            self.assertTrue(expected_filepath.exists())
            with expected_filepath.open() as f:
                self.assertEqual(f.read(), "hello")
            expected_filepath.unlink()
            self.assertFalse(expected_filepath.exists())

    def test_text(self):
        self.run_exporter_type_tests("text", "txt")


def main():
    import sys
    sys.argv = [__file__] + (sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])
    unittest.main()


if __name__ == "__main__":
    main()
