# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Set up the Python environment and optional theme for the Python API docs.

Run this script from any directory with::

    python doc/python_api/setup.py

The script creates a local virtual environment in ``doc/python_api/.venv``,
installs the packages listed in ``requirements.txt``, and initializes the
pinned theme submodule and its web-assets submodule. Sparse checkouts keep
only the files needed by the API documentation build.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path


SCRIPT_DIR = Path(__file__).resolve().parent
SOURCE_DIR = SCRIPT_DIR.parent.parent
THEME_DIR = SCRIPT_DIR / "blender-sphinx-theme"
WEB_ASSETS_DIR = THEME_DIR / "blender_sphinx_theme" / "web-assets"
VENV_DIR = SCRIPT_DIR / ".venv"
REQUIREMENTS_FILE = SCRIPT_DIR / "requirements.txt"


def run(*args: str, cwd: Path = SOURCE_DIR) -> None:
    """Run a command and stop immediately when it fails."""
    subprocess.run(args, cwd=cwd, check=True)


def setup_theme() -> None:
    """Initialize the theme and its web-assets submodule sparsely."""
    theme_path = str(THEME_DIR.relative_to(SOURCE_DIR))
    web_assets_path = "blender_sphinx_theme/web-assets"

    run(
        "git",
        "submodule",
        "update",
        "--init",
        "--checkout",
        "--filter=blob:none",
        theme_path,
    )
    run("git", "sparse-checkout", "set", "--cone", "blender_sphinx_theme", cwd=THEME_DIR)
    run(
        "git",
        "-C",
        str(THEME_DIR),
        "submodule",
        "update",
        "--init",
        "--checkout",
        "--filter=blob:none",
        web_assets_path,
    )
    run("git", "sparse-checkout", "set", "--cone", "src/templates", cwd=WEB_ASSETS_DIR)


def setup_python_environment() -> None:
    """Create the local virtual environment and install documentation requirements."""
    if not VENV_DIR.exists():
        run(sys.executable, "-m", "venv", str(VENV_DIR))

    if sys.platform == "win32":
        venv_python = VENV_DIR / "Scripts" / "python.exe"
    else:
        venv_python = VENV_DIR / "bin" / "python"

    # A system Python may provide `venv` without bundling pip in newly-created
    # environments. This also repairs an existing environment missing pip.
    run(str(venv_python), "-m", "ensurepip", "--upgrade")
    run(str(venv_python), "-m", "pip", "install", "-r", str(REQUIREMENTS_FILE))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.parse_args()
    setup_python_environment()
    setup_theme()


if __name__ == "__main__":
    main()
