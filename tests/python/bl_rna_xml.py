# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: Apache-2.0

import bpy
import _rna_xml
import pathlib
import tempfile
import unittest
import xml.etree.ElementTree as ET


class TestRnaXml(unittest.TestCase):
    def test_theme_export_with_custom_attributes(self):
        rna_map = bpy.types.USERPREF_MT_interface_theme_presets.preset_xml_map

        with tempfile.TemporaryDirectory() as temp_dir:
            filepath = pathlib.Path(temp_dir) / "theme.xml"
            _rna_xml.xml_file_write(bpy.context, filepath, rna_map)
            expected = filepath.read_text(encoding="utf-8")
            self.assertIsNotNone(ET.fromstring(expected).find("Theme"))

            # Add-ons can add attributes to bpy.types which are not RNA classes.
            for value in (1, "custom", None, object(), bpy.context.scene, type("CustomClass", (), {})):
                with self.subTest(value=value):
                    bpy.types.custom_thing = value
                    try:
                        _rna_xml.xml_file_write(bpy.context, filepath, rna_map)
                        self.assertEqual(filepath.read_text(encoding="utf-8"), expected)
                    finally:
                        del bpy.types.custom_thing


if __name__ == '__main__':
    import sys
    sys.argv = [__file__] + (sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])
    unittest.main()
