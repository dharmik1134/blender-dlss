# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Move iOS runtime libraries into frameworks and update their load commands."""

import argparse
import json
from collections import defaultdict
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess

from apple_generate_dsym import collect_dsym, symbol_index


def output(*command):
    return subprocess.check_output(command, text=True, stderr=subprocess.STDOUT)


def dependencies(binary):
    return [line.strip().split(" (", 1)[0]
            for line in output("otool", "-L", str(binary)).splitlines()[1:]]


def package(app, dsym_dir=None, symbol_roots=()):
    info = plistlib.loads((app / "Info.plist").read_bytes())
    executable = app / info["CFBundleExecutable"]
    framework_dir = app / "Frameworks"
    framework_dir.mkdir(exist_ok=True)
    grouped = defaultdict(list)
    for path in sorted((app / "Assets").rglob("*")):
        if path.suffix in {".so", ".dylib"}:
            grouped[path.resolve()].append(path)

    # Match every versioned alias, not just each dylib's LC_ID_DYLIB.
    lookup = {}
    binaries = []
    names = set()
    for original, aliases in grouped.items():
        with original.open("rb") as file:
            header = file.read(16)
        if len(header) != 16 or struct.unpack("<I", header[:4])[0] != 0xFEEDFACF:
            raise RuntimeError("Expected a thin arm64 Mach-O: " + str(original))
        if struct.unpack("<I", header[12:16])[0] != 6:
            raise RuntimeError("Framework executable must be MH_DYLIB: " + str(original))
        if original.suffix == ".so":
            parts = original.relative_to(app).parts
            base = next(i for i, part in enumerate(parts)
                        if part in {"site-packages", "lib-dynload"})
            name = ".".join((*parts[base + 1:-1], original.name.split(".")[0]))
        else:
            # Keep versions and compatibility copies as distinct library paths.
            name = original.name[:-len(".dylib")]
        if name in names:
            raise RuntimeError("Duplicate framework name: " + name)
        names.add(name)
        framework = framework_dir / (name + ".framework")
        framework.mkdir(exist_ok=True)
        binary = framework / name
        shutil.copy2(original, binary)
        build = output("xcrun", "vtool", "-show-build", str(binary))
        if not re.search(r"platform IOS\s", build):
            raise RuntimeError("Non-device library: " + str(original))
        minimum = re.search(r"minos ([0-9.]+)", build).group(1)
        framework_info = {
            "CFBundleExecutable": name,
            "CFBundleIdentifier": info["CFBundleIdentifier"] + ".runtime." + name.replace("_", "-"),
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundleName": name,
            "CFBundlePackageType": "FMWK",
            "CFBundleShortVersionString": info["CFBundleShortVersionString"],
            "CFBundleVersion": info["CFBundleVersion"],
            "CFBundleSupportedPlatforms": ["iPhoneOS"],
            "MinimumOSVersion": minimum,
        }
        for key, value in info.items():
            if key.startswith("DT"):
                framework_info[key] = value
        (framework / "Info.plist").write_bytes(plistlib.dumps(framework_info))
        destination = "@executable_path/" + str(binary.relative_to(app))
        for alias in aliases:
            for key in (str(alias), "@rpath/" + alias.name):
                if key in lookup and lookup[key] != destination:
                    raise RuntimeError("Ambiguous runtime dependency: " + key)
                lookup[key] = destination
        binaries.append((original, binary, aliases))

    # Prefer actual filenames over embedded IDs: a compatibility copy may retain
    # the original library's ID while exposing a different versioned filename.
    for original, binary, _aliases in binaries:
        for install_name in output("otool", "-D", str(original)).splitlines()[1:]:
            lookup.setdefault(install_name.strip(), "@executable_path/" + str(binary.relative_to(app)))

    # Patch before deleting any original files, so a failed conversion can be retried.
    for original, binary, _aliases in [(executable, executable, [])] + binaries:
        changes = []
        for dep in dependencies(binary):
            key = dep
            if dep.startswith("@loader_path/"):
                key = str((original.parent / dep[len("@loader_path/"):]).resolve())
            elif dep.startswith("@executable_path/"):
                key = str((app / dep[len("@executable_path/"):]).resolve())
            if key in lookup:
                changes.extend(["-change", dep, lookup[key]])
            elif not dep.startswith(("/usr/lib/", "/System/Library/", "@executable_path/Frameworks/")):
                raise RuntimeError("Unresolved dependency in " + str(binary) + ": " + dep)
        if binary != executable:
            changes.extend(["-id", "@rpath/" + str(binary.relative_to(framework_dir))])
        if changes:
            output("install_name_tool", *changes, str(binary))

    if dsym_dir is not None:
        index = symbol_index(symbol_roots)
        for _original, binary, _aliases in binaries:
            collect_dsym(binary, dsym_dir / (binary.parent.name + ".dSYM"), index)
        print("Collected", len(binaries), "matching runtime framework dSYMs.")

    runtime_libraries = {}
    for original, binary, aliases in binaries:
        for alias in aliases:
            runtime_libraries[alias.name] = str(binary.relative_to(app))
        if original.suffix == ".so":
            marker = aliases[0].with_suffix(".fwork")
            marker.write_text(str(binary.relative_to(app)) + "\n")
            binary.with_name(binary.name + ".origin").write_text(str(marker.relative_to(app)) + "\n")
        for alias in aliases:
            alias.unlink()
    (app / "Assets" / "runtime-libraries.json").write_text(
        json.dumps(runtime_libraries, indent=2, sort_keys=True) + "\n")
    print("Packaged", len(binaries), "iOS runtime libraries as frameworks.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("--dsym-dir", type=Path)
    parser.add_argument("--symbols-root", type=Path, action="append", default=[])
    args = parser.parse_args()
    package(args.app.resolve(), args.dsym_dir, args.symbols_root)
