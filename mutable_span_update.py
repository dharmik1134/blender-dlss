#!/usr/bin/env python3

"""
Run this script in the source-root directory to update code for functions which take ``MutableCStr``
(``MutableSpan<char>``) in place of a ``char`` buffer & its size.

- Calls to the functions in ``FUNCTIONS`` pass a span in place of the buffer & size.
- Callbacks taking the ``PARAMETERS`` pairs, along with the functions in ``LOCAL_FUNCTIONS``
  (passed a buffer & size or a fixed size ``char`` array) take a span, updating the uses in their bodies.
- Size variables only used to make those spans are removed.

A local function which can't be updated is reported as a warning (calls & definitions must change together).
"""

import argparse
from collections.abc import Callable, Iterator
import enum
import functools
import multiprocessing
import os
import re
import subprocess
import sys
from typing import NamedTuple

from pygments.lexer import this, using
from pygments.lexers import CppLexer
from pygments.token import Comment, Keyword, Name, Number, Operator, Punctuation, String, _TokenType

# Each file is updated & formatted in its own process.
USE_MULTIPROCESSING = True

# The span type buffers are passed as.
SPAN = "MutableCStr"


class Merge(NamedTuple):
    """A buffer & size pair of arguments (indices into the arguments), merged into one span argument."""
    buffer: int
    size: int
    optional: bool = False  # Null is passed as `std::nullopt`.
    # Arrays are wrapped, as GCC doesn't convert them for calls through a function pointer.
    wrap_array: bool = False

    @property
    def indices(self) -> tuple[int, ...]:
        """The arguments used."""
        return self.buffer, self.size


class ArrayParam(NamedTuple):
    """A ``char name[size]`` parameter, there is no size argument so calls keep their arguments."""
    buffer: int
    size: str

    @property
    def size_key(self) -> str:
        """The size without white-space, for comparison."""
        return "".join(self.size.split())

    @property
    def indices(self) -> tuple[int, ...]:
        """The arguments used."""
        return (self.buffer,)


# Function -> (old argument count or None when it varies, merges).
# The count tells old calls from updated ones, so re-running is harmless.
FunctionTable = dict[str, tuple[int | None, tuple[Merge | ArrayParam, ...]]]

FUNCTIONS: FunctionTable = {
    "BKE_appdir_app_template_id_search": (3, (Merge(1, 2),)),
    "BKE_appdir_folder_caches": (2, (Merge(0, 1),)),
    "BKE_appdir_folder_id_ex": (4, (Merge(2, 3),)),
    "BKE_appdir_font_folder_default": (2, (Merge(0, 1),)),
    "BKE_appdir_program_python_search": (4, (Merge(0, 1),)),
    "BKE_blender_version_blendfile_string_from_values": (4, (Merge(0, 1),)),
    "BKE_bpath_foreach_path_dirfile_fixed_process": (5, (Merge(1, 2), Merge(3, 4))),
    "BKE_bpath_foreach_path_fixed_process": (3, (Merge(1, 2),)),
    "BKE_cryptomatte_find_name": (4, (Merge(2, 3),)),
    "BKE_fluid_cache_new_name_for_current_session": (2, (Merge(1, 0),)),
    "BKE_image_ensure_tile_token": (2, (Merge(0, 1),)),
    "BKE_image_ensure_tile_token_filename_only": (2, (Merge(0, 1),)),
    "BKE_image_get_tile_label": (4, (Merge(2, 3),)),
    "BKE_image_path_ext_from_imformat_ensure": (3, (Merge(0, 1),)),
    "BKE_image_path_ext_from_imtype_ensure": (3, (Merge(0, 1),)),
    "BKE_modifier_path_init": (3, (Merge(0, 1),)),
    "BKE_nurb_valid_message": (8, (Merge(6, 7),)),
    "BKE_path_apply_template": (3, (Merge(0, 1),)),
    "BKE_preferences_extension_repo_dirpath_get": (3, (Merge(1, 2),)),
    "BKE_preferences_extension_repo_user_dirpath_get": (3, (Merge(1, 2),)),
    "BKE_tracking_get_rna_path_for_plane_track": (4, (Merge(2, 3),)),
    "BKE_tracking_get_rna_path_for_track": (4, (Merge(2, 3),)),
    "BKE_tracking_get_rna_path_prefix_for_plane_track": (4, (Merge(2, 3),)),
    "BKE_tracking_get_rna_path_prefix_for_track": (4, (Merge(2, 3),)),
    "BKE_tracking_reconstruction_check": (4, (Merge(2, 3),)),
    "BKE_tracking_reconstruction_solve": (6, (Merge(4, 5),)),
    "BKE_unit_name_to_alt": (5, (Merge(0, 1),)),
    "BKE_unit_replace_string": (6, (Merge(0, 1),)),
    "BKE_unit_value_as_string": (8, (Merge(0, 1),)),
    "BKE_unit_value_as_string_adaptive": (9, (Merge(0, 1),)),
    "BKE_unit_value_as_string_scaled": (8, (Merge(0, 1),)),
    "BLI_current_working_dir": (2, (Merge(0, 1),)),
    "BLI_hostname_get": (2, (Merge(0, 1),)),
    "BLI_path_abs_from_cwd": (2, (Merge(0, 1),)),
    "BLI_path_append": (3, (Merge(0, 1),)),
    "BLI_path_append_dir": (3, (Merge(0, 1),)),
    "BLI_path_canonicalize_native": (2, (Merge(0, 1),)),
    "BLI_path_extension_ensure": (3, (Merge(0, 1),)),
    "BLI_path_extension_replace": (3, (Merge(0, 1),)),
    "BLI_path_filename_ensure": (3, (Merge(0, 1),)),
    "BLI_path_frame": (4, (Merge(0, 1),)),
    "BLI_path_frame_range": (5, (Merge(0, 1),)),
    "BLI_path_frame_strip": (3, (Merge(1, 2),)),
    "BLI_path_join": (None, (Merge(0, 1),)),
    "BLI_path_join_array": (4, (Merge(0, 1),)),
    "BLI_path_normalize_dir": (2, (Merge(0, 1),)),
    "BLI_path_normalize_unc": (2, (Merge(0, 1),)),
    "BLI_path_program_extensions_add_win32": (2, (Merge(0, 1),)),
    "BLI_path_program_search": (3, (Merge(0, 1),)),
    "BLI_path_relative_to": (5, (Merge(3, 4, optional=True),)),
    "BLI_path_sequence_decode": (6, (Merge(1, 2, optional=True), Merge(3, 4, optional=True))),
    "BLI_path_sequence_encode": (6, (Merge(0, 1),)),
    "BLI_path_slash_ensure": (2, (Merge(0, 1),)),
    "BLI_path_slash_ensure_ex": (3, (Merge(0, 1),)),
    "BLI_path_split_dir_file": (5, (Merge(1, 2), Merge(3, 4))),
    "BLI_path_split_dir_part": (3, (Merge(1, 2),)),
    "BLI_path_split_file_part": (3, (Merge(1, 2),)),
    "BLI_path_suffix": (4, (Merge(0, 1),)),
    "BLI_path_to_display_name": (3, (Merge(0, 1),)),
    "BLI_sprintfN_with_buffer": (None, (Merge(0, 1),)),
    "BLI_str_escape": (3, (Merge(0, 2),)),
    "BLI_str_quoted_substr": (4, (Merge(2, 3),)),
    "BLI_str_unescape_ex": (5, (Merge(0, 3),)),
    "BLI_str_utf32_as_utf8": (3, (Merge(0, 2),)),
    "BLI_str_utf8_from_unicode": (3, (Merge(1, 2),)),
    "BLI_str_utf8_invalid_substitute_if_needed": (5, (Merge(3, 4),)),
    "BLI_str_utf8_truncate_at_size": (2, (Merge(0, 1),)),
    "BLI_string_flip_side_name": (4, (Merge(0, 3),)),
    "BLI_string_join": (None, (Merge(0, 1),)),
    "BLI_string_join_array": (4, (Merge(0, 1),)),
    "BLI_string_join_array_by_sep_char": (5, (Merge(0, 1),)),
    "BLI_string_join_by_sep_char": (None, (Merge(0, 1),)),
    "BLI_string_replace_range": (5, (Merge(0, 1),)),
    "BLI_string_replace_table_exact": (4, (Merge(0, 1),)),
    "BLI_strncat": (3, (Merge(0, 2),)),
    "BLI_strncpy_ensure_pad": (4, (Merge(0, 3),)),
    "BLI_strncpy_utf8_rlen_unterminated": (3, (Merge(0, 2),)),
    "BLI_strncpy_wchar_as_utf8": (3, (Merge(0, 2),)),
    "BLI_temp_directory_path_copy_if_valid": (3, (Merge(0, 1),)),
    "BLI_temp_directory_path_get": (2, (Merge(0, 1),)),
    "BLI_timecode_string_from_time": (6, (Merge(0, 1),)),
    "BLI_timecode_string_from_time_seconds": (4, (Merge(0, 1),)),
    "BLI_timecode_string_from_time_simple": (3, (Merge(0, 1),)),
    "BLI_uniquename_cb": (5, (Merge(3, 4),)),
    "BLI_vsprintfN_with_buffer": (5, (Merge(0, 1),)),
    "ED_time_scrub_frame_str_get": (5, (Merge(3, 4),)),
    "GPU_debug_get_groups_names": (2, (Merge(1, 0),)),
    "GPU_vertformat_safe_attr_name": (3, (Merge(1, 2),)),
    "IMB_metadata_get_field": (4, (Merge(2, 3),)),
    "MOV_get_filename": (3, (Merge(1, 2),)),
    "PyC_ObSpitStr": (3, (Merge(0, 1),)),
    "RNA_property_string_get_alloc": (5, (Merge(2, 3, optional=True),)),
    "RNA_property_string_get_default": (4, (Merge(2, 3),)),
    "RNA_property_string_get_default_alloc": (5, (Merge(2, 3, optional=True),)),
    "RNA_string_get_alloc": (5, (Merge(2, 3, optional=True),)),
    "RNA_struct_name_get_alloc": (4, (Merge(1, 2, optional=True),)),
    "RNA_struct_name_get_alloc_ex": (5, (Merge(1, 2, optional=True),)),
    "alloc_audio_stream": (8, (Merge(5, 6),)),
    "button_anim_expression_get": (3, (Merge(1, 2, optional=True),)),
    "button_convert_to_unit_alt_name": (3, (Merge(1, 2),)),
    "button_string_get": (3, (Merge(1, 2),)),
    "button_string_get_ex": (6, (Merge(1, 2),)),
    "copy_bytes_truncated": (2, (Merge(0, 1),)),
    "copy_utf8_truncated": (2, (Merge(0, 1),)),
    "file_path_to_ui_path": (3, (Merge(1, 2),)),
    "frame_filename_set": (6, (Merge(0, 1),)),
    "headerResize": (4, (Merge(2, 3),)),
    "headerRotation": (4, (Merge(1, 2),)),
    "labelfunc": (4, (Merge(2, 3, wrap_array=True),)),
    "ntreeCompositCryptomatteLayerPrefix": (3, (Merge(1, 2),)),
    "rna_ViewLayer_path_buffer_get": (3, (Merge(1, 2),)),
    "rna_object_uvlayer_name_set": (4, (Merge(2, 3),)),
    "rna_object_vcollayer_name_set": (4, (Merge(2, 3),)),
    "rna_object_vgroup_name_set": (4, (Merge(2, 3),)),
    "seq_multiview_name": (6, (Merge(4, 5),)),
    "seq_multiview_view_filepath_get": (6, (Merge(3, 4),)),
    "text_clip_middle_ex": (None, (Merge(1, 4),)),
    "text_clip_multiline_middle": (6, (Merge(2, 3),)),
}

# Functions local to a file, see "Local Functions" below.
# File -> {function: (old argument count, merges)}, relative to the repository root.
LOCAL_FUNCTIONS: dict[str, FunctionTable] = {
    "source/blender/blenkernel/intern/autoexec.cc": {
        "autoexec_dirpath_resolve": (5, (Merge(3, 4),)),
    },
    "source/blender/blenkernel/intern/packedFile.cc": {
        "unpack_generate_paths": (6, (Merge(2, 3), Merge(4, 5))),
    },
    "source/blender/blenkernel/intern/pointcache.cc": {
        "ptcache_dt_to_str": (3, (Merge(0, 1),)),
    },
    "source/blender/blenkernel/intern/preferences.cc": {
        "strncpy_py_module": (3, (Merge(0, 2),)),
        "url_ensure_trailing_slash": (2, (Merge(0, 1),)),
    },
    "source/blender/blenlib/intern/fileops_c.cc": {
        "path_destination_ensure_filename": (4, (Merge(2, 3),)),
    },
    "source/blender/blenlib/intern/system_win32.cc": {
        "bli_windows_get_module_name": (3, (Merge(1, 2),)),
        "bli_windows_get_module_version": (3, (Merge(1, 2),)),
    },
    "source/blender/editors/armature/pose_transform.cc": {
        "pose_copybuffer_filepath_get": (2, (Merge(0, 1),)),
    },
    "source/blender/editors/interface/interface_handlers.cc": {
        "but_copy_color": (3, (Merge(1, 2),)),
        "but_copy_menu": (4, (Merge(2, 3),)),
        "but_copy_numeric_array": (3, (Merge(1, 2),)),
        "but_copy_numeric_value": (3, (Merge(1, 2),)),
        "but_copy_operator": (4, (Merge(2, 3),)),
        "but_copy_popover": (3, (Merge(1, 2),)),
        "but_copy_text": (3, (Merge(1, 2),)),
        "float_array_to_string": (4, (Merge(2, 3),)),
    },
    "source/blender/editors/interface/regions/interface_region_search.cc": {
        "str_tolower_titlecaps_ascii": (2, (Merge(0, 1),)),
    },
    "source/blender/editors/interface/view2d/view2d_draw.cc": {
        "frame_to_string": (5, (Merge(3, 4),)),
        "frame_to_time_string": (5, (Merge(3, 4),)),
        "to_string": (5, (Merge(3, 4, wrap_array=True),)),
    },
    "source/blender/editors/physics/physics_fluid.cc": {
        "fluid_job_init": (5, (Merge(3, 4),)),
    },
    "source/blender/editors/render/render_shading.cc": {
        "material_copybuffer_filepath_get": (2, (Merge(0, 1),)),
    },
    "source/blender/editors/sculpt_paint/mesh/paint_image_proj.cc": {
        "get_default_texture_layer_name_for_object": (4, (Merge(2, 3),)),
    },
    "source/blender/editors/space_clip/tracking_ops_solve.cc": {
        "solve_camera_initjob": (5, (Merge(3, 4),)),
    },
    "source/blender/editors/space_file/file_ops.cc": {
        "filenum_newname": (3, (Merge(0, 1),)),
    },
    "source/blender/editors/space_file/fsmenu.cc": {
        "fsmenu_entry_generate_name": (3, (Merge(1, 2),)),
    },
    "source/blender/editors/space_node/clipboard.cc": {
        "node_copybuffer_filepath_get": (2, (Merge(0, 1),)),
    },
    "source/blender/editors/space_outliner/outliner_edit.cc": {
        "outliner_copybuffer_filepath_get": (2, (Merge(0, 1),)),
    },
    "source/blender/editors/space_sequencer/sequencer_clipboard.cc": {
        "sequencer_copybuffer_filepath_get": (2, (Merge(0, 1),)),
    },
    "source/blender/editors/space_sequencer/sequencer_retiming_draw.cc": {
        "speed_label_str_get": (4, (Merge(2, 3),)),
    },
    "source/blender/editors/space_sequencer/sequencer_timeline_draw.cc": {
        "draw_seq_text_get_overlay_string": (4, (Merge(2, 3),)),
        "draw_seq_text_get_source": (3, (Merge(1, 2),)),
    },
    "source/blender/editors/space_view3d/view3d_draw.cc": {
        "get_fps_string": (3, (Merge(1, 2),)),
    },
    "source/blender/editors/space_view3d/view3d_gizmo_ruler.cc": {
        "ruler_item_as_string": (5, (Merge(2, 3),)),
    },
    "source/blender/editors/space_view3d/view3d_ops.cc": {
        "view3d_copybuffer_filepath_get": (2, (Merge(0, 1),)),
    },
    "source/blender/editors/transform/transform_mode_translate.cc": {
        "translate_dist_to_str": (5, (Merge(0, 1),)),
    },
    "source/blender/imbuf/intern/thumbs.cc": {
        "escape_uri_string": (4, (Merge(1, 2),)),
        "thumbname_from_uri": (3, (Merge(1, 2),)),
        "thumbpath_from_uri": (4, (Merge(1, 2),)),
        "thumbpathname_from_uri": (6, (Merge(1, 2, optional=True), Merge(3, 4, optional=True))),
    },
    "source/blender/imbuf/movie/intern/movie_proxy_indexer.cc": {
        "get_proxy_dir": (3, (Merge(1, 2),)),
    },
    "source/blender/imbuf/movie/intern/movie_util.cc": {
        "ffmpeg_log_to_buffer": (4, (Merge(0, 1),)),
    },
    "source/blender/makesrna/intern/makesrna.cc": {
        "rna_construct_function_name": (5, (Merge(0, 1),)),
        "rna_construct_wrapper_function_name": (5, (Merge(0, 1),)),
    },
    "source/blender/makesrna/intern/rna_particle.cc": {
        "rna_ParticleDupliWeight_name_get_impl": (3, (Merge(1, 2),)),
        "rna_ParticleTarget_name_get_impl": (3, (Merge(1, 2),)),
    },
    "source/blender/makesrna/intern/rna_path.cc": {
        "rna_path_array_multi_string_from_flat_index": (6, (Merge(4, 5),)),
        "rna_path_token": (3, (Merge(1, 2),)),
        "rna_path_token_in_brackets": (4, (Merge(1, 2),)),
    },
    "source/blender/python/gpu/gpu_py_texture.cc": {
        "pygpu_texture_size_check": (5, (Merge(3, 4),)),
    },
    "source/blender/python/intern/bpy_interface_run.cc": {
        "bpy_text_filepath_get": (4, (Merge(0, 1),)),
    },
    "source/blender/python/intern/bpy_rna.cc": {
        "pyrna_func_error_prefix": (5, (Merge(3, 4),)),
    },
    "source/blender/render/intern/render_result.cc": {
        "render_result_exr_file_cache_path": (3, (ArrayParam(2, "FILE_CACHE_MAX"),)),
    },
    "source/blender/windowmanager/intern/wm_event_query.cc": {
        "event_ids_from_flag": (5, (Merge(0, 1),)),
    },
    "source/blender/windowmanager/intern/wm_files.cc": {
        "wm_autosave_location": (1, (ArrayParam(0, "FILE_MAX"),)),
    },
}

# Buffer & size parameter pairs, rewritten in the definitions of callbacks taking them.
PARAMETERS = (
    ("label", "label_maxncpy"),
    ("label", "maxlen"),
    ("path_dst", "path_dst_maxncpy"),
    ("prop", "len"),
    ("propvalue", "propvalue_maxncpy"),
    ("value", "value_length"),
)

# String functions -> (version taking the span, size argument index, minimum argument count),
# for calls passed a parameter pair, see `BLI_string.hh` & `BLI_string_utf8.hh`.
STRING_MACROS = {
    "BLI_snprintf": ("SNPRINTF", 1, 4),
    "BLI_snprintf_rlen": ("SNPRINTF_RLEN", 1, 4),
    "BLI_snprintf_utf8": ("SNPRINTF_UTF8", 1, 4),
    "BLI_snprintf_utf8_rlen": ("SNPRINTF_UTF8_RLEN", 1, 4),
    "BLI_strncpy": ("STRNCPY", 2, 3),
    "BLI_strncpy_rlen": ("STRNCPY_RLEN", 2, 3),
    "BLI_strncpy_utf8": ("STRNCPY_UTF8", 2, 3),
    "BLI_strncpy_utf8_rlen": ("STRNCPY_UTF8_RLEN", 2, 3),
    "BLI_strnlen": ("STRNLEN", 1, 2),
    "BLI_strnlen_utf8": ("STRNLEN_UTF8", 1, 2),
    "BLI_vsnprintf": ("VSNPRINTF", 1, 4),
    "BLI_vsnprintf_rlen": ("VSNPRINTF_RLEN", 1, 4),
    "BLI_vsnprintf_utf8": ("VSNPRINTF_UTF8", 1, 4),
    "BLI_vsnprintf_utf8_rlen": ("VSNPRINTF_UTF8_RLEN", 1, 4),
}

SOURCE_EXT = (".c", ".cc", ".cpp", ".h", ".hh", ".hpp", ".inl", ".mm")

# Already updated, relative to the repository root.
EXCLUDE_FILES = {
    "source/blender/blenkernel/BKE_bpath.hh",
    "source/blender/blenkernel/intern/bpath.cc",
    "source/blender/blenlib/BLI_path_utils.hh",
    "source/blender/blenlib/intern/path_utils.cc",
}

# Words in the name of a size variable,
# for functions where the argument count can't tell old calls apart.
SIZE_WORDS = {"size", "len", "maxncpy", "maxlen"}
# Upper-case names which aren't sizes, the separator of `BLI_string_join_by_sep_char` for example.
NOT_SIZE_NAMES = {"SEP", "ALTSEP"}

# Type names for `char *` (WIN32).
CHAR_POINTER_TYPES = {"PCHAR", "LPSTR"}

# Integer types for sizes (`uint` lexes as a name, the others as keywords).
SIZE_TYPES = {"int", "uint", "size_t", "int32_t", "uint32_t", "int64_t", "uint64_t"}

# Declared types (without white-space) of spans of `char`.
SPAN_TYPE = re.compile(r"(?:blender::)?(?:MutableCStr|MutableSpan<char>)")
# Declared types (without white-space) of containers of `char` which convert to a span.
CHAR_CONTAINER_TYPE = re.compile(
    r"(?:blender::)?(?:Array|Vector)<char(?:,[^<>]*)?>"
    r"|std::(?:vector<char>|array<char,[^<>]*>)"
)

# -----------------------------------------------------------------------------
# Validation


def table_errors() -> Iterator[str]:
    """The errors in ``FUNCTIONS`` & ``LOCAL_FUNCTIONS``, as an index out of range would fail part way through."""
    tables = [("FUNCTIONS", FUNCTIONS)] + [("LOCAL_FUNCTIONS[{!r}]".format(f), t) for f, t in LOCAL_FUNCTIONS.items()]
    for table_name, table in tables:
        for name, (argc, merges) in table.items():
            prefix = "{:s}: {:s}".format(table_name, name)
            if not merges:
                yield "{:s}: no merges".format(prefix)
            if argc is None:
                # The pair is told apart by the arguments themselves, see `is_old_call`.
                if len(merges) != 1 or not isinstance(merges[0], Merge):
                    yield "{:s}: a varying argument count needs a single `Merge`".format(prefix)
                continue
            for merge in merges:
                if any(not 0 <= index < argc for index in merge.indices):
                    yield "{:s}: {!r} is out of range for {:d} arguments".format(prefix, merge, argc)
                if isinstance(merge, Merge) and merge.buffer == merge.size:
                    yield "{:s}: {!r} uses the same argument twice".format(prefix, merge)
                if isinstance(merge, ArrayParam) and table is FUNCTIONS:
                    yield "{:s}: `ArrayParam` is only supported for local functions".format(prefix)
    for filepath in LOCAL_FUNCTIONS:
        if not os.path.exists(filepath):
            yield "LOCAL_FUNCTIONS: {!r} doesn't exist".format(filepath)


# -----------------------------------------------------------------------------
# Tokens


class Token(NamedTuple):
    """A token from the lexer, at the character offset ``pos``."""
    pos: int
    kind: _TokenType
    value: str

    @property
    def end(self) -> int:
        return self.pos + len(self.value)

    @property
    def nesting(self) -> int:
        return 1 if self.is_punct("([{") else -1 if self.is_punct(")]}") else 0

    def is_a(self, *kinds: _TokenType) -> bool:
        return any(self.kind[: len(kind)] == kind for kind in kinds)

    def matches(self, kind: _TokenType, *values: str) -> bool:
        return self.is_a(kind) and self.value in values

    def is_punct(self, chars: str) -> bool:
        return self.matches(Punctuation, *chars)

    def is_char_type(self) -> bool:
        """Is this ``char`` or a type name for ``char *``?"""
        return self.matches(Keyword.Type, "char") or (self.kind is Name and self.value in CHAR_POINTER_TYPES)

    def is_size_type(self) -> bool:
        """Is this an integer type for a size?"""
        return (self.is_a(Keyword.Type) or self.kind is Name) and self.value in SIZE_TYPES

    def is_name(self, value: str) -> bool:
        return self.kind is Name and self.value == value

    def is_ident(self, name: str) -> bool:
        """Like ``is_name``, also matching a commented out name, ``/*name*/``."""
        if self.is_a(Comment):
            return self.value.strip("/* ") == name
        return self.is_name(name)


# The stubs don't cover the lexers.
class SourceLexer(CppLexer):  # type: ignore[misc]
    # Lex pre-processor directives as code, otherwise calls in the test macros are not updated.
    tokens = {
        "macro": [(r"[^\n]*(?:\\\n[^\n]*)*\n?", using(this), "#pop")],  # type: ignore[no-untyped-call]
    }


LEXER = SourceLexer()


def tokenize(text: str) -> list[Token]:
    """The tokens of ``text``, without white-space or pre-processor directives (their contents are kept)."""
    tokens = (Token(pos, kind, value) for pos, kind, value in LEXER.get_tokens_unprocessed(text))
    # Line continuations (in macros) are white-space too.
    return [tok for tok in tokens if tok.value.strip() not in {"", "\\"} and not tok.is_a(Comment.Preproc)]


def seek(tokens: list[Token], i: int, depth: int) -> int:
    """The index of the first token from ``i`` where the bracket nesting (relative to ``i``) reaches ``depth``."""
    level = 0
    for j in range(i, len(tokens)):
        level += tokens[j].nesting
        if level == depth:
            return j
    raise ValueError("unbalanced bracket")


class Arg(NamedTuple):
    """An argument of a call (or a parameter of a declaration), with the range of its text."""
    tokens: list[Token]
    begin: int
    end: int
    text: str

    @staticmethod
    def from_tokens(text: str, tokens: list[Token], empty_pos: int = 0) -> "Arg":
        """The argument made of ``tokens``, an empty argument is at ``empty_pos``."""
        begin, end = (tokens[0].pos, tokens[-1].end) if tokens else (empty_pos, empty_pos)
        return Arg(tokens, begin, end, text[begin:end])

    @property
    def key(self) -> str:
        """The text without white-space, for comparison."""
        return "".join(tok.value for tok in self.tokens)

    def is_size(self) -> bool:
        """Does this look like a buffer size?"""
        if self.key in NOT_SIZE_NAMES:
            return False
        return all(tok.is_a(Keyword, Name, Number, Operator, Punctuation) for tok in self.tokens) and any(
            tok.matches(Keyword, "sizeof")
            or tok.is_a(Number)
            or (tok.is_a(Name) and (tok.value.isupper() or not SIZE_WORDS.isdisjoint(tok.value.lower().split("_"))))
            for tok in self.tokens
        )


def is_named_bracket(tokens: list[Token], i: int, names: FunctionTable) -> bool:
    """Is token ``i`` one of ``names`` followed by an opening bracket?"""
    return tokens[i].value in names and i + 1 < len(tokens) and tokens[i + 1].is_punct("(")


def is_call(tokens: list[Token], i: int, names: FunctionTable) -> bool:
    """Is token ``i`` the name of a call to one of ``names``?"""
    # Definitions lex the name as `Name.Function`, so declarations aren't mistaken for old calls.
    return tokens[i].kind is Name and is_named_bracket(tokens, i, names)


def is_call_or_definition(tokens: list[Token], i: int, names: FunctionTable) -> bool:
    """Is token ``i`` the name of a call to (or a declaration or definition of) one of ``names``?"""
    return tokens[i].is_a(Name) and is_named_bracket(tokens, i, names)


def match_tokens(tokens: list[Token], i: int, checks: tuple[Callable[[Token], bool], ...]) -> list[Token] | None:
    """The tokens from ``i`` when each passes its check in turn."""
    window = tokens[i: i + len(checks)] if i >= 0 else []
    if len(window) == len(checks) and all(check(tok) for check, tok in zip(checks, window)):
        return window
    return None


def is_member_access(tokens: list[Token], i: int) -> bool:
    """Is the name at token ``i`` a member, ``a.name`` or ``a->name``?"""
    prev = tokens[i - 1]
    return prev.is_punct(".") or (prev.matches(Operator, ">") and tokens[i - 2].matches(Operator, "-"))


def split_args(text: str, tokens: list[Token], i_open: int) -> tuple[list[Arg], int]:
    """The arguments within the brackets opened at token ``i_open``, along with the index of the closing bracket."""
    args = []
    depth = 0
    first = i_open + 1
    for j in range(i_open, len(tokens)):
        depth += tokens[j].nesting
        if depth == 0 or (depth == 1 and tokens[j].is_punct(",")):
            args.append(Arg.from_tokens(text, tokens[first:j], tokens[j].pos))
            first = j + 1
        if depth == 0:
            return args, j
    raise ValueError("unbalanced bracket")


# -----------------------------------------------------------------------------
# Rewrites


class Edit(NamedTuple):
    """The replacement of ``text[begin:end]`` with ``new``."""
    begin: int
    end: int
    new: str


class Rewrite(NamedTuple):
    """The edits for one site."""
    edits: list[Edit]
    # Text around the edits to show in previews, the whole call for example.
    context: tuple[int, int] | None = None
    # The positions of the tokens it replaces, for a rewrite using the pair as a whole (see `compound_rewrite`).
    replaced: frozenset[int] = frozenset()

    @property
    def begin(self) -> int:
        begin = min(edit.begin for edit in self.edits)
        return min(begin, self.context[0]) if self.context else begin

    @property
    def end(self) -> int:
        end = max(edit.end for edit in self.edits)
        return max(end, self.context[1]) if self.context else end

    def preview(self, text: str) -> tuple[str, str]:
        """The text before & after."""
        old = text[self.begin: self.end]
        return old, apply_edits(old, [Edit(e.begin - self.begin, e.end - self.begin, e.new) for e in self.edits])


def apply_edits(text: str, edits: list[Edit]) -> str:
    """The ``text`` with the ``edits`` applied, which must not overlap."""
    edits = sorted(edits, reverse=True)
    assert all(a.begin >= b.end for a, b in zip(edits, edits[1:])), "overlapping edits"
    for begin, end, new in edits:
        text = text[:begin] + new + text[end:]
    return text


def is_parameter(arg: Arg) -> bool:
    """Is this a parameter declaration (so the "call" is a declaration or definition)?"""
    if char_parameter(arg) is not None:
        return True
    # A type followed by the name, `MutableCStr name` for example.
    tokens = [tok for tok in arg.tokens if not tok.matches(Keyword, "const")]
    return len(tokens) >= 2 and tokens[-1].kind is Name and (tokens[-2].kind is Name or tokens[-2].is_a(Keyword.Type))


def size_removal(args: list[Arg], merge: Merge) -> Edit:
    """The removal of the size argument (or parameter) along with the comma separating it from the buffer."""
    size = args[merge.size]
    if merge.size > merge.buffer:
        return Edit(args[merge.size - 1].end, size.end, "")
    return Edit(size.begin, args[merge.size + 1].begin, "")


def own_line(text: str, begin: int, end: int) -> tuple[int, int] | None:
    """The range of the line holding ``text[begin:end]``, none when anything else is on the line."""
    line_begin = text.rfind("\n", 0, begin) + 1
    line_end = text.find("\n", end) + 1
    if line_end and not text[line_begin:begin].strip() and not text[end:line_end].strip():
        return line_begin, line_end
    return None


def is_old_call(args: list[Arg], argc: int | None, merges: tuple[Merge | ArrayParam, ...]) -> bool:
    """
    Is the call in its old form, by its argument count (or the pair's arguments, for a varying count)?
    Calls keep their arguments for an ``ArrayParam``, so this is true for each of those (see ``array_argument_known``).
    """
    if argc is not None:
        return len(args) == argc
    # Variadic or default arguments: only the arguments themselves tell an old call apart,
    # the pair precedes the variable or default arguments (a single `Merge`, see `table_errors`).
    (merge,) = merges
    assert isinstance(merge, Merge)
    return (
        len(args) > merge.size
        and not args[merge.buffer].key.startswith(SPAN + "(")
        and args[merge.size].is_size()
    )


class BufferKind(enum.Enum):
    """How a buffer is declared."""
    ARRAY = enum.auto()  # A `char` array of a fixed size.
    SPAN = enum.auto()  # A span of `char`.
    CONTAINER = enum.auto()  # A container of `char` which converts to a span, `Array<char, 64>` for example.


class Buffer(NamedTuple):
    """A declared buffer, with the ``size`` of an array (the factories only set a size for arrays)."""
    kind: BufferKind
    size: str | None = None

    @staticmethod
    def array(size: str) -> "Buffer":
        return Buffer(BufferKind.ARRAY, size)

    @staticmethod
    def span() -> "Buffer":
        return Buffer(BufferKind.SPAN)

    @staticmethod
    def container() -> "Buffer":
        return Buffer(BufferKind.CONTAINER)

    @property
    def is_sized(self) -> bool:
        """Does the buffer know its own size (a span or a container)?"""
        return self.kind is not BufferKind.ARRAY


def parameter_start(tokens: list[Token], i: int) -> int:
    """The index of the first token of the parameter holding token ``i``."""
    return stop_before(tokens, i, ",") + 1


def declared_buffer(tokens: list[Token], i: int, name: str) -> Buffer | None:
    """
    The declaration of ``name`` visible from token ``i`` when it's a span or a local ``char`` array (or container),
    none for any other declaration (a pointer or an array parameter for example) or when it can't be found.
    """
    # Closed blocks before token `i` aren't visible.
    depth = 0
    # Stop before token 0, a declared name follows its type.
    for j in range(i - 1, 0, -1):
        tok = tokens[j]
        if tok.is_punct("}"):
            depth += 1
            continue
        if tok.is_punct("{"):
            depth = max(depth - 1, 0)
            continue
        if depth or not tok.is_name(name):
            continue
        prev = tokens[j - 1]
        # A use of the name, not a declaration.
        if is_member_access(tokens, j) or not (
            prev.is_punct(",") or prev.matches(Operator, "*", "&", ">") or prev.is_a(Keyword) or prev.kind is Name
        ):
            continue
        # A declaration in brackets is a parameter (or a use in a call).
        statement = statement_start(tokens, j)
        in_brackets = statement is None
        if in_brackets and prev.is_punct(","):
            continue
        start = parameter_start(tokens, j) if statement is None else statement
        while tokens[start].is_a(Comment) or tokens[start].matches(Keyword, "static"):
            start += 1
        declared_type = "".join(tok.value for tok in tokens[start:j] if not tok.matches(Keyword, "const"))
        if SPAN_TYPE.fullmatch(declared_type):
            return Buffer.span()
        if not in_brackets and CHAR_CONTAINER_TYPE.fullmatch(declared_type):
            return Buffer.container()
        if in_brackets or not (tokens[start].is_char_type() and tokens[j + 1].is_punct("[")):
            return None
        return Buffer.array("".join(tok.value for tok in tokens[j + 2: seek(tokens, j + 1, 0)]))
    return None


def array_argument_known(tokens: list[Token], i: int, args: list[Arg], param: ArrayParam) -> bool:
    """
    Is the argument for ``param`` in the call at token ``i`` known to have the size,
    a span or a local array of that size? Anything else would only assume it.
    """
    if len(args) <= param.buffer:
        return False
    dst = args[param.buffer]
    if dst.key.startswith(SPAN + "("):
        return True
    if not (len(dst.tokens) == 1 and dst.tokens[0].kind is Name):
        return False
    buffer = declared_buffer(tokens, i, dst.key)
    return buffer is not None and (buffer.is_sized or buffer.size == param.size_key)


def sized_argument(text: str, tokens: list[Token], i: int, dst: Arg, size: Arg) -> str | None:
    """
    The argument for a buffer & size taken from a span or container declared visible from token ``i``,
    none when they aren't: ``X.data(), X.size()`` to ``X``,
    for a span ``X.data() + offset, X.size() - offset`` to ``X.drop_front(offset)``.
    """
    data = match_tokens(dst.tokens, 0, (
        lambda tok: tok.kind is Name,
        lambda tok: tok.is_punct("."),
        lambda tok: tok.value == "data",
        lambda tok: tok.is_punct("("),
        lambda tok: tok.is_punct(")"),
    ))
    if data is None:
        return None
    name = data[0].value
    if (buffer := declared_buffer(tokens, i, name)) is None or not buffer.is_sized:
        return None
    # The size may be cast, `size_t(X.size())`.
    size_key = name + ".size()"
    size_keys = {size_key} | {"{:s}({:s})".format(size_type, size_key) for size_type in SIZE_TYPES}
    offset_tokens = dst.tokens[len(data):]
    if not offset_tokens:
        return name if size.key in size_keys else None
    # An offset, `+ offset`.
    if buffer.kind is not BufferKind.SPAN or len(offset_tokens) < 2 or not offset_tokens[0].matches(Operator, "+"):
        return None
    offset_tokens = offset_tokens[1:]
    offset_key = "".join(tok.value for tok in offset_tokens)
    if size.key not in {key + "-" + offset_key for key in size_keys}:
        return None
    return "{:s}.drop_front({:s})".format(name, text[offset_tokens[0].pos: offset_tokens[-1].end])


def span_argument(merge: Merge, dst: Arg, size: Arg, array_size: str | None = None) -> str | None:
    """
    The span replacing the buffer argument, none when the array binds to it directly.
    The ``array_size`` is the size ``dst`` was declared with, when it's a local array.
    """
    array_keys = ["sizeof({:s})".format(dst.key), "ARRAY_SIZE({:s})".format(dst.key)]
    if array_size is not None:
        array_keys.append(array_size)
    if size.key in array_keys:
        return "{:s}({:s})".format(SPAN, dst.text) if merge.wrap_array else None
    if dst.key in {"nullptr", "NULL"} and size.key == "0":
        return "std::nullopt" if merge.optional else "{}"
    return "{:s}({:s}, {:s})".format(SPAN, dst.text, size.text)


def call_rewrite(
    text: str, tokens: list[Token], i: int, functions: FunctionTable
) -> Rewrite | None:
    """The rewrite for the call to a function in ``functions`` at token ``i``, none when already updated."""
    argc, merges = functions[tokens[i].value]
    args, i_close = split_args(text, tokens, i + 1)
    if not is_old_call(args, argc, merges):
        return None
    if is_declaration(args, merges):
        return None
    edits = []
    for merge in merges:
        # Calls keep their array arguments, a call which can't is reported (see `array_argument_known`).
        if isinstance(merge, ArrayParam):
            continue
        dst = args[merge.buffer]
        edits.append(size_removal(args, merge))
        # A buffer & size taken from a span or container, `X.data(), X.size()`.
        if not merge.wrap_array:
            if (sized := sized_argument(text, tokens, i, dst, args[merge.size])) is not None:
                edits.append(Edit(dst.begin, dst.end, sized))
                continue
        buffer = None
        if len(dst.tokens) == 1 and dst.tokens[0].kind is Name:
            buffer = declared_buffer(tokens, i, dst.key)
        array_size = buffer.size if buffer is not None else None
        new = span_argument(merge, dst, args[merge.size], array_size)
        if new is not None:
            edits.append(Edit(dst.begin, dst.end, new))
    if not edits:
        return None
    return Rewrite(edits, (tokens[i].pos, tokens[i_close].end))


def match_parameter(tokens: list[Token], i: int, name: str, size: str) -> tuple[Token, Token, Token] | None:
    """
    The name, size type & size tokens when ``char *name, size_t size`` (or another integer type)
    starts at token ``i``, none for a read-only buffer (``const char *name``).
    """
    if i and tokens[i - 1].matches(Keyword, "const"):
        return None
    checks: tuple[Callable[[Token], bool], ...] = (
        lambda tok: tok.matches(Keyword.Type, "char"),
        lambda tok: tok.matches(Operator, "*"),
        lambda tok: tok.is_ident(name),
        lambda tok: tok.is_punct(","),
        lambda tok: tok.is_size_type(),
        lambda tok: tok.is_ident(size),
    )
    # Extra tokens allow for `const` before the size & a line comment.
    window = [
        tok for tok in tokens[i: i + len(checks) + 2] if not (tok.matches(Keyword, "const") or tok.is_a(Comment.Single))
    ]
    if (match := match_tokens(window, 0, checks)) is None:
        return None
    _char, _star, tok_name, _comma, tok_size_type, tok_size = match
    return tok_name, tok_size_type, tok_size


def body_range(tokens: list[Token], i_close: int) -> range:
    """The body following the parameter list closed at token ``i_close``, empty for a declaration."""
    if i_close + 1 < len(tokens) and tokens[i_close + 1].is_punct("{"):
        return range(i_close + 2, seek(tokens, i_close + 1, 0))
    return range(0)


class Pair(NamedTuple):
    """A ``name`` & ``size`` pair which became a span."""
    name: str
    size: str
    # The type of the size, none for an array where the size is a constant which is left as-is.
    size_type: str | None
    # An `std::optional` span.
    optional: bool = False

    @property
    def span(self) -> str:
        """The span expression."""
        return "*" + self.name if self.optional else self.name

    @property
    def access(self) -> str:
        """The prefix to access the span's members."""
        return self.name + ("->" if self.optional else ".")


def clamped_size(text: str, tokens: list[Token], arg: Arg, size: str) -> str | None:
    """The other value when ``arg`` is ``std::min(n, size)`` (in either order), none for anything else."""
    if arg.key[:9] != "std::min(" or not arg.tokens[-1].is_punct(")"):
        return None
    i_open = next(j for j, tok in enumerate(tokens) if tok.pos == arg.tokens[0].pos) + 4
    if not tokens[i_open].is_punct("("):
        return None
    args, i_close = split_args(text, tokens, i_open)
    if len(args) != 2 or tokens[i_close].pos != arg.tokens[-1].pos:
        return None
    keys = [a.key for a in args]
    if keys[1] == size:
        n = args[0]
    elif keys[0] == size:
        n = args[1]
    else:
        return None
    # A 64-bit cast is redundant as `take_front` takes an `int64_t`, `size_t(len)` for example.
    toks = n.tokens
    if (
        len(toks) >= 4
        and toks[0].value in {"size_t", "int64_t", "uint64_t"}
        and toks[1].is_punct("(")
        and seek(toks, 1, 0) == len(toks) - 1
    ):
        return text[toks[2].pos: toks[-2].end]
    return n.text


def macro_rewrite(text: str, tokens: list[Token], i: int, pair: Pair) -> Rewrite | None:
    """The rewrite to a macro for the string function call at token ``i`` passed the ``pair``."""
    name, size = pair.name, pair.size
    macro, size_index, argc = STRING_MACROS[tokens[i].value]
    args, i_close = split_args(text, tokens, i + 1)
    if len(args) < argc:
        return None
    dst, dst_size = args[0], args[size_index]
    edits = [
        Edit(tokens[i].pos, tokens[i].end, macro),
        # Remove the size along with the comma before it.
        Edit(args[size_index - 1].end, dst_size.end, ""),
    ]
    if dst.key == name and dst_size.key == size:
        if pair.optional:
            edits.append(Edit(dst.begin, dst.end, pair.span))
        return Rewrite(edits, (tokens[i].pos, tokens[i_close].end), frozenset((dst.begin, dst_size.begin)))
    # A size clamped to the buffer: `name, std::min(n, size)`.
    if dst.key == name and (n := clamped_size(text, tokens, dst_size, size)) is not None:
        edits.append(Edit(dst.begin, dst.end, "{:s}take_front({:s})".format(pair.access, n)))
        replaced = frozenset(tok.pos for tok in dst.tokens + dst_size.tokens)
        return Rewrite(edits, (tokens[i].pos, tokens[i_close].end), replaced)
    # An offset into the buffer: `name + offset, size - offset` or `&name[offset], size - offset`.
    offset_tokens = None
    if len(dst.tokens) >= 3 and dst.tokens[0].value == name and dst.tokens[1].matches(Operator, "+"):
        offset_tokens = dst.tokens[2:]
    elif (
        len(dst.tokens) >= 5
        and dst.tokens[0].matches(Operator, "&")
        and dst.tokens[1].value == name
        and dst.tokens[2].is_punct("[")
        and seek(dst.tokens, 2, 0) == len(dst.tokens) - 1
    ):
        offset_tokens = dst.tokens[3:-1]
    if offset_tokens is None:
        return None
    offset = text[offset_tokens[0].pos: offset_tokens[-1].end]
    if dst_size.key != "{:s}-{:s}".format(size, "".join(tok.value for tok in offset_tokens)):
        return None
    edits.append(Edit(dst.begin, dst.end, "{:s}drop_front({:s})".format(pair.access, offset)))
    replaced = frozenset(tok.pos for tok in dst.tokens + dst_size.tokens)
    return Rewrite(edits, (tokens[i].pos, tokens[i_close].end), replaced)


def span_collapse(text: str, tokens: list[Token], i: int, pair: Pair) -> Rewrite | None:
    """The rewrite of ``MutableCStr(name, size)`` at token ``i`` to the span."""
    args, i_close = split_args(text, tokens, i + 1)
    if [arg.key for arg in args] != [pair.name, pair.size]:
        return None
    replaced = frozenset((args[0].begin, args[1].begin))
    return Rewrite([Edit(tokens[i].pos, tokens[i_close].end, pair.span)], replaced=replaced)


def is_unary(tokens: list[Token], i: int, body: range) -> bool:
    """Is the operator at token ``i`` unary (not following a value)?"""
    if i == body.start:
        return True
    prev = tokens[i - 1]
    return prev.is_punct("(;{},[") or prev.is_a(Operator) or prev.matches(Keyword, "return")


def is_condition(tokens: list[Token], i: int) -> bool:
    """Is the name at token ``i`` only tested (where an optional converts to a bool)?"""
    prev, after = tokens[i - 1], tokens[i + 1]
    if prev.matches(Operator, "!") or (prev.matches(Operator, "&", "|") and tokens[i - 2].value == prev.value):
        return True
    if after.matches(Operator, "?") or (after.matches(Operator, "&", "|") and tokens[i + 2].value == after.value):
        return True
    return prev.is_punct("(") and after.is_punct(")") and tokens[i - 2].matches(Keyword, "if", "while")


def stop_before(tokens: list[Token], i: int, stops: str) -> int:
    """
    The index of the nearest ``stops`` punctuation (outside brackets) or unmatched opening bracket
    before token ``i``, -1 for neither.
    """
    nesting = 0
    for j in range(i - 1, -1, -1):
        if tokens[j].is_punct(")"):
            nesting += 1
        elif tokens[j].is_punct("("):
            if nesting == 0:
                return j
            nesting -= 1
        elif nesting == 0 and tokens[j].is_punct(stops):
            return j
    return -1


def statement_start(tokens: list[Token], i: int) -> int | None:
    """The index of the first token of the statement holding token ``i``, none when it's in brackets."""
    j = stop_before(tokens, i, ";{}")
    return None if j != -1 and tokens[j].is_punct("(") else j + 1


def statement_end(tokens: list[Token], i: int) -> int:
    """The index of the ``;`` ending the statement starting at token ``i``."""
    depth = 0
    for j in range(i, len(tokens)):
        depth += tokens[j].nesting
        if depth == 0 and tokens[j].is_punct(";"):
            return j
    raise ValueError("unterminated statement")


def is_assignment(tokens: list[Token], i: int, name: str) -> bool:
    """Does the statement at token ``i`` assign to ``name``?"""
    return (
        tokens[i].is_name(name)
        and tokens[i - 1].is_punct(";{}")
        and tokens[i + 1].matches(Operator, "=")
        and not tokens[i + 2].matches(Operator, "=")
    )


def assignment_rewrite(text: str, tokens: list[Token], i: int, pair: Pair) -> Rewrite | None:
    """The rewrite of ``name = buffer; size = buffer_size;`` at token ``i`` to ``name = span;``."""
    i_name_end = statement_end(tokens, i)
    if not is_assignment(tokens, i_name_end + 1, pair.size):
        return None
    i_size_end = statement_end(tokens, i_name_end + 1)
    ranges = ((i + 2, i_name_end), (i_name_end + 3, i_size_end))
    args = [Arg.from_tokens(text, tokens[first:last]) for first, last in ranges]
    edits = []
    if (span := span_argument(Merge(0, 1), args[0], args[1])) is not None:
        edits.append(Edit(args[0].begin, args[0].end, span))
    # Remove the size assignment, along with its line (or the space before it when the line is shared).
    size_begin, size_end = tokens[i_name_end + 1].pos, tokens[i_size_end].end
    begin, end = own_line(text, size_begin, size_end) or (tokens[i_name_end].end, size_end)
    edits.append(Edit(begin, end, ""))
    return Rewrite(edits, (tokens[i].pos, end), frozenset(tok.pos for tok in tokens[i: i_size_end + 1]))


class Use(enum.Enum):
    """How a single token uses a ``name`` & ``size`` pair which became a span."""
    SIZE = enum.auto()  # The size, `size`.
    DEREFERENCE = enum.auto()  # The first character, `*name`.
    CONDITION = enum.auto()  # Tested, `if (name)`, for an optional span.
    ELEMENT = enum.auto()  # An element or member, `name[i]` or `name.x`.
    ELEMENT_ADDRESS = enum.auto()  # The address of an element, `&name[i]`.
    POINTER = enum.auto()  # Any other use, as a pointer.


# Uses passing on a raw pointer, which rely on the size without the span checking it.
RAW_POINTER_USES = {Use.ELEMENT_ADDRESS, Use.POINTER}


class BodyRewrites(NamedTuple):
    """The rewrites for a body, along with the uses which pass on a raw pointer."""
    rewrites: list[Rewrite]
    # Uses in `RAW_POINTER_USES`.
    raw_pointers: list[Token]


def compound_rewrite(text: str, tokens: list[Token], i: int, pair: Pair) -> Rewrite | None:
    """The rewrite of a call or assignment at token ``i`` using the pair as a whole."""
    tok = tokens[i]
    if tok.value in STRING_MACROS and tokens[i + 1].is_punct("("):
        return macro_rewrite(text, tokens, i, pair)
    if tok.value == SPAN and tokens[i + 1].is_punct("("):
        return span_collapse(text, tokens, i, pair)
    if is_assignment(tokens, i, pair.name):
        return assignment_rewrite(text, tokens, i, pair)
    return None


def classify_use(tokens: list[Token], i: int, body: range, pair: Pair) -> Use | None:
    """How token ``i`` uses the pair, none when it isn't a use (a member of the same name for example)."""
    tok = tokens[i]
    if is_member_access(tokens, i):
        return None
    if pair.size_type is not None and tok.value == pair.size:
        return Use.SIZE
    if tok.value != pair.name:
        return None
    prev = tokens[i - 1]
    if prev.matches(Operator, "*") and is_unary(tokens, i - 1, body):
        return Use.DEREFERENCE
    if pair.optional and is_condition(tokens, i):
        return Use.CONDITION
    if i + 1 < body.stop and tokens[i + 1].is_punct(".["):
        if tokens[i + 1].is_punct("[") and prev.matches(Operator, "&") and is_unary(tokens, i - 1, body):
            return Use.ELEMENT_ADDRESS
        return Use.ELEMENT
    return Use.POINTER


# Calls which need their arguments to have the same type (or a type matching the size).
SAME_TYPE_CALLS = {"min", "max", "clamp", "MIN2", "MAX2", "CLAMP", "CLAMP_MIN", "CLAMP_MAX"}
UNSIGNED_SIZE_TYPES = {"uint", "size_t", "uint32_t", "uint64_t"}


def enclosing_call(text: str, tokens: list[Token], i: int) -> tuple[Token, list[Arg]] | None:
    """The name & arguments of the call holding token ``i`` as an argument (directly), none when it isn't one."""
    j = stop_before(tokens, i, ";{}")
    if j <= 0 or not tokens[j].is_punct("(") or tokens[j - 1].kind is not Name:
        return None
    args, _ = split_args(text, tokens, j)
    return tokens[j - 1], args


def is_unsigned_variable(tokens: list[Token], i: int, name: str) -> bool:
    """Is ``name`` declared before token ``i`` with an unsigned size type, `size_t name = ...` for example?"""
    for j in range(i - 1, 0, -1):
        tok = tokens[j]
        if tok.is_name(name) and not is_member_access(tokens, j) and tokens[j - 1].is_size_type():
            return tokens[j - 1].value in UNSIGNED_SIZE_TYPES
    return False


def comparison_at(tokens: list[Token], k: int) -> int:
    """The number of tokens of a comparison operator starting at token ``k``, zero for none."""
    tok, after = tokens[k], tokens[k + 1]
    if tok.matches(Operator, "<", ">"):
        # Not `->`, `<<` or `>>`.
        if (tok.value == ">" and tokens[k - 1].matches(Operator, "-")) or after.value == tok.value:
            return 0
        if tokens[k - 1].value == tok.value:
            return 0
        return 2 if after.matches(Operator, "=") else 1
    if tok.matches(Operator, "=", "!") and after.matches(Operator, "=") and not tokens[k - 1].matches(Operator):
        return 2
    return 0


def comparison_operand(tokens: list[Token], i: int) -> list[Token] | None:
    """The other operand when the size at token ``i`` is compared (``<``, ``==`` etc.), none when it isn't."""
    # The bounds of the sub-expression holding the size.
    depth = 0
    first = 0
    for k in range(i - 1, 0, -1):
        tok = tokens[k]
        if tok.is_punct(")"):
            depth += 1
        elif tok.is_punct("("):
            if depth == 0:
                first = k + 1
                break
            depth -= 1
        elif depth == 0 and (tok.is_punct(",;{}?:") or (tok.matches(Operator, "&", "|") and tokens[k - 1].value == tok.value)):
            first = k + 1
            break
    depth = 0
    last = len(tokens)
    for k in range(i + 1, len(tokens)):
        tok = tokens[k]
        if tok.is_punct("("):
            depth += 1
        elif tok.is_punct(")"):
            if depth == 0:
                last = k
                break
            depth -= 1
        elif depth == 0 and (tok.is_punct(",;{}?:") or (tok.matches(Operator, "&", "|") and tokens[k + 1].value == tok.value)):
            last = k
            break
    depth = 0
    for k in range(first, last):
        tok = tokens[k]
        depth += tok.nesting
        if depth or k == i or not (n := comparison_at(tokens, k)):
            continue
        return tokens[k + n: last] if k > i else tokens[first:k]
    return None


def is_unsigned_operand(tokens: list[Token], i: int, operand: list[Token]) -> bool:
    """Is the ``operand`` (before token ``i``) made only of unsigned variables, numbers & additions?"""
    if not operand:
        return False
    for tok in operand:
        if tok.is_a(Number) or tok.matches(Operator, "+", "*") or tok.is_punct("()"):
            continue
        if tok.kind is Name and is_unsigned_variable(tokens, i, tok.value):
            continue
        return False
    return True


def size_cast_needed(text: str, tokens: list[Token], i: int, size_type: str) -> bool:
    """Does the size replacing token ``i`` need a cast to keep the type of ``size_type``?"""
    # Conversions are errors with these flags (GCC).
    if "BLI_strict_flags.hh" in text:
        return True
    if (call := enclosing_call(text, tokens, i)) is not None:
        name, args = call
        if name.value in SAME_TYPE_CALLS:
            return True
        # Variadic arguments to a format string, `"%d"` takes an `int` for example.
        if any(arg.tokens and arg.tokens[0].is_a(String) and "%" in arg.text for arg in args):
            return True
    if tokens[i - 2].matches(Keyword, "auto") or tokens[i - 3].matches(Keyword, "auto"):
        return True
    # A signed operand compared with an unsigned size would no longer be converted to unsigned.
    if size_type in UNSIGNED_SIZE_TYPES and (operand := comparison_operand(tokens, i)) is not None:
        return not is_unsigned_operand(tokens, i, operand)
    return False


def use_rewrite(use: Use, tokens: list[Token], i: int, pair: Pair, text: str) -> Rewrite | None:
    """The rewrite for the ``use`` of the pair at token ``i``, none when it's left as-is."""
    tok = tokens[i]
    if use is Use.SIZE:
        assert pair.size_type is not None
        # Cast to the type of a variable the size initializes: `int len = size;`.
        cast_type = pair.size_type
        declaration = match_tokens(tokens, i - 3, (
            Token.is_size_type,
            lambda tok: tok.kind is Name,
            lambda tok: tok.matches(Operator, "="),
            lambda tok: tok.is_name(pair.size),
            lambda tok: tok.is_punct(";"),
        ))
        if declaration is not None:
            cast_type = declaration[0].value
        new = pair.access + "size()"
        if size_cast_needed(text, tokens, i, cast_type):
            new = "{:s}({:s})".format(cast_type, new)
    elif use is Use.DEREFERENCE:
        prev = tokens[i - 1]
        new = "({:s})[0]".format(pair.span) if pair.optional else pair.name + "[0]"
        return Rewrite([Edit(prev.pos, tok.end, new)])
    elif use is Use.CONDITION:
        return None
    elif use in {Use.ELEMENT, Use.ELEMENT_ADDRESS}:
        if not pair.optional:
            return None
        new = "({:s})".format(pair.span)
    else:
        new = pair.access + "data()"
    return Rewrite([Edit(tok.pos, tok.end, new)])


def body_rewrites(text: str, tokens: list[Token], body: range, pair: Pair) -> BodyRewrites:
    """The rewrites for each use of the ``pair`` in the ``body``."""
    result = BodyRewrites([], [])
    # Tokens already replaced by a call or assignment rewrite.
    done: set[int] = set()
    for i in body:
        tok = tokens[i]
        # A name at the start of a line followed by `:` lexes as a label, `cond ?\n name :`.
        if not tok.is_a(Name) or tok.pos in done:
            continue
        if (compound := compound_rewrite(text, tokens, i, pair)) is not None:
            done |= compound.replaced
            result.rewrites.append(compound)
            continue
        if (use := classify_use(tokens, i, body, pair)) is None:
            continue
        if use in RAW_POINTER_USES:
            result.raw_pointers.append(tok)
        if (rewrite := use_rewrite(use, tokens, i, pair, text)) is not None:
            result.rewrites.append(rewrite)
    return result


def parameter_rewrites(text: str, tokens: list[Token], i: int) -> Iterator[Rewrite]:
    """The rewrites for a ``char *name, size_t size`` parameter pair at token ``i`` & each use in the body."""
    for name, size in PARAMETERS:
        if (match := match_parameter(tokens, i, name, size)) is None:
            continue
        tok_name, tok_size_type, tok_size = match
        new = SPAN + " " + ("/*{:s}*/".format(name) if tok_name.is_a(Comment) else name)
        yield Rewrite([Edit(tokens[i].pos, tok_size.end, new)])
        body = body_range(tokens, seek(tokens, i, -1))
        yield from body_rewrites(text, tokens, body, Pair(name, size, tok_size_type.value)).rewrites
        return


def call_rewrites(text: str, tokens: list[Token], functions: FunctionTable) -> Iterator[Rewrite]:
    """The rewrites for each call to one of ``functions``."""
    for i in range(len(tokens)):
        if not is_call(tokens, i, functions):
            continue
        try:
            rewrite = call_rewrite(text, tokens, i, functions)
        except ValueError:
            # Unbalanced brackets, the compiler will complain.
            continue
        if rewrite is not None:
            yield rewrite


def rewrites(text: str) -> Iterator[Rewrite]:
    """The rewrites for calls to the ``FUNCTIONS`` & definitions taking the ``PARAMETERS`` in ``text``."""
    tokens = tokenize(text)
    yield from call_rewrites(text, tokens, FUNCTIONS)
    for i, tok in enumerate(tokens):
        if not tok.matches(Keyword.Type, "char"):
            continue
        # Each site is collected in full, so a failure part way through doesn't leave it half updated.
        try:
            collected = list(parameter_rewrites(text, tokens, i))
        except ValueError:
            # Unbalanced brackets, the compiler will complain.
            continue
        yield from collected


# -----------------------------------------------------------------------------
# Local Functions
#
# A second pass for the `LOCAL_FUNCTIONS`, which pass their buffer on to the functions above.
# The calls are updated first, then the definitions take the spans those calls were given.


def local_call_rewrites(text: str, functions: FunctionTable) -> Iterator[Rewrite]:
    """The rewrites for calls to the local ``functions``."""
    return call_rewrites(text, tokenize(text), functions)


def doc_param_rewrite(tokens: list[Token], i: int, size: str) -> Rewrite | None:
    """The removal of ``\\param size:`` from the doc-string before the definition at token ``i``."""
    j = i - 1
    while j >= 0 and not (tokens[j].is_a(Comment) or tokens[j].is_punct(";{}")):
        j -= 1
    if j < 0 or not tokens[j].is_a(Comment.Multiline):
        return None
    comment = tokens[j]
    # The line & any continuation lines, up to a blank line, the next command or the end.
    m = re.search(
        r"^[ \t]*\*[ \t]*\\param " + re.escape(size) + r":?[ \t].*\n(?:[ \t]*\*[ \t]+[^\s\\/].*\n)*",
        comment.value,
        re.M,
    )
    if m is None:
        return None
    begin, end = m.span()
    # Don't leave a blank line before the end.
    if comment.value[end:].strip() == "*/":
        if (blank := re.search(r"^[ \t]*\*[ \t]*\n\Z", comment.value[:begin], re.M)) is not None:
            begin = blank.start()
    return Rewrite([Edit(comment.pos + begin, comment.pos + end, "")])


class CharParameter(NamedTuple):
    """A ``char *name`` or ``char name[size]`` parameter."""
    # The type & the name, without a leading `const`.
    declaration: list[Token]
    # The tokens of the size of an array, none for a pointer.
    size: list[Token] | None
    # A read-only buffer, `const char *name`.
    is_const: bool = False

    @property
    def name(self) -> str:
        return self.declaration[-1].value


def char_parameter(arg: Arg) -> CharParameter | None:
    """The ``char`` buffer parameter declared by ``arg``, none for anything else (a call's argument for example)."""
    tokens = arg.tokens
    is_const = bool(tokens) and tokens[0].matches(Keyword, "const")
    if is_const:
        tokens = tokens[1:]
    i_bracket = next((j for j, tok in enumerate(tokens) if tok.is_punct("[")), len(tokens))
    declaration = tokens[:i_bracket]
    if not (declaration and declaration[0].is_char_type() and declaration[-1].kind is Name):
        return None
    if i_bracket == len(tokens):
        return CharParameter(declaration, None, is_const)
    if not tokens[-1].is_punct("]"):
        return None
    return CharParameter(declaration, tokens[i_bracket + 1: -1], is_const)


def is_declaration(args: list[Arg], merges: tuple[Merge | ArrayParam, ...]) -> bool:
    """Is this a declaration (or definition), its buffers are parameters rather than arguments?"""
    return any(is_parameter(args[merge.buffer]) for merge in merges if len(args) > merge.buffer)


def array_arguments_known(tokens: list[Token], i: int, args: list[Arg], merges: tuple[Merge | ArrayParam, ...]) -> bool:
    """Are the array arguments of the call at token ``i`` known to have their sizes?"""
    return all(array_argument_known(tokens, i, args, merge) for merge in merges if isinstance(merge, ArrayParam))


def takes_char_buffer(args: list[Arg], merges: tuple[Merge | ArrayParam, ...]) -> bool:
    """Is this a declaration (or definition) still taking a ``char`` buffer (read-only buffers too)?"""
    return any(char_parameter(args[merge.buffer]) is not None for merge in merges if len(args) > merge.buffer)


class LocalSite(NamedTuple):
    """A call to (or a declaration or definition of) a local function."""
    # The index of the name token.
    i: int
    name: str
    merges: tuple[Merge | ArrayParam, ...]
    # The arguments & the index of the closing bracket, none when the brackets are unbalanced.
    brackets: tuple[list[Arg], int] | None


def local_sites(text: str, tokens: list[Token], functions: FunctionTable) -> Iterator[LocalSite]:
    """The calls, declarations & definitions of the local ``functions``."""
    for i, tok in enumerate(tokens):
        if not is_call_or_definition(tokens, i, functions):
            continue
        _argc, merges = functions[tok.value]
        try:
            brackets: tuple[list[Arg], int] | None = split_args(text, tokens, i + 1)
        except ValueError:
            brackets = None
        yield LocalSite(i, tok.value, merges, brackets)


def local_definition_rewrites(
    text: str, functions: FunctionTable
) -> Iterator[Rewrite]:
    """The rewrites for the declarations & definitions of the local ``functions``."""
    tokens = tokenize(text)
    # Each function's declarations & definitions are updated together or not at all,
    # a prototype must not be updated when its definition can't be.
    function_rewrites: dict[str, list[Rewrite]] = {}
    refused: set[str] = set()
    for site in local_sites(text, tokens, functions):
        # Unbalanced brackets, the definition is reported as not updated.
        if site.brackets is None:
            refused.add(site.name)
            continue
        args, i_close = site.brackets
        try:
            definition = definition_rewrites(text, tokens, site.i, args, i_close, site.merges)
        except ValueError:
            refused.add(site.name)
            continue
        if is_declaration(args, site.merges):
            if not definition and takes_char_buffer(args, site.merges):
                refused.add(site.name)
        elif not array_arguments_known(tokens, site.i, args, site.merges):
            refused.add(site.name)
        function_rewrites.setdefault(site.name, []).extend(definition)
    for name, name_rewrites in function_rewrites.items():
        if name not in refused:
            yield from name_rewrites


def array_definition_rewrites(
    text: str, tokens: list[Token], args: list[Arg], body: range, param: ArrayParam
) -> list[Rewrite]:
    """
    The rewrites for a ``char name[size]`` parameter & each use of it in the ``body``,
    none unless the parameter is declared with that size.
    """
    if len(args) <= param.buffer:
        return []
    dst = args[param.buffer]
    # Only `char name[size]`, not a pointer or an array of pointers.
    parameter = char_parameter(dst)
    if parameter is None or parameter.is_const or parameter.size is None or len(parameter.declaration) != 2:
        return []
    if "".join(tok.value for tok in parameter.size) != param.size_key:
        return []
    name = parameter.name
    # The size of an array parameter is the size of a pointer, that of a span differs.
    for j in body:
        if tokens[j].matches(Keyword, "sizeof"):
            operand = tokens[j + 2] if tokens[j + 1].is_punct("(") else tokens[j + 1]
            if operand.is_name(name):
                return []
    body_result = body_rewrites(text, tokens, body, Pair(name, param.size_key, None))
    # Only when the span's size is respected: passing on the pointer (to `BLI_path_abs` for example)
    # relies on the array size, converting would only hide that.
    if body_result.raw_pointers:
        return []
    return [Rewrite([Edit(dst.begin, dst.end, SPAN + " " + name)])] + body_result.rewrites


def definition_rewrites(
    text: str, tokens: list[Token], i: int, args: list[Arg], i_close: int, merges: tuple[Merge | ArrayParam, ...]
) -> list[Rewrite]:
    """
    The rewrites for the definition named at token ``i`` (with the parameters ``args``) & each use of them
    in the body, none unless it takes each of the buffer & size pairs (so it's never half updated).
    """
    result: list[Rewrite] = []
    for merge in merges:
        if isinstance(merge, ArrayParam):
            if not (array_result := array_definition_rewrites(text, tokens, args, body_range(tokens, i_close), merge)):
                return []
            result += array_result
            continue
        if len(args) <= max(merge.buffer, merge.size):
            return []
        dst, size = args[merge.buffer], args[merge.size]
        # Only `char *name` (or `char name[SIZE]`) & integer `size` parameters, not calls.
        if (parameter := char_parameter(dst)) is None or parameter.is_const:
            return []
        size_type = next((tok.value for tok in size.tokens[:-1] if tok.is_size_type()), None)
        if size_type is None or size.tokens[-1].kind is not Name:
            return []
        name = parameter.name
        span_type = "std::optional<{:s}>".format(SPAN) if merge.optional else SPAN
        edits = [Edit(dst.begin, dst.end, "{:s} {:s}".format(span_type, name)), size_removal(args, merge)]
        result.append(Rewrite(edits))
        if (doc := doc_param_rewrite(tokens, i, size.tokens[-1].value)) is not None:
            result.append(doc)
        pair = Pair(name, size.tokens[-1].value, size_type, merge.optional)
        result += body_rewrites(text, tokens, body_range(tokens, i_close), pair).rewrites
    return result


def local_stale_sites(text: str, functions: FunctionTable) -> Iterator[Token]:
    """
    The names of definitions of ``functions`` still taking a ``char`` buffer, calls still to be updated
    & calls passing an array argument without a known size.
    """
    tokens = tokenize(text)
    for site in local_sites(text, tokens, functions):
        if site.brackets is None:
            yield tokens[site.i]
            continue
        args, _i_close = site.brackets
        if takes_char_buffer(args, site.merges):
            yield tokens[site.i]
        elif not is_declaration(args, site.merges):
            try:
                is_stale = (
                    not array_arguments_known(tokens, site.i, args, site.merges)
                    or call_rewrite(text, tokens, site.i, functions) is not None
                )
            except ValueError:
                is_stale = True
            if is_stale:
                yield tokens[site.i]


# -----------------------------------------------------------------------------
# Size Variables
#
# A final pass for array sizes held in a variable, `const size_t buf_maxncpy = sizeof(buf);`.
# When the variable is only used for `MutableCStr(buf, buf_maxncpy)`, pass the array instead.

# `size_t size = sizeof(name);` (or another integer type).
SIZE_VARIABLE_CHECKS: tuple[Callable[[Token], bool], ...] = (
    Token.is_size_type,
    lambda tok: tok.kind is Name,
    lambda tok: tok.matches(Operator, "="),
    lambda tok: tok.matches(Keyword, "sizeof"),
    lambda tok: tok.is_punct("("),
    lambda tok: tok.kind is Name,
    lambda tok: tok.is_punct(")"),
    lambda tok: tok.is_punct(";"),
)


def span_checks(name: str, size: str) -> tuple[Callable[[Token], bool], ...]:
    """The checks for ``MutableCStr(name, size)``."""
    return (
        lambda tok: tok.is_name(SPAN),
        lambda tok: tok.is_punct("("),
        lambda tok: tok.is_name(name),
        lambda tok: tok.is_punct(","),
        lambda tok: tok.is_name(size),
        lambda tok: tok.is_punct(")"),
    )


def size_variable_rewrites(text: str, text_orig: str) -> Iterator[Rewrite]:
    """The rewrites for each size variable, where ``text_orig`` is the text before this update."""
    tokens = tokenize(text)
    for i in range(len(tokens)):
        if (declaration := match_tokens(tokens, i, SIZE_VARIABLE_CHECKS)) is None:
            continue
        size, name = declaration[1].value, declaration[5].value
        i_begin = i - 1 if i and tokens[i - 1].matches(Keyword, "const") else i
        if (line := own_line(text, tokens[i_begin].pos, declaration[-1].end)) is None:
            continue
        # Only spans made by this update, existing code is left as-is.
        if re.search(r"\b{:s}\(\s*{:s}\s*,\s*{:s}\s*\)".format(SPAN, re.escape(name), re.escape(size)), text_orig):
            continue
        i_next = i + len(declaration)
        try:
            # The rest of the block declaring the variable.
            i_end = seek(tokens, i_next, -1)
        except ValueError:
            continue
        uses = [j for j in range(i_next, i_end) if tokens[j].is_name(size)]
        checks = span_checks(name, size)
        spans = [match_tokens(tokens, j - 4, checks) for j in uses]
        if not spans or None in spans:
            continue
        yield Rewrite([Edit(line[0], line[1], "")])
        for span in spans:
            assert span is not None
            yield Rewrite([Edit(span[0].pos, span[-1].end, name)])


# -----------------------------------------------------------------------------
# Files

NAMES = tuple(FUNCTIONS) + tuple(name for name, _ in PARAMETERS)


def line_number(text: str, pos: int) -> int:
    """The line number of ``pos`` in ``text``, from 1."""
    return text.count("\n", 0, pos) + 1


def single_line(s: str) -> str:
    """The text on a single line, for reports."""
    return " ".join(s.split())


class FileResult(NamedTuple):
    """The result of updating a file."""
    num_rewrites: int
    # The changes (for a dry run).
    report: list[str]
    warnings: list[str]


def update_file(filepath: str, dry_run: bool) -> FileResult:
    """Update the file, returning the number of rewrites, the changes to report & any warnings."""
    with open(filepath, encoding="utf-8", errors="surrogateescape") as fh:
        text = fh.read()
    local = LOCAL_FUNCTIONS.get(os.path.normpath(filepath), {})
    # Lexing is slow, skip files which can't be affected.
    if not local and not any(name in text for name in NAMES):
        return FileResult(0, [], [])
    passes: list[Callable[[str], Iterator[Rewrite]]] = [rewrites]
    if local:
        passes += [
            functools.partial(local_call_rewrites, functions=local),
            functools.partial(local_definition_rewrites, functions=local),
        ]
    passes.append(functools.partial(size_variable_rewrites, text_orig=text))
    text_new = text
    num_rewrites = 0
    report = []
    warnings = []
    for rewrites_pass in passes:
        found = list(rewrites_pass(text_new))
        if dry_run:
            for rewrite in found:
                old, new = rewrite.preview(text_new)
                line = line_number(text_new, rewrite.begin)
                report.append("{:s}:{:d}: {:s}".format(filepath, line, single_line(old)))
                report.append("{:s}  -> {:s}".format(" " * len(filepath), single_line(new)))
        if found:
            text_new = apply_edits(text_new, [edit for rewrite in found for edit in rewrite.edits])
            num_rewrites += len(found)
    # Calls & definitions which must change together, a definition not updated breaks the build.
    for tok in (local_stale_sites(text_new, local) if local else ()):
        line = line_number(text_new, tok.pos)
        warnings.append("{:s}:{:d}: warning: `{:s}` was not updated".format(filepath, line, tok.value))
    if not dry_run and num_rewrites:
        with open(filepath, "w", encoding="utf-8", errors="surrogateescape") as fh:
            fh.write(text_new)
        # The file is expected to be formatted, so format all of it.
        subprocess.run(["clang-format", "-i", filepath], check=True)
    return FileResult(num_rewrites, report, warnings)


def update_files(filepaths: list[str], dry_run: bool) -> Iterator[FileResult]:
    """Update each file, yielding the results as each is done."""
    update = functools.partial(update_file, dry_run=dry_run)
    if USE_MULTIPROCESSING:
        with multiprocessing.Pool() as pool:
            yield from pool.imap(update, filepaths)
    else:
        yield from map(update, filepaths)


def source_files(paths: list[str]) -> Iterator[str]:
    """The source files of ``paths``, which may be files or directories."""
    for path in paths:
        if os.path.isdir(path):
            for dirpath, _, filenames in os.walk(path):
                for filename in sorted(filenames):
                    if filename.endswith(SOURCE_EXT):
                        yield os.path.join(dirpath, filename)
        else:
            yield path


def main() -> int:
    parser = argparse.ArgumentParser(description=(__doc__ or "").split("\n\n")[0])
    parser.add_argument("paths", nargs="*", default=["intern", "source"])
    parser.add_argument("--dry-run", action="store_true", help="Print the changes without writing.")
    args = parser.parse_args()

    if errors := list(table_errors()):
        for error in errors:
            print("error:", error)
        return 1

    filepaths = [f for f in source_files(args.paths) if os.path.normpath(f) not in EXCLUDE_FILES]
    total = files = warnings = 0
    for result in update_files(filepaths, args.dry_run):
        for line in result.report + result.warnings:
            print(line)
        warnings += len(result.warnings)
        if result.num_rewrites:
            total += result.num_rewrites
            files += 1
    print("{:s} {:d} sites in {:d} files".format("would update" if args.dry_run else "updated", total, files))
    # Calls & definitions not updated together break the build, a failure lets scripts stop.
    if warnings:
        print("{:d} warning(s)".format(warnings))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
