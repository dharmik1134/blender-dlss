# SPDX-FileCopyrightText: 2009-2023 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Test that modules we ship with our Python installation are available,
# both for Blender itself and the bundled Python executable.

import os
import subprocess
import sys

app = "Blender" if sys.argv[-1] == "--inside-blender" else "Python"
sys.stderr.write(f"Testing bundled modules in {app} executable.\n")

# General purpose modules.
import bz2
import certifi
import ctypes
import cython
import lzma
import numpy
import requests
import sqlite3
import ssl
import urllib3
import zlib
import zstandard
import cattrs
import docutils

# Dynamically loaded modules, to ensure they have satisfactory dependencies.
import _blake2

# Python bindings modules from dependencies (VFX platform, etc...).
from pxr import Usd
import MaterialX
import OpenImageIO
import PyOpenColorIO
import OpenEXR
import opentimelineio

# Test both old and new names, remove when all 4.4 libs have landed.
try:
    import pyopenvdb
except ModuleNotFoundError:
    import openvdb
    import oslquery

# Test certificate bundles of certifi and the copy vendored by pip. Offline only:
# check packages match their metadata, and the bundles load without distrusted roots.
import importlib.metadata
import pip
import requests.utils
from pip._vendor import certifi as pip_certifi
from pip._vendor.packaging.version import Version

DISTRUSTED_ROOTS = {
    # https://discuss.python.org/t/109576
    "emSign ECC Root CA - G3",
}

# Compare normalized, certifi's `__version__` is zero padded (2025.04.26).
assert Version(importlib.metadata.version("certifi")) == Version(certifi.__version__)
assert Version(importlib.metadata.version("pip")) == Version(pip.__version__)
assert requests.utils.DEFAULT_CA_BUNDLE_PATH == certifi.where()

for cafile in (certifi.where(), pip_certifi.where()):
    context = ssl.create_default_context(cafile=cafile)
    certs = context.get_ca_certs()
    assert len(certs) > 100, f"Too few certificates in {cafile}"

    for cert in certs:
        subject = dict(item[0] for item in cert["subject"])
        name = subject.get("commonName")
        assert name not in DISTRUSTED_ROOTS, f"Distrusted {name!r} in {cafile}"

# Test pip command line runs.
subprocess.run([sys.executable, "-m", "pip", "--version", "--isolated", "--disable-pip-version-check"], check=True)

# Test modules in bundled Python standalone executable.
if app == "Blender":
    script_filepath = os.path.abspath(__file__)
    proc = subprocess.Popen([sys.executable, script_filepath])
    sys.exit(proc.wait())
