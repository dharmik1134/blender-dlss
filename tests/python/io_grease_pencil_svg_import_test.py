# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import math
import pathlib
import sys
import tempfile
import unittest
from io import StringIO

import bpy

sys.path.append(str(pathlib.Path(__file__).parent.absolute()))

args = None


def open_empty_file(testdir: pathlib.Path) -> None:
    for folder in (testdir, *testdir.parents):
        candidate = folder / "empty.blend"
        if candidate.is_file():
            bpy.ops.wm.open_mainfile(filepath=str(candidate))
            return
    bpy.ops.wm.read_factory_settings(use_empty=True)


def generate_grease_pencil_data_desc() -> str:
    from modules import io_report

    desc = StringIO()

    gp_objects = [obj for obj in bpy.data.objects if obj.type == 'GREASEPENCIL']
    desc.write(f"==== Grease Pencil objects: {len(gp_objects)}\n")
    for obj in gp_objects:
        desc.write(f"- Obj '{obj.name}' {obj.type} data:'{obj.data.name}'\n")
        desc.write(
            f"  - pos {io_report.fmtf(obj.location[0])}, "
            f"{io_report.fmtf(obj.location[1])}, "
            f"{io_report.fmtf(obj.location[2])}\n"
        )
        desc.write(
            f"  - rot {io_report.fmtrot(obj.rotation_euler[0])}, "
            f"{io_report.fmtrot(obj.rotation_euler[1])}, "
            f"{io_report.fmtrot(obj.rotation_euler[2])}\n"
        )
        desc.write(f"  - scl {obj.scale[0]:.3f}, {obj.scale[1]:.3f}, {obj.scale[2]:.3f}\n")
        material_names = [slot.material.name if slot.material else "<none>" for slot in obj.material_slots]
        desc.write(f"  - {len(material_names)} materials: {', '.join(material_names)}\n")

        for layer in obj.data.layers:
            desc.write(f"  - Layer '{layer.name}' frames:{len(layer.frames)}\n")
            for frame in layer.frames:
                drawing = frame.drawing
                desc.write(f"    - Frame {frame.frame_number} strokes:{len(drawing.strokes)}\n")
                for index, stroke in enumerate(drawing.strokes):
                    desc.write(
                        f"      - stroke {index} points:{len(stroke.points)} "
                        f"cyclic:{stroke.cyclic} material:{stroke.material_index}\n"
                    )
                for attr in sorted(drawing.attributes, key=lambda x: x.name):
                    if not attr.is_internal:
                        io_report.Report._write_attr(attr, desc)
        desc.write("\n")

    gp_materials = [mat for mat in bpy.data.materials if mat.is_grease_pencil]
    desc.write(f"==== Grease Pencil materials: {len(gp_materials)}\n")
    for mat in gp_materials:
        desc.write(f"- Mat '{mat.name}'\n")

    text = desc.getvalue()
    desc.close()
    return text


class GreasePencilSVGImportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.testdir = args.testdir
        cls.output_dir = args.outdir

    def test_import_svg(self):
        input_files = sorted(pathlib.Path(self.testdir).glob("*.svg"))
        self.passed_tests = []
        self.failed_tests = []
        self.updated_tests = []

        from modules import io_report
        report = io_report.Report(
            "Grease Pencil SVG Import",
            self.output_dir,
            self.testdir,
            self.testdir.joinpath("reference"),
            comparison_func=generate_grease_pencil_data_desc,
        )

        for input_file in input_files:
            with self.subTest(pathlib.Path(input_file).stem):
                open_empty_file(self.testdir)
                # Unit scale and SVG scale are kept fixed so the references do not depend on the scene.
                bpy.context.scene.unit_settings.system = 'METRIC'
                bpy.context.scene.unit_settings.scale_length = 1.0
                ok = report.import_and_check(
                    input_file,
                    lambda filepath, params: bpy.ops.wm.grease_pencil_import_svg(
                        filepath=str(input_file), **{'use_scene_unit': False, **params}))
                if not ok:
                    self.fail(f"{input_file.stem} import result does not match expectations")

        report.finish("io_grease_pencil_svg_import")

    def test_import_svg_respects_scene_unit_scale(self):
        # The scene unit scale cannot be set through the .json parameters, so this is tested separately.
        open_empty_file(self.testdir)
        scene = bpy.context.scene
        scene.unit_settings.system = 'METRIC'
        scene.unit_settings.scale_length = 0.01

        self.output_dir.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=self.output_dir) as tmpdir:
            svg_path = pathlib.Path(tmpdir) / 'unit_scale.svg'
            svg_path.write_text(
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<svg xmlns="http://www.w3.org/2000/svg" width="100mm" height="20mm" '
                'viewBox="0 0 100 20">\n'
                '  <path d="M 0 10 L 100 10" fill="none" stroke="#000000" stroke-width="1" />\n'
                '</svg>\n',
                encoding='utf-8',
            )

            bpy.ops.wm.grease_pencil_import_svg(
                filepath=str(svg_path),
                use_scene_unit=True,
                scale=1.0,
                recenter_bounds=True,
            )

            gp_objects = [obj for obj in bpy.data.objects if obj.type == 'GREASEPENCIL']
            self.assertTrue(gp_objects, 'No Grease Pencil object was created')

            gp_obj = gp_objects[-1]
            bpy.context.view_layer.update()
            width = gp_obj.dimensions.x

            self.assertTrue(
                math.isclose(width, 10.0, rel_tol=0.05, abs_tol=0.05),
                f'Expected SVG width to respect scene unit scale (~10.0 units), got {width!r}',
            )


def main():
    global args
    import argparse

    if '--' in sys.argv:
        argv = [sys.argv[0]] + sys.argv[sys.argv.index('--') + 1:]
    else:
        argv = sys.argv

    parser = argparse.ArgumentParser()
    parser.add_argument('--testdir', required=True, type=pathlib.Path)
    parser.add_argument('--outdir', required=True, type=pathlib.Path)
    args, remaining = parser.parse_known_args(argv)

    unittest.main(argv=remaining)


if __name__ == '__main__':
    main()
