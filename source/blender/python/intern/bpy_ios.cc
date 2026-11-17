/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** Private bridge for the built-in iPadOS file browser operators. */

#include <Python.h>
#include <cstring>

#include "BLI_threads.hh"
#include "GHOST_BackgroundTaskIOS.hh"
#include "GHOST_DocumentIOS.hh"
#include "bpy_ios.hh"

namespace blender {

static bool require_main_thread()
{
  if (!BLI_thread_is_main()) {
    PyErr_SetString(PyExc_RuntimeError, "iPadOS file browser operations require the main thread");
    return false;
  }
  return true;
}

static PyObject *ios_error(const std::string &error)
{
  PyErr_SetString(PyExc_RuntimeError, error.c_str());
  return nullptr;
}

static PyObject *ios_picker_begin(PyObject *, PyObject *args)
{
  const char *mode_string, *path = "";
  if (!require_main_thread() || !PyArg_ParseTuple(args, "s|s:picker_begin", &mode_string, &path)) {
    return nullptr;
  }
  using Mode = GHOST_DocumentIOS::PickerMode;
  Mode mode;
  if (strcmp(mode_string, "FOLDER") == 0) {
    mode = Mode::Folder;
  }
  else if (strcmp(mode_string, "IMPORT") == 0) {
    mode = Mode::Import;
  }
  else if (strcmp(mode_string, "EXPORT") == 0) {
    mode = Mode::Export;
  }
  else {
    PyErr_SetString(PyExc_ValueError, "Expected FOLDER, IMPORT or EXPORT");
    return nullptr;
  }
  std::string error;
  uint64_t request = GHOST_DocumentIOS::get().showPicker(mode, path, error);
  return request ? PyLong_FromUnsignedLongLong(request) : ios_error(error);
}

static PyObject *ios_picker_poll(PyObject *, PyObject *args)
{
  unsigned long long request;
  if (!require_main_thread() || !PyArg_ParseTuple(args, "K:picker_poll", &request)) {
    return nullptr;
  }
  const auto result = GHOST_DocumentIOS::get().pickerResult(request);
  using Status = GHOST_DocumentIOS::Status;
  const char *status = result.status == Status::Pending   ? "PENDING" :
                       result.status == Status::Selected  ? "SELECTED" :
                       result.status == Status::Cancelled ? "CANCELLED" :
                                                            "ERROR";
  return Py_BuildValue("{s:s,s:s,s:s}",
                       "status",
                       status,
                       "path",
                       result.path.c_str(),
                       "error",
                       result.error.c_str());
}

static PyObject *ios_picker_cancel(PyObject *, PyObject *args)
{
  unsigned long long request;
  if (!require_main_thread() || !PyArg_ParseTuple(args, "K:picker_cancel", &request)) {
    return nullptr;
  }
  GHOST_DocumentIOS::get().cancelPicker(request);
  Py_RETURN_NONE;
}

static PyObject *ios_bookmarks(PyObject *, PyObject *)
{
  if (!require_main_thread()) {
    return nullptr;
  }
  PyObject *list = PyList_New(0);
  for (const auto &bookmark : GHOST_DocumentIOS::get().bookmarks()) {
    PyObject *item = Py_BuildValue("{s:s,s:s,s:s,s:s,s:O,s:O,s:O}",
                                   "id",
                                   bookmark.identifier.c_str(),
                                   "path",
                                   bookmark.path.c_str(),
                                   "name",
                                   bookmark.name.c_str(),
                                   "error",
                                   bookmark.error.c_str(),
                                   "directory",
                                   bookmark.directory ? Py_True : Py_False,
                                   "available",
                                   bookmark.available ? Py_True : Py_False,
                                   "changed",
                                   bookmark.changed ? Py_True : Py_False);
    if (!item || PyList_Append(list, item) < 0) {
      Py_XDECREF(item);
      Py_DECREF(list);
      return nullptr;
    }
    Py_DECREF(item);
  }
  return list;
}

static PyObject *ios_bookmark_forget(PyObject *, PyObject *args)
{
  const char *identifier;
  if (!require_main_thread() || !PyArg_ParseTuple(args, "s:bookmark_forget", &identifier)) {
    return nullptr;
  }
  std::string error;
  if (!GHOST_DocumentIOS::get().forgetBookmark(identifier, error)) {
    return ios_error(error);
  }
  Py_RETURN_NONE;
}

static PyObject *ios_bookmark_refresh(PyObject *, PyObject *)
{
  if (!require_main_thread()) {
    return nullptr;
  }
  std::string error;
  if (!GHOST_DocumentIOS::get().restoreBookmarks(error)) {
    return ios_error(error);
  }
  Py_RETURN_NONE;
}

static PyObject *ios_storage_error(PyObject *, PyObject *)
{
  return PyUnicode_FromString(GHOST_DocumentIOS::get().storageError().c_str());
}

static PyObject *ios_access(PyObject *, PyObject *args)
{
  const char *path;
  if (!require_main_thread() || !PyArg_ParseTuple(args, "s:access", &path)) {
    return nullptr;
  }
  auto &documents = GHOST_DocumentIOS::get();
  return Py_BuildValue("{s:O,s:O,s:O}",
                       "read",
                       documents.hasAccess(path) ? Py_True : Py_False,
                       "write",
                       documents.hasDirectoryAccess(path) ? Py_True : Py_False,
                       "local",
                       documents.isSandboxPath(path) ? Py_True : Py_False);
}

static PyObject *ios_background_status(PyObject *, PyObject *)
{
  const auto status = GHOST_BackgroundTaskIOS::get().status();
  PyObject *result = Py_BuildValue("{s:O,s:O,s:O,s:O,s:O,s:O,s:f,s:s,s:s}",
                                   "supported",
                                   status.supported ? Py_True : Py_False,
                                   "gpu_supported",
                                   status.gpu_supported ? Py_True : Py_False,
                                   "foreground",
                                   status.foreground ? Py_True : Py_False,
                                   "running",
                                   status.running ? Py_True : Py_False,
                                   "gpu_granted",
                                   status.gpu_granted ? Py_True : Py_False,
                                   "cancelled",
                                   status.cancelled ? Py_True : Py_False,
                                   "progress",
                                   status.progress,
                                   "state",
                                   status.state.c_str(),
                                   "message",
                                   status.message.c_str());
  PyObject *tasks = PyList_New(0);
  if (!result || !tasks) {
    Py_XDECREF(result);
    Py_XDECREF(tasks);
    return nullptr;
  }
  for (const auto &task : GHOST_BackgroundTaskIOS::get().tasks()) {
    PyObject *row = Py_BuildValue("{s:K,s:s,s:s,s:f,s:O,s:O,s:s}",
                                  "token",
                                  static_cast<unsigned long long>(task.token),
                                  "title",
                                  task.title.c_str(),
                                  "state",
                                  task.state.c_str(),
                                  "progress",
                                  task.progress,
                                  "gpu_granted",
                                  task.gpu_granted ? Py_True : Py_False,
                                  "cancelled",
                                  task.cancelled ? Py_True : Py_False,
                                  "message",
                                  task.message.c_str());
    if (!row || PyList_Append(tasks, row) < 0) {
      Py_XDECREF(row);
      Py_DECREF(tasks);
      Py_DECREF(result);
      return nullptr;
    }
    Py_DECREF(row);
  }
  if (PyDict_SetItemString(result, "tasks", tasks) < 0) {
    Py_DECREF(tasks);
    Py_DECREF(result);
    return nullptr;
  }
  Py_DECREF(tasks);
  return result;
}

static PyMethodDef ios_methods[] = {
    {"background_status",
     ios_background_status,
     METH_NOARGS,
     "Inspect iPadOS continued-processing support and active tasks"},
    {"picker_begin", ios_picker_begin, METH_VARARGS, "Present Files and return a request ID"},
    {"picker_poll", ios_picker_poll, METH_VARARGS, "Consume a completed Files result"},
    {"picker_cancel", ios_picker_cancel, METH_VARARGS, "Dismiss a Files request"},
    {"bookmarks", ios_bookmarks, METH_NOARGS, "List authorized folders"},
    {"bookmark_forget",
     ios_bookmark_forget,
     METH_VARARGS,
     "Forget a saved permission, without deleting files"},
    {"bookmark_refresh", ios_bookmark_refresh, METH_NOARGS, "Retry resolving saved permissions"},
    {"storage_error", ios_storage_error, METH_NOARGS, "Return the bookmark storage error"},
    {"access", ios_access, METH_VARARGS, "Query current path access, without granting access"},
    {nullptr, nullptr, 0, nullptr},
};

PyObject *BPY_ios_module()
{
  static PyModuleDef module = {
      PyModuleDef_HEAD_INIT,
      "_bpy._ios",
      "Native iPadOS document access",
      0,
      ios_methods,
      nullptr,
      nullptr,
      nullptr,
      nullptr,
  };
  return PyModule_Create(&module);
}

}  // namespace blender
