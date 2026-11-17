# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Native Files integration, keeping Blender's importer/exporter options in its file browser."""

import os

import bpy
from bpy.props import EnumProperty, StringProperty
from bpy.types import Operator
from _bpy import _ios


def file_browser_poll(context):
    space = context.space_data
    return bool(space and space.type == 'FILE_BROWSER' and
                space.browse_mode == 'FILES' and space.params)


def file_browser_mode(context):
    """Native actions follow the pending Blender operation, not filename editability."""
    space = context.space_data
    if space.params.is_property_readonly("filename"):
        return 'FOLDER'
    operator = space.active_operator
    check_existing = operator.bl_rna.properties.get("check_existing") if operator else None
    if operator and (operator.bl_idname in {'WM_OT_save_mainfile', 'WM_OT_save_as_mainfile'} or
                     operator.bl_idname.startswith(('EXPORT_', 'WM_OT_export')) or
                     (check_existing is not None and check_existing.default)):
        return 'SAVE'
    return 'IMPORT'


def select_path(context, path, *, directory):
    params = context.space_data.params
    selected_directory = os.fsencode(os.path.join(path if directory else os.path.dirname(path), ""))
    filename = os.path.basename(path)
    directory_limit = params.bl_rna.properties['directory'].length_max
    filename_limit = params.bl_rna.properties['filename'].length_max
    if ((directory_limit and len(selected_directory) >= directory_limit) or
            (not directory and filename_limit and len(os.fsencode(filename)) >= filename_limit)):
        raise RuntimeError("This path is too long for Blender. Import a copy into Documents instead")
    if directory:
        # Keep the user's Save As filename while changing the destination folder.
        params.directory = selected_directory
    else:
        if params.is_property_readonly("filename"):
            raise RuntimeError("This browser selects folders. Use Authorize Folder instead")
        params.directory = selected_directory
        params.filename = filename
    params.filter_search = ""
    bpy.ops.file.refresh()
    context.area.tag_redraw()


class FILE_OT_ios_picker(Operator):
    """Import a copy or authorize a folder using the iPadOS Files picker"""
    bl_idname = "file.ios_picker"
    bl_label = "Browse Files"

    mode: EnumProperty(
        items=(
            ('FOLDER', "Authorize Folder", "Remember access to a folder and its contents, including new files"),
            ('IMPORT', "Import a Copy", "Copy a file into Blender Documents without changing the original"),
            ('EXPORT', "Export a Copy", "Export the selected local file using Files"),
        ),
        default='IMPORT',
    )

    @classmethod
    def poll(cls, context):
        return file_browser_poll(context)

    def execute(self, context):
        params = context.space_data.params
        browser_mode = file_browser_mode(context)
        if self.mode == 'IMPORT' and browser_mode in {'FOLDER', 'SAVE'}:
            self.report({'ERROR'}, "Choose and authorize a destination folder instead")
            return {'CANCELLED'}
        if self.mode == 'EXPORT' and browser_mode == 'SAVE':
            self.report({'ERROR'}, "Finish saving before exporting a copy")
            return {'CANCELLED'}
        if self.mode == 'EXPORT' and bpy.data.is_dirty:
            self.report({'ERROR'}, "Save your changes before exporting a copy")
            return {'CANCELLED'}
        directory = os.fsdecode(params.directory)
        path = os.path.join(directory, params.filename) if self.mode == 'EXPORT' else directory
        try:
            self._request = _ios.picker_begin(self.mode, path)
        except (RuntimeError, ValueError) as ex:
            self.report({'ERROR'}, str(ex))
            return {'CANCELLED'}
        self._area = context.area
        self._space = context.space_data
        self._wm = context.window_manager
        self._timer = self._wm.event_timer_add(0.1, window=context.window)
        self._wm.modal_handler_add(self)
        return {'RUNNING_MODAL'}

    def _finish(self):
        if getattr(self, "_request", None) is not None:
            _ios.picker_cancel(self._request)
            self._request = None
        if getattr(self, "_timer", None) is not None:
            try:
                self._wm.event_timer_remove(self._timer)
            except (ReferenceError, ValueError):
                pass
            self._timer = None

    def modal(self, context, event):
        if event.type == 'ESC':
            self._finish()
            return {'CANCELLED'}
        if event.type != 'TIMER':
            return {'RUNNING_MODAL'}
        try:
            if context.area != self._area or context.space_data != self._space or not file_browser_poll(context):
                self._finish()
                return {'CANCELLED'}
            result = _ios.picker_poll(self._request)
            if result['status'] == 'PENDING':
                return {'RUNNING_MODAL'}
            self._finish()
            if result['status'] == 'CANCELLED':
                return {'CANCELLED'}
            if result['status'] == 'ERROR':
                self.report({'ERROR'}, result['error'])
                return {'CANCELLED'}
            if self.mode == 'EXPORT':
                self.report({'INFO'}, "Copy exported to Files")
            else:
                select_path(context, result['path'], directory=self.mode == 'FOLDER')
            return {'FINISHED'}
        except (ReferenceError, RuntimeError, ValueError) as ex:
            self._finish()
            self.report({'ERROR'}, str(ex))
            return {'CANCELLED'}

    def cancel(self, context):
        self._finish()


class FILE_OT_ios_bookmark(Operator):
    """Browse a folder whose permission was saved with Files"""
    bl_idname = "file.ios_bookmark"
    bl_label = "Browse Authorized Item"
    identifier: StringProperty(options={'HIDDEN', 'SKIP_SAVE'})

    @classmethod
    def poll(cls, context):
        return file_browser_poll(context)

    def execute(self, context):
        bookmark = next((item for item in _ios.bookmarks() if item['id'] == self.identifier), None)
        if not bookmark or not bookmark['available']:
            self.report({'ERROR'}, bookmark['error'] if bookmark else "This permission is no longer saved")
            return {'CANCELLED'}
        try:
            select_path(context, bookmark['path'], directory=bookmark['directory'])
        except (RuntimeError, ValueError) as ex:
            self.report({'ERROR'}, str(ex))
            return {'CANCELLED'}
        return {'FINISHED'}


class FILE_OT_ios_bookmark_forget(Operator):
    """Forget this saved permission without deleting the file; other folder grants may still provide access"""
    bl_idname = "file.ios_bookmark_forget"
    bl_label = "Forget Permission"
    identifier: StringProperty(options={'HIDDEN', 'SKIP_SAVE'})

    @classmethod
    def poll(cls, context):
        return file_browser_poll(context)

    def execute(self, context):
        try:
            _ios.bookmark_forget(self.identifier)
        except RuntimeError as ex:
            self.report({'ERROR'}, str(ex))
            return {'CANCELLED'}
        bpy.ops.file.refresh()
        return {'FINISHED'}


class FILE_OT_ios_bookmark_refresh(Operator):
    """Retry saved permissions after reconnecting a drive or restoring access in iPad Settings"""
    bl_idname = "file.ios_bookmark_refresh"
    bl_label = "Refresh Permissions"

    @classmethod
    def poll(cls, context):
        return file_browser_poll(context)

    def execute(self, context):
        try:
            _ios.bookmark_refresh()
        except RuntimeError as ex:
            self.report({'ERROR'}, str(ex))
            return {'CANCELLED'}
        bpy.ops.file.refresh()
        return {'FINISHED'}


classes = (
    FILE_OT_ios_picker,
    FILE_OT_ios_bookmark,
    FILE_OT_ios_bookmark_forget,
    FILE_OT_ios_bookmark_refresh,
)
