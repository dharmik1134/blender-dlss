# SPDX-FileCopyrightText: 2024 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import os
import sys
import time


def has_module(module_name):
    found = False
    try:
        __import__(module_name)
        found = True
    except ModuleNotFoundError as ex:
        if ex.name != module_name:
            raise ex
    return found


# These are substituted when this file is copied to the build directory.
BLENDER_VERSION_STRING = "${BLENDER_VERSION_STRING}"
BLENDER_VERSION_DOTS = "${BLENDER_VERSION_DOTS}"
BLENDER_REVISION = "${BLENDER_REVISION}"
BLENDER_REVISION_TIMESTAMP = "${BLENDER_REVISION_TIMESTAMP}"
BLENDER_VERSION_DATE = time.strftime(
    "%d/%m/%Y",
    time.localtime(int(BLENDER_REVISION_TIMESTAMP) if BLENDER_REVISION_TIMESTAMP != "0" else None),
)

if BLENDER_REVISION != "Unknown":
    # SHA1 GIT hash.
    BLENDER_VERSION_HASH = BLENDER_REVISION
    BLENDER_VERSION_HASH_HTML_LINK = (
        "<a href=https://projects.blender.org/blender/blender/commit/{:s}>{:s}</a>".format(
            BLENDER_VERSION_HASH, BLENDER_VERSION_HASH,
        )
    )
else:
    # Fallback: Should not be used.
    BLENDER_VERSION_HASH = "Hash Unknown"
    BLENDER_VERSION_HASH_HTML_LINK = BLENDER_VERSION_HASH

extensions = []

# Downloading can be slow and get in the way of development,
# support "offline" builds.
if not os.environ.get("BLENDER_DOC_OFFLINE", "").strip("0"):
    extensions.append("sphinx.ext.intersphinx")
    intersphinx_mapping = {"blender_manual": ("https://docs.blender.org/manual/en/dev/", None)}

# Provides copy button next to code-blocks (nice to have but not essential).
if has_module("sphinx_copybutton"):
    extensions.append("sphinx_copybutton")

    # Exclude line numbers, prompts, and console text.
    copybutton_exclude = ".linenos, .gp, .go"


project = "Blender {:s} Python API".format(BLENDER_VERSION_STRING)
root_doc = "index"
copyright = "Blender Authors"
version = BLENDER_VERSION_DOTS
release = BLENDER_VERSION_DOTS

# Set this as the default is a super-set of Python3.
highlight_language = "python3"
# No need to detect encoding.
highlight_options = {"default": {"encoding": "utf-8"}}

# Quiet file not in table-of-contents warnings.
exclude_patterns = [
    "include__bmesh.rst",
    "include__bpy_app_handlers.rst",
    "_themes",
]

# Show only object names in the table of contents (e.g. ``method()`` instead of ``Class.method()``).
# Hiding parent names reduces visual clutter.
toc_object_entries_show_parents = 'hide'

html_title = "Blender Python API"

# The generator copies the theme submodule into the Sphinx source directory.
# Fall back to a built-in theme when the submodule is not initialized.
html_theme = "default"

theme_path = os.path.join(os.path.dirname(__file__), "_themes")
if os.path.isfile(os.path.join(theme_path, "blender_sphinx_theme", "theme.conf")):
    sys.path.insert(0, theme_path)
    extensions.append("blender_sphinx_theme")
    html_theme_path = [theme_path]
    html_theme = "blender_sphinx_theme"
    html_theme_options = {
        # API sources are generated, so source and edit links would be misleading.
        "source_path": "",
        "source_url": "",
        "edit_url": "",
        "translation_url": "",
        "issue_url": (
            "https://projects.blender.org/blender/blender/issues/new?"
            "template=.gitea/issue_template/api_docs.yaml&field:body={issue_body}"
        ),
        "versions_url": "https://docs.blender.org/PROD/versions.json",
        "documentation_url": "https://docs.blender.org/api/{version}/",
        "older_versions_url": "",
    }

# Not helpful since the source is generated, adds to upload size.
html_copy_source = False
html_show_sphinx = False
html_baseurl = "https://docs.blender.org/api/current/"
html_use_opensearch = "https://docs.blender.org/api/current"
html_show_search_summary = True
html_split_index = True
html_static_path = ["static"]
html_context = {
    "commit": "{:s} - {:s}".format(BLENDER_VERSION_HASH_HTML_LINK, BLENDER_VERSION_DATE),
}
html_extra_path = ["static"]
html_favicon = "static/favicon.png"
html_logo = "static/blender_logo.svg"
# Disable default `last_updated` value, since this is the date of doc generation, not the one of the source commit.
html_last_updated_fmt = None

# Needed for latex, PDF generation.
latex_elements = {
    "papersize": "a4paper",
}

latex_documents = [
    ("contents", "contents.tex", "Blender Index", "Blender Foundation", "manual"),
]

# Workaround for useless links leading to compile errors
# See https://github.com/sphinx-doc/sphinx/issues/3866
from sphinx.domains.python import PythonDomain


class PatchedPythonDomain(PythonDomain):
    def resolve_xref(self, env, fromdocname, builder, typ, target, node, contnode):
        if "refspecific" in node:
            del node["refspecific"]
        return super(PatchedPythonDomain, self).resolve_xref(
            env, fromdocname, builder, typ, target, node, contnode)


def register_details_directive(app):
    """
    Register a `.. details:: Title` directive.

    Wraps content in an HTML ``<details>`` widget so verbose-but-uninteresting
    sections (e.g. dunder methods) are foldable. Implemented via ``nodes.raw``
    around the parsed content - this avoids needing a custom node class
    (Sphinx pickles the doctree for parallel/incremental builds and cannot
    reach classes defined in ``conf.py``, which is exec-loaded). Non-HTML
    builders ignore ``raw`` nodes and render the content inline.
    """
    from html import escape
    from docutils import nodes
    from docutils.parsers.rst import Directive

    class DetailsDirective(Directive):
        required_arguments = 0
        optional_arguments = 1
        final_argument_whitespace = True
        has_content = True

        def run(self):
            summary = self.arguments[0] if self.arguments else "Details"
            container = nodes.Element()
            self.state.nested_parse(self.content, self.content_offset, container)
            children = list(container.children)
            container.children = []
            for child in children:
                child.parent = None
            open_tag = nodes.raw(
                "",
                "<details><summary>{:s}</summary>".format(escape(summary)),
                format="html",
            )
            close_tag = nodes.raw("", "</details>", format="html")
            return [open_tag, *children, close_tag]

    app.add_directive("details", DetailsDirective)


def setup(app):
    app.add_domain(PatchedPythonDomain, override=True)
    register_details_directive(app)
