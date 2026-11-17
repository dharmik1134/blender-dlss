# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Generate and validate debug symbols for Apple runtime libraries."""

import argparse
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import tempfile


def output(*command):
    return subprocess.check_output(command, text=True, stderr=subprocess.STDOUT)


def binary_uuids(binary):
    uuids = set(re.findall(r"UUID: ([0-9A-F-]+) \(([^)]+)\)",
                           output("xcrun", "dwarfdump", "--uuid", str(binary))))
    if not uuids:
        raise RuntimeError("Missing Mach-O UUID: " + str(binary))
    return uuids


def dwarf_file(dsym):
    if not (dsym / "Contents/Info.plist").is_file():
        raise RuntimeError("Missing dSYM Info.plist in " + str(dsym))
    files = list((dsym / "Contents/Resources/DWARF").glob("*"))
    if len(files) != 1 or not files[0].is_file():
        raise RuntimeError("Expected one DWARF file in " + str(dsym))
    return files[0]


def validate_dsym(dsym, binary):
    dwarf = dwarf_file(dsym)
    if binary_uuids(dwarf) != binary_uuids(binary):
        raise RuntimeError("dSYM UUID does not match " + str(binary) + ": " + str(dsym))
    statistics = json.loads(output("xcrun", "dwarfdump", "--statistics", str(dwarf)))
    if not statistics.get("#functions", 0):
        raise RuntimeError("No function debug information for " + str(binary) +
                           ". Rebuild this library with debugging information enabled.")


def generate_dsym(binary, destination):
    """Publish only complete, nonempty symbols matching this exact binary."""
    if destination.exists():
        try:
            validate_dsym(destination, binary)
            return
        except RuntimeError:
            pass
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".dsym-", dir=destination.parent) as directory:
        temporary = Path(directory) / destination.name
        log = output("xcrun", "dsymutil", str(binary), "-o", str(temporary))
        validate_dsym(temporary, binary)
        # A partial dSYM can still have functions when some object files are missing.
        if "warning:" in log.lower():
            raise RuntimeError("Incomplete debug symbols for " + str(binary) + ":\n" + log)
        if destination.exists():
            shutil.rmtree(destination)
        temporary.rename(destination)


def walk_libraries(directory):
    visited = set()
    for parent, directories, files in os.walk(directory, followlinks=True):
        real = Path(parent).resolve()
        if real in visited:
            directories[:] = []
            continue
        visited.add(real)
        directories[:] = [name for name in directories if not name.endswith(".dSYM")]
        for name in files:
            path = Path(parent) / name
            if path.suffix in {".dylib", ".so"} and not path.is_symlink():
                yield path


def symbol_index(roots):
    index = {}
    visited = set()
    for root in roots:
        for parent, directories, _files in os.walk(root, followlinks=True):
            real = Path(parent).resolve()
            if real in visited:
                directories[:] = []
                continue
            visited.add(real)
            for name in list(directories):
                if name.endswith(".dSYM"):
                    directories.remove(name)
                    dsym = Path(parent) / name
                    index.setdefault(frozenset(binary_uuids(dwarf_file(dsym))), dsym)
                elif name.startswith(".dsym-"):
                    directories.remove(name)
    return index


def collect_dsym(binary, destination, index):
    source = index.get(frozenset(binary_uuids(binary)))
    if source is None:
        generate_dsym(binary, destination)
        return
    validate_dsym(source, binary)
    if source.resolve() == destination.resolve():
        return
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".dsym-", dir=destination.parent) as directory:
        temporary = Path(directory) / destination.name
        shutil.copytree(source, temporary)
        dwarf = dwarf_file(temporary)
        dwarf.rename(dwarf.with_name(binary.name))
        info_path = temporary / "Contents/Info.plist"
        info = plistlib.loads(info_path.read_bytes())
        info["CFBundleIdentifier"] = "com.apple.xcode.dsym." + binary.name
        info_path.write_bytes(plistlib.dumps(info))
        validate_dsym(temporary, binary)
        if destination.exists():
            shutil.rmtree(destination)
        temporary.rename(destination)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    count = 0
    for library in walk_libraries(args.directory):
        generate_dsym(library, library.with_name(library.name + ".dSYM"))
        count += 1
    print("Generated", count, "runtime library dSYMs.")
