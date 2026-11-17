# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Load iOS Python extensions from signed frameworks in the application bundle."""


def resolve_library(name):
    """Resolve a packaged dylib alias without guessing its framework executable name."""
    import json
    from pathlib import Path
    import bpy

    bundle = Path(bpy.app.binary_path).parent
    index = bundle / "Assets" / "runtime-libraries.json"
    if not index.is_file():
        return None  # Simulator builds retain dylibs in their normal locations.
    with index.open(encoding="utf-8") as stream:
        relative = json.load(stream).get(name)
    if relative is None:
        return None
    path = (bundle / relative).resolve()
    return path if path.is_relative_to(bundle.resolve()) and path.is_file() else None


def register_frameworks(binary_path):
    import importlib.machinery
    import importlib._bootstrap_external
    import os
    import sys

    bundle_dir = os.path.dirname(binary_path)

    class FrameworkLoader(importlib.machinery.ExtensionFileLoader):
        def create_module(self, spec):
            marker = self.path
            if not marker.endswith(".fwork"):
                with open(marker + ".origin", encoding="utf-8") as file:
                    marker = os.path.join(bundle_dir, file.read().strip())
            with open(marker, encoding="utf-8") as file:
                spec.origin = os.path.join(bundle_dir, file.read().strip())
            module = super().create_module(spec)
            module.__file__ = marker
            if os.environ.get("BLENDER_IOS_DEBUG_RUNTIME"):
                print("iOS framework loaded:", spec.name, spec.origin, flush=True)
            return module

    suffixes = [suffix.replace(".so", ".fwork")
                for suffix in importlib.machinery.EXTENSION_SUFFIXES]
    loaders = importlib._bootstrap_external._get_supported_file_loaders()
    sys.path_hooks.insert(0, importlib.machinery.FileFinder.path_hook(
        (FrameworkLoader, suffixes), *loaders))
    sys.path_importer_cache.clear()
