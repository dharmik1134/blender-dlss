#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
Download the Git LFS objects that "git push" would upload but are missing locally.

Run from inside the repository, then push as usual.
"""

__all__ = (
    "main",
)

import argparse
import os
import subprocess
import sys


def git(*args):
    return subprocess.run(
        ["git", *args], check=True, capture_output=True, text=True, encoding="utf-8"
    ).stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("push_remote", nargs="?", default="fork", help="Remote you push to (default: fork)")
    parser.add_argument("ref", nargs="?", default="HEAD", help="Ref you push (default: HEAD)")
    parser.add_argument(
        "--fetch-remote", default="lfs-fallback", help="Remote to download objects from (default: lfs-fallback)"
    )
    args = parser.parse_args()
    # Keep our output in order with the output of the git commands we run.
    sys.stdout.reconfigure(line_buffering=True)

    lfs_dir = git("rev-parse", "--git-path", "lfs/objects").strip()

    print(f"Checking LFS objects for 'git push {args.push_remote} {args.ref}'...")
    # Lines look like: "push <oid> => <path>".
    missing = {}
    for line in git("lfs", "push", "--dry-run", args.push_remote, args.ref).splitlines():
        if not line.startswith("push "):
            continue
        oid, path = line[len("push "):].split(" => ", 1)
        object_path = os.path.join(lfs_dir, oid[0:2], oid[2:4], oid)
        if not os.path.exists(object_path):
            missing[object_path] = path

    if not missing:
        print("No missing LFS objects.")
        return 0

    for object_path, path in missing.items():
        print(f"Missing: {path} [{os.path.basename(object_path)}]")
        # Fetch the file from every commit being pushed that touched it.
        commits = git("rev-list", args.ref, "--not", f"--remotes={args.push_remote}", "--", path).split()
        subprocess.run(["git", "lfs", "fetch", args.fetch_remote, *commits, f"--include={path}"])

    failed = [path for object_path, path in missing.items() if not os.path.exists(object_path)]
    for path in failed:
        print(f"Still missing after fetch: {path}")
    print(f"{len(missing)} missing object(s), {len(failed)} could not be fetched.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
