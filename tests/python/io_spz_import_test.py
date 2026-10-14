# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import math
import pathlib
import struct
import tempfile
import unittest

import bpy


def zstd_raw_frame(data):
    """Single-segment Zstd frame with one uncompressed last block, for small test payloads."""
    return b"\x28\xb5\x2f\xfd\x20" + bytes([len(data)]) + (len(data) * 8 + 1).to_bytes(3, "little") + data


def spz_bytes(degree, stream_count):
    positions = b"".join((value & 0xFFFFFF).to_bytes(3, "little") for value in (4096, 8192, 12288))
    raw = [positions, bytes([128]), bytes([120, 140, 160]), bytes([128, 144, 160]), struct.pack("<I", 3 << 30)]
    if degree:
        raw.append(bytes([128]) * (((degree + 1) ** 2 - 1) * 3))
    elif stream_count == 6:
        raw.append(b"")
    raw = raw[:stream_count]
    streams = [zstd_raw_frame(data) for data in raw]
    header = struct.pack("<IIIBBBBI12x", 0x5053474E, 4, 1, degree, 12, 0, stream_count, 32)
    toc = b"".join(struct.pack("<QQ", len(stream), len(data)) for stream, data in zip(streams, raw))
    return header + toc + b"".join(streams)


class SPZImportStreamsTest(unittest.TestCase):
    def import_bytes(self, data):
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "splat.spz"
            path.write_bytes(data)
            bpy.ops.wm.spz_import(filepath=str(path))
            obj = bpy.context.object
            self.assertEqual(obj.type, 'POINTCLOUD')
            self.assertEqual(obj.data.type, 'GAUSSIAN_SPLAT')
            return obj

    def check_decoded_sh0(self, obj):
        attrs = obj.data.attributes
        self.assertEqual(len(obj.data.points), 1)
        for actual, expected in zip(attrs['position'].data[0].vector, (1, -3, 2)):
            self.assertAlmostEqual(actual, expected, places=6)
        base = attrs['radiance:base'].data[0].vector
        for actual, encoded in zip(base[:3], (120, 140, 160)):
            self.assertAlmostEqual(actual, (encoded / 255 - 0.5) / 0.15, places=6)
        self.assertAlmostEqual(base[3], 128 / 255, places=6)
        for actual, expected in zip(attrs['scale'].data[0].vector, (math.exp(-2), math.exp(-1), 1)):
            self.assertAlmostEqual(actual, expected, places=6)
        rotation = attrs['rotation'].data[0].value
        self.assertAlmostEqual(abs(rotation[0]), math.sqrt(0.5), places=6)
        self.assertAlmostEqual(abs(rotation[1]), math.sqrt(0.5), places=6)

    def test_sh0_five_streams(self):
        self.check_decoded_sh0(self.import_bytes(spz_bytes(0, 5)))

    def test_sh0_six_stream_compatibility(self):
        self.check_decoded_sh0(self.import_bytes(spz_bytes(0, 6)))

    def test_higher_sh_requires_six_streams(self):
        for degree in range(1, 5):
            with self.subTest(degree=degree):
                with self.assertRaises(RuntimeError):
                    self.import_bytes(spz_bytes(degree, 5))
                obj = self.import_bytes(spz_bytes(degree, 6))
                self.assertEqual(sum(a.name.startswith('radiance:sh_') for a in obj.data.attributes), (degree + 1) ** 2 - 1)

    def test_truncated_payload(self):
        with self.assertRaises(RuntimeError):
            self.import_bytes(spz_bytes(0, 5)[:32 + 5 * 16 + 5])


if __name__ == "__main__":
    unittest.main(argv=[__file__])
