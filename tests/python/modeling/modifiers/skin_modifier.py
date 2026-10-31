# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

__all__ = (
    "main",
)

import os
import sys

"""
blender -b --factory-startup tests/files/modeling/modifiers/skin_modifier --python tests/python/modeling/modifiers/skin_modifier.py
"""

BASE_DIR = os.path.dirname(os.path.realpath(__file__))
sys.path.append(os.path.join(BASE_DIR, "..", ".."))
from modules.mesh_test import RunTest, ModifierSpec, SpecMeshTest

def main():
    tests = [
        SpecMeshTest("SkinHole", "testSkinHole", "expectedSkinHole",
                     [ModifierSpec('skin', 'SKIN', {})]),
        SpecMeshTest("SkinIslands", "testSkinIslands", "expectedSkinIslands",
                     [ModifierSpec('skin', 'SKIN', {})]),
        SpecMeshTest("SkinLoose", "testSkinLoose", "expectedSkinLoose",
                     [ModifierSpec('skin', 'SKIN', {})]),
    ]

    modifiers_test = RunTest(tests)
    modifiers_test.main()


if __name__ == "__main__":
    main()
