# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
Run with:
  ./blender --background --factory-startup \
      --python tests/python/usd_direct_viewport/test_time_mapping_rna.py
"""

import sys
import unittest

import bpy


def channelbag(animated_id):
    action = animated_id.animation_data.action
    action_slot = animated_id.animation_data.action_slot
    bag = action.layers[0].strips[0].channelbag(action_slot)
    assert bag is not None
    return bag


def fcurve_paths(animated_id):
    return {fcurve.data_path for fcurve in channelbag(animated_id).fcurves}


class USDTimeMappingRNATest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_homefile(use_empty=True)
        self.scene = bpy.context.scene

    def key_mapping(self, owner, mapping, values_a, values_b):
        self.scene.frame_set(1)
        mapping.frame_offset = values_a["frame_offset"]
        mapping.speed = values_a["speed"]
        mapping.override_frame = values_a["override_frame"]
        mapping.use_override = values_a["use_override"]
        self.assertTrue(mapping.keyframe_insert("frame_offset", frame=1))
        self.assertTrue(mapping.keyframe_insert("speed", frame=1))
        self.assertTrue(mapping.keyframe_insert("override_frame", frame=1))
        self.assertTrue(mapping.keyframe_insert("use_override", frame=1))

        self.scene.frame_set(10)
        mapping.frame_offset = values_b["frame_offset"]
        mapping.speed = values_b["speed"]
        mapping.override_frame = values_b["override_frame"]
        mapping.use_override = values_b["use_override"]
        self.assertTrue(mapping.keyframe_insert("frame_offset", frame=10))
        self.assertTrue(mapping.keyframe_insert("speed", frame=10))
        self.assertTrue(mapping.keyframe_insert("override_frame", frame=10))
        self.assertTrue(mapping.keyframe_insert("use_override", frame=10))

        self.assertIsNotNone(owner.animation_data)
        self.assertIsNotNone(owner.animation_data.action)

    def assert_mapping_values(self, mapping, expected):
        self.assertAlmostEqual(mapping.frame_offset, expected["frame_offset"])
        self.assertAlmostEqual(mapping.speed, expected["speed"])
        self.assertAlmostEqual(mapping.override_frame, expected["override_frame"])
        self.assertEqual(mapping.use_override, expected["use_override"])

    def test_empty_usd_time_mapping_is_keyable_and_evaluates(self):
        empty = bpy.data.objects.new("USD Instance Empty", None)
        self.scene.collection.objects.link(empty)
        mapping = empty.usd_time_mapping
        values_a = {
            "frame_offset": -3.0,
            "speed": 1.25,
            "override_frame": 4.0,
            "use_override": False,
        }
        values_b = {
            "frame_offset": 9.0,
            "speed": 0.25,
            "override_frame": 64.0,
            "use_override": True,
        }

        self.key_mapping(empty, mapping, values_a, values_b)
        self.assertEqual(
            {
                "usd_time_mapping.frame_offset",
                "usd_time_mapping.speed",
                "usd_time_mapping.override_frame",
                "usd_time_mapping.use_override",
            },
            fcurve_paths(empty),
        )

        self.scene.frame_set(1)
        self.assert_mapping_values(mapping, values_a)
        self.scene.frame_set(10)
        self.assert_mapping_values(mapping, values_b)

    def test_collection_importer_time_mapping_path_resolves(self):
        collection = bpy.data.collections.new("USDImport")
        self.scene.collection.children.link(collection)
        layer_collection = bpy.context.view_layer.layer_collection.children["USDImport"]
        bpy.context.view_layer.active_layer_collection = layer_collection
        self.assertEqual(bpy.ops.collection.importer_add(name="IO_FH_usd"), {'FINISHED'})
        mapping = collection.importer.time_mapping
        mapping.frame_offset = -7.0
        mapping.speed = 3.0
        mapping.override_frame = 30.0
        mapping.use_override = True

        for name in ("frame_offset", "speed", "override_frame", "use_override"):
            self.assertEqual(
                collection.path_resolve("importer.time_mapping." + name),
                getattr(mapping, name),
            )

        # Collections have no animation data, so the mapping cannot be keyed.
        with self.assertRaises(TypeError):
            collection.keyframe_insert("importer.time_mapping.frame_offset")


def main():
    argv = [__file__]
    if "--" in sys.argv:
        argv += sys.argv[sys.argv.index("--") + 1:]
    unittest.main(argv=argv, verbosity=2, exit=True)


if __name__ == "__main__":
    main()
