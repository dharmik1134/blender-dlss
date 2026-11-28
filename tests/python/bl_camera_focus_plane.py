# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import math
import tempfile
import unittest
from pathlib import Path

import bpy
from mathutils import Vector


class CameraFocusPlaneTest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_factory_settings(use_empty=False)
        self.camera = bpy.context.scene.camera.data
        self.dof = self.camera.dof

    def assert_on_plane(self, *points):
        x, y, z, w = self.dof.focus_plane_equation
        normal = Vector((x, y, z))
        self.assertAlmostEqual(normal.length, 1.0, places=5)
        self.assertGreater(w, 0.0)
        for point in points:
            self.assertAlmostEqual(normal.dot(Vector(point)) + w, 0.0, places=5)
        return normal

    def test_two_point_rotation(self):
        self.assertEqual(self.dof.focus_plane_mode, 'DISTANCE')
        self.assertFalse(any(self.dof.focus_plane_equation))
        self.dof.focus_plane_mode = 'TWO_POINTS'
        a, b = (-2, 1, -6), (2, 1, -6)
        self.dof.focus_plane_point1, self.dof.focus_plane_point2 = a, b
        base = self.assert_on_plane(a, b)
        self.assertAlmostEqual(base.z, 1.0)
        self.dof.focus_plane_tilt = math.radians(35)
        tilted = self.assert_on_plane(a, b)
        self.assertAlmostEqual(base.angle(tilted), math.radians(35), places=5)
        self.dof.focus_plane_point2 = a
        self.assertFalse(any(self.dof.focus_plane_equation))

    def test_three_point_save_and_reload(self):
        self.dof.focus_plane_mode = 'THREE_POINTS'
        a, b, c = (-1, 1, -2), (1, 1, -4), (0, -1, -3)
        self.dof.focus_plane_point1, self.dof.focus_plane_point2, self.dof.focus_plane_point3 = a, b, c
        self.assert_on_plane(a, b, c)
        with tempfile.TemporaryDirectory() as temp:
            path = str(Path(temp) / "camera.blend")
            bpy.ops.wm.save_as_mainfile(filepath=path)
            bpy.ops.wm.open_mainfile(filepath=path)
            self.camera = bpy.context.scene.camera.data
            self.dof = self.camera.dof
            self.assertEqual(self.dof.focus_plane_mode, 'THREE_POINTS')
            self.assert_on_plane(a, b, c)

        self.dof.focus_plane_point3 = (0, 1, -3)
        self.assertFalse(any(self.dof.focus_plane_equation))  # Collinear.
        self.dof.focus_plane_point3 = (0, 0, 0)
        self.assertFalse(any(self.dof.focus_plane_equation))  # Through the lens.


if __name__ == "__main__":
    unittest.main(argv=[__file__])
