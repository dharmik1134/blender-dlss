/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup pygen
 *
 * This file defines the 'vfs' module, a Python wrapper over Blender's virtual file system.
 */

#include <Python.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "BKE_virtual_file_system.hh"

#include "vfs_py_api.hh" /* own include */

namespace blender {

/* -------------------------------------------------------------------- */
/** \name Error Mapping
 * \{ */

/* Map a VFS error to the closest Python built-in exception. */
static void vfs_set_error(const vfs::ErrorCode code, const char *message)
{
  switch (code) {
    case vfs::ErrorCode::InvalidPath:
      PyErr_SetString(PyExc_ValueError, message);
      break;
    case vfs::ErrorCode::NotFound:
      PyErr_SetString(PyExc_FileNotFoundError, message);
      break;
    case vfs::ErrorCode::NotADirectory:
      PyErr_SetString(PyExc_NotADirectoryError, message);
      break;
    case vfs::ErrorCode::AlreadyExists:
      PyErr_SetString(PyExc_FileExistsError, message);
      break;
    case vfs::ErrorCode::PermissionDenied:
    case vfs::ErrorCode::AuthRequired:
      PyErr_SetString(PyExc_PermissionError, message);
      break;
    case vfs::ErrorCode::None:
    case vfs::ErrorCode::Unsupported:
    case vfs::ErrorCode::Network:
    case vfs::ErrorCode::IOError:
      PyErr_SetString(PyExc_OSError, message);
      break;
    case vfs::ErrorCode::Cancelled:
      PyErr_SetString(PyExc_RuntimeError, message);
      break;
  }
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name VfsStats
 * \{ */

struct BPyVfsStats {
  PyObject_HEAD
  vfs::Stats stats;
};

static void BPyVfsStats_dealloc(BPyVfsStats *self)
{
  /* #stats holds a std::string; the default tp_free does not run destructors. */
  self->stats.~Stats();
  Py_TYPE(self)->tp_free(self);
}

static PyObject *py_vfs_stats_name(BPyVfsStats *self, void *unused)
{
  return PyUnicode_DecodeUTF8(
      self->stats.name.c_str(), (Py_ssize_t)self->stats.name.size(), nullptr);
}

#define PY_VFS_STATS_BOOL_GETTER(field) \
  static PyObject *py_vfs_stats_get_##field(BPyVfsStats *self, void *unused) \
  { \
    return PyBool_FromLong(self->stats.field); \
  }

PY_VFS_STATS_BOOL_GETTER(is_folder)
PY_VFS_STATS_BOOL_GETTER(is_hidden)
PY_VFS_STATS_BOOL_GETTER(is_root)
PY_VFS_STATS_BOOL_GETTER(exists)
PY_VFS_STATS_BOOL_GETTER(is_link)
PY_VFS_STATS_BOOL_GETTER(read_only)
PY_VFS_STATS_BOOL_GETTER(is_offline)

static PyObject *py_vfs_stats_size(BPyVfsStats *self, void *unused)
{
  return PyLong_FromLongLong(self->stats.size);
}

static PyObject *py_vfs_stats_last_modification_time(BPyVfsStats *self, void *unused)
{
  return PyLong_FromLongLong(self->stats.last_modification_time);
}

static PyObject *py_vfs_stats_repr(BPyVfsStats *self)
{
  PyObject *name = py_vfs_stats_name(self, nullptr);
  if (name == nullptr) {
    return nullptr;
  }
  PyObject *result = PyUnicode_FromFormat("<vfs.VfsStats '%U'>", name);
  Py_DECREF(name);
  return result;
}

static PyObject *py_vfs_stats_str(BPyVfsStats *self)
{
  const vfs::Stats &stats = self->stats;
  return PyUnicode_FromFormat(
      "VfsStats(name='%s', exists=%s, is_folder=%s, is_hidden=%s, is_root=%s, "
      "is_link=%s, read_only=%s, is_offline=%s, size=%lld, last_modification_time=%lld)",
      stats.name.c_str(),
      stats.exists ? "True" : "False",
      stats.is_folder ? "True" : "False",
      stats.is_hidden ? "True" : "False",
      stats.is_root ? "True" : "False",
      stats.is_link ? "True" : "False",
      stats.read_only ? "True" : "False",
      stats.is_offline ? "True" : "False",
      (long long)stats.size,
      (long long)stats.last_modification_time);
}

static PyGetSetDef BPyVfsStats_getsets[] = {
    {"name", (getter)py_vfs_stats_name, nullptr, "Name of the file or directory.", nullptr},
    {"is_folder",
     (getter)py_vfs_stats_get_is_folder,
     nullptr,
     "True when the item is a directory.",
     nullptr},
    {"is_hidden",
     (getter)py_vfs_stats_get_is_hidden,
     nullptr,
     "True when the item is hidden.",
     nullptr},
    {"is_root",
     (getter)py_vfs_stats_get_is_root,
     nullptr,
     "True when the item is a file-system root.",
     nullptr},
    {"exists", (getter)py_vfs_stats_get_exists, nullptr, "True when the item exists.", nullptr},
    {"is_link",
     (getter)py_vfs_stats_get_is_link,
     nullptr,
     "True when the item is a link or alias to another item.",
     nullptr},
    {"read_only",
     (getter)py_vfs_stats_get_read_only,
     nullptr,
     "True when the item is read-only for the current user.",
     nullptr},
    {"is_offline",
     (getter)py_vfs_stats_get_is_offline,
     nullptr,
     "True when the item contents are not locally available (cloud placeholder).",
     nullptr},
    {"size",
     (getter)py_vfs_stats_size,
     nullptr,
     "Size of the item in bytes, 0 for directories.",
     nullptr},
    {"last_modification_time",
     (getter)py_vfs_stats_last_modification_time,
     nullptr,
     "Seconds since the epoch, -1 when unknown.",
     nullptr},
    {nullptr, 0, nullptr, nullptr, nullptr},
};

static PyTypeObject BPyVfsStats_Type = {
    /*ob_base*/ PyVarObject_HEAD_INIT(nullptr, 0)
    /*tp_name*/ "vfs.VfsStats",
    /*tp_basicsize*/ sizeof(BPyVfsStats),
    /*tp_itemsize*/ 0,
    /*tp_dealloc*/ (destructor)BPyVfsStats_dealloc,
    /*tp_vectorcall_offset*/ 0,
    /*tp_getattr*/ nullptr,
    /*tp_setattr*/ nullptr,
    /*tp_as_async*/ nullptr,
    /*tp_repr*/ (reprfunc)py_vfs_stats_repr,
    /*tp_as_number*/ nullptr,
    /*tp_as_sequence*/ nullptr,
    /*tp_as_mapping*/ nullptr,
    /*tp_hash*/ PyObject_HashNotImplemented,
    /*tp_call*/ nullptr,
    /*tp_str*/ (reprfunc)py_vfs_stats_str,
    /*tp_getattro*/ nullptr,
    /*tp_setattro*/ nullptr,
    /*tp_as_buffer*/ nullptr,
    /*tp_flags*/ Py_TPFLAGS_DEFAULT,
    /*tp_doc*/ "Read-only file status of a VFS entry.",
    /*tp_traverse*/ nullptr,
    /*tp_clear*/ nullptr,
    /*tp_richcompare*/ nullptr,
    /*tp_weaklistoffset*/ 0,
    /*tp_iter*/ nullptr,
    /*tp_iternext*/ nullptr,
    /*tp_methods*/ nullptr,
    /*tp_members*/ nullptr,
    /*tp_getset*/ BPyVfsStats_getsets,
};

/** \} */

/* -------------------------------------------------------------------- */
/** \name VfsPath
 * \{ */

struct BPyVfsPath {
  PyObject_HEAD
  std::unique_ptr<vfs::Entry> entry;
};

static void BPyVfsPath_dealloc(BPyVfsPath *self)
{
  /* #entry is a C++ smart pointer; the default tp_free does not run destructors. */
  self->entry.~unique_ptr();
  Py_TYPE(self)->tp_free(self);
}

/* Shared constructor logic for `VfsPath(...)` and `path(...)`. */
static PyObject *BPyVfsPath_new_impl(PyTypeObject *type, PyObject *args, PyObject *kwds)
{
  char *kwlist[] = {"path", nullptr};
  PyObject *path_obj;
  if (!PyArg_ParseTupleAndKeywords(args, kwds, "O", kwlist, &path_obj)) {
    return nullptr;
  }
  const char *path = PyUnicode_AsUTF8(path_obj);
  if (path == nullptr) {
    return nullptr;
  }

  const auto result = vfs::entry_from_user_path(StringRef(path));
  if (!result.success) {
    vfs_set_error(result.code, result.error_message.c_str());
    return nullptr;
  }

  BPyVfsPath *self = (BPyVfsPath *)PyObject_New(BPyVfsPath, type);
  /* #PyObject_New does not zero memory; move #entry in without assigning. */
  auto entry = std::make_unique<vfs::Entry>(std::move(*result.value));
  new (&self->entry) std::unique_ptr<vfs::Entry>(std::move(entry));
  return (PyObject *)self;
}

static PyObject *BPyVfsPath_new(PyTypeObject *type, PyObject *args, PyObject *kwds)
{
  return BPyVfsPath_new_impl(type, args, kwds);
}

/* Wrap a move-only entry in a new #BPyVfsPath object. */
static PyObject *py_vfs_path_from_entry(vfs::Entry &&entry)
{
  BPyVfsPath *self = (BPyVfsPath *)PyObject_New(BPyVfsPath, &BPyVfsPath_Type);
  auto entry_ptr = std::make_unique<vfs::Entry>(std::move(entry));
  new (&self->entry) std::unique_ptr<vfs::Entry>(std::move(entry_ptr));
  return (PyObject *)self;
}

static PyObject *py_vfs_path_str(BPyVfsPath *self)
{
  const std::string ui_string = vfs::path_to_ui_string(*self->entry);
  return PyUnicode_DecodeUTF8(ui_string.c_str(), (Py_ssize_t)ui_string.size(), nullptr);
}

static PyObject *py_vfs_path_repr(BPyVfsPath *self)
{
  PyObject *ui_string = py_vfs_path_str(self);
  if (ui_string == nullptr) {
    return nullptr;
  }
  PyObject *result = PyUnicode_FromFormat("<vfs.VfsPath '%U'>", ui_string);
  Py_DECREF(ui_string);
  return result;
}

static PyObject *py_vfs_path_get_path(BPyVfsPath *self, void *unused)
{
  const StringRef path = self->entry->path();
  return PyUnicode_DecodeUTF8(path.data(), (Py_ssize_t)path.size(), nullptr);
}

static const char *py_vfs_type_to_string(const vfs::Type type)
{
  switch (type) {
    case vfs::Type::LOCAL:
      return "local";
    case vfs::Type::WEBDAV_HTTP:
      return "webdav_http";
    case vfs::Type::WEBDAV_HTTPS:
      return "webdav_https";
  }
  return "unknown";
}

static PyObject *py_vfs_path_get_type(BPyVfsPath *self, void *unused)
{
  return PyUnicode_FromString(py_vfs_type_to_string(self->entry->type()));
}

static PyObject *py_vfs_path_get_parent(BPyVfsPath *self, void *unused)
{
  std::optional<vfs::Entry> parent = self->entry->parent();
  if (!parent) {
    Py_RETURN_NONE;
  }
  return py_vfs_path_from_entry(std::move(*parent));
}

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_join_doc,
    "join(name) -> VfsPath\n"
    "\n"
    "   Return a new path with a single path component #name joined to this path.\n"
    "   Raises ValueError when #name is empty or contains separators, or is '.' or '..'.");
static PyObject *py_vfs_path_join(BPyVfsPath *self, PyObject *args)
{
  PyObject *name_obj;
  if (!PyArg_ParseTuple(args, "O", &name_obj)) {
    return nullptr;
  }
  const char *name = PyUnicode_AsUTF8(name_obj);
  if (name == nullptr) {
    return nullptr;
  }

  std::optional<vfs::Entry> joined = self->entry->join(StringRef(name));
  if (!joined) {
    PyErr_Format(PyExc_ValueError, "join(): invalid path component '%U'", name_obj);
    return nullptr;
  }
  return py_vfs_path_from_entry(std::move(*joined));
}

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_join_relative_doc,
    "join_relative(rel) -> VfsPath\n"
    "\n"
    "   Return a new path by joining a multi-component relative path to this path.\n"
    "   Raises ValueError when the path is absolute, empty, or contains '..' components.");
static PyObject *py_vfs_path_join_relative(BPyVfsPath *self, PyObject *args)
{
  PyObject *rel_obj;
  if (!PyArg_ParseTuple(args, "O", &rel_obj)) {
    return nullptr;
  }
  const char *rel = PyUnicode_AsUTF8(rel_obj);
  if (rel == nullptr) {
    return nullptr;
  }

  auto result = self->entry->join_relative(StringRef(rel));
  if (!result.success) {
    vfs_set_error(result.code, result.error_message.c_str());
    return nullptr;
  }
  return py_vfs_path_from_entry(std::move(*result.value));
}

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_stat_doc,
    "stat() -> VfsStats\n"
    "\n"
    "   Return the file status of this path.\n"
    "   Uses cached stats when available, otherwise performs a single I/O call.\n"
    "   A missing local path returns stats with #exists == False instead of raising.");
static PyObject *py_vfs_path_stat(BPyVfsPath *self, void *unused)
{
  auto result = self->entry->get_stats();
  if (!result.success) {
    vfs_set_error(result.code, result.error_message.c_str());
    return nullptr;
  }

  BPyVfsStats *stats = (BPyVfsStats *)PyObject_New(BPyVfsStats, &BPyVfsStats_Type);
  /* #BPyVfsStats is not value-initialized by #PyObject_New; construct in place. */
  new (&stats->stats) vfs::Stats(std::move(*result.value));
  return (PyObject *)stats;
}

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_list_dir_doc,
    "list_dir() -> list[VfsPath]\n"
    "\n"
    "   Return the direct children of this directory.\n"
    "   Children carry cached stats, so their #stat() performs no extra I/O.\n"
    "   Raises NotADirectoryError when this path is a file or does not exist.");
static PyObject *py_vfs_path_list_dir(BPyVfsPath *self, void *unused)
{
  auto result = vfs::list_directory(*self->entry, /*ctx=*/nullptr);
  if (!result.success) {
    vfs_set_error(result.code, result.error_message.c_str());
    return nullptr;
  }

  Vector<vfs::Entry> &entries = *result.value;
  PyObject *list = PyList_New((Py_ssize_t)entries.size());
  if (list == nullptr) {
    return nullptr;
  }

  for (size_t i = 0; i < entries.size(); i++) {
    PyObject *entry = py_vfs_path_from_entry(std::move(entries[i]));
    if (entry == nullptr) {
      Py_DECREF(list);
      return nullptr;
    }
    PyList_SET_ITEM(list, (Py_ssize_t)i, entry);
  }
  return list;
}

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_create_folder_doc,
    "create_folder(recursive=False) -> None\n"
    "\n"
    "   Create a folder at this path.\n"
    "   Raises FileExistsError when a folder or file with this name already exists.\n"
    "   With #recursive, create all missing intermediate directories as well; in that case\n"
    "   an existing folder is not an error (`mkdir -p` semantics).");
static PyObject *py_vfs_path_create_folder(BPyVfsPath *self, PyObject *args, PyObject *kwds)
{
  char *kwlist[] = {"recursive", nullptr};
  PyObject *recursive = Py_False;
  if (!PyArg_ParseTupleAndKeywords(args, kwds, "|O", kwlist, &recursive)) {
    return nullptr;
  }
  const int recursive_flag = PyObject_IsTrue(recursive);
  if (recursive_flag < 0) {
    return nullptr;
  }

  const auto result = self->entry->create_directory(recursive_flag != 0);
  if (!result.success) {
    vfs_set_error(result.code, result.error_message.c_str());
    return nullptr;
  }
  Py_RETURN_NONE;
}

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_rename_doc,
    "rename(dest) -> VfsPath\n"
    "\n"
    "   Move this entry to #dest (a str or VfsPath) and update this object in place,\n"
    "   so it refers to the destination afterwards.\n"
    "   Returns this object, so calls can be chained: `a.rename(b).delete()`.\n"
    "   On failure this object is left unchanged.\n"
    "   Raises on a missing source, an existing destination, or a cross-file-system target.");
static PyObject *py_vfs_path_rename(BPyVfsPath *self, PyObject *args, PyObject *kwds)
{
  char *kwlist[] = {"dest", nullptr};
  PyObject *dest_obj;
  if (!PyArg_ParseTupleAndKeywords(args, kwds, "O", kwlist, &dest_obj)) {
    return nullptr;
  }

  std::optional<vfs::Entry> dest;
  if (PyUnicode_Check(dest_obj)) {
    const char *path = PyUnicode_AsUTF8(dest_obj);
    if (path == nullptr) {
      return nullptr;
    }
    const auto parsed = vfs::entry_from_user_path(StringRef(path));
    if (!parsed.success) {
      vfs_set_error(parsed.code, parsed.error_message.c_str());
      return nullptr;
    }
    dest = std::move(*parsed.value);
  }
  else if (Py_TYPE(dest_obj) == &BPyVfsPath_Type) {
    /* Copy, never move out of the other object. */
    dest = *((BPyVfsPath *)dest_obj)->entry;
  }
  else {
    PyErr_Format(PyExc_TypeError,
                 "rename(): dest must be a str or VfsPath, not %.200s",
                 Py_TYPE(dest_obj)->tp_name);
    return nullptr;
  }

  const auto result = self->entry->move(*dest);
  if (!result.success) {
    /* Leave #self untouched on failure. */
    vfs_set_error(result.code, result.error_message.c_str());
    return nullptr;
  }

  /* Update this entry in place so the object now refers to the destination. */
  *self->entry = std::move(*dest);

  Py_INCREF(self);
  return (PyObject *)self;
}

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_delete_doc,
    "delete(recursive=False) -> None\n"
    "\n"
    "   Delete this entry.\n"
    "   A folder must be empty unless #recursive is set, which also deletes its contents.\n"
    "   Raises OSError on a missing path, a file-system root, or a non-empty folder.");
static PyObject *py_vfs_path_delete(BPyVfsPath *self, PyObject *args, PyObject *kwds)
{
  char *kwlist[] = {"recursive", nullptr};
  PyObject *recursive = Py_False;
  if (!PyArg_ParseTupleAndKeywords(args, kwds, "|O", kwlist, &recursive)) {
    return nullptr;
  }
  const int recursive_flag = PyObject_IsTrue(recursive);
  if (recursive_flag < 0) {
    return nullptr;
  }

  const auto result = self->entry->delete_entry(recursive_flag != 0);
  if (!result.success) {
    vfs_set_error(result.code, result.error_message.c_str());
    return nullptr;
  }
  Py_RETURN_NONE;
}

static PyMethodDef BPyVfsPath_methods[] = {
    {"join", (PyCFunction)py_vfs_path_join, METH_VARARGS, py_vfs_path_join_doc},
    {"join_relative",
     (PyCFunction)py_vfs_path_join_relative,
     METH_VARARGS,
     py_vfs_path_join_relative_doc},
    {"stat", (PyCFunction)py_vfs_path_stat, METH_NOARGS, py_vfs_path_stat_doc},
    {"list_dir", (PyCFunction)py_vfs_path_list_dir, METH_NOARGS, py_vfs_path_list_dir_doc},
    {"create_folder",
     (PyCFunction)py_vfs_path_create_folder,
     METH_VARARGS | METH_KEYWORDS,
     py_vfs_path_create_folder_doc},
    {"rename",
     (PyCFunction)py_vfs_path_rename,
     METH_VARARGS | METH_KEYWORDS,
     py_vfs_path_rename_doc},
    {"delete",
     (PyCFunction)py_vfs_path_delete,
     METH_VARARGS | METH_KEYWORDS,
     py_vfs_path_delete_doc},
    {nullptr, nullptr, 0, nullptr},
};

static PyGetSetDef BPyVfsPath_getsets[] = {
    {"path",
     (getter)py_vfs_path_get_path,
     nullptr,
     "Canonical path (native path for local, URL path without host for remote).",
     nullptr},
    {"type",
     (getter)py_vfs_path_get_type,
     nullptr,
     "File system type: 'local', 'webdav_http', or 'webdav_https'.",
     nullptr},
    {"parent",
     (getter)py_vfs_path_get_parent,
     nullptr,
     "The parent directory, or None at a file-system root.",
     nullptr},
    {nullptr, 0, nullptr, nullptr, nullptr},
};

PyTypeObject BPyVfsPath_Type = {
    /*ob_base*/ PyVarObject_HEAD_INIT(nullptr, 0)
    /*tp_name*/ "vfs.VfsPath",
    /*tp_basicsize*/ sizeof(BPyVfsPath),
    /*tp_itemsize*/ 0,
    /*tp_dealloc*/ (destructor)BPyVfsPath_dealloc,
    /*tp_vectorcall_offset*/ 0,
    /*tp_getattr*/ nullptr,
    /*tp_setattr*/ nullptr,
    /*tp_as_async*/ nullptr,
    /*tp_repr*/ (reprfunc)py_vfs_path_repr,
    /*tp_as_number*/ nullptr,
    /*tp_as_sequence*/ nullptr,
    /*tp_as_mapping*/ nullptr,
    /*tp_hash*/ PyObject_HashNotImplemented,
    /*tp_call*/ nullptr,
    /*tp_str*/ (reprfunc)py_vfs_path_str,
    /*tp_getattro*/ nullptr,
    /*tp_setattro*/ nullptr,
    /*tp_as_buffer*/ nullptr,
    /*tp_flags*/ Py_TPFLAGS_DEFAULT,
    /*tp_doc*/ "A path in a local or WebDAV file system.",
    /*tp_traverse*/ nullptr,
    /*tp_clear*/ nullptr,
    /*tp_richcompare*/ nullptr,
    /*tp_weaklistoffset*/ 0,
    /*tp_iter*/ nullptr,
    /*tp_iternext*/ nullptr,
    /*tp_methods*/ BPyVfsPath_methods,
    /*tp_members*/ nullptr,
    /*tp_getset*/ BPyVfsPath_getsets,
    /*tp_base*/ nullptr,
    /*tp_dict*/ nullptr,
    /*tp_descr_get*/ nullptr,
    /*tp_descr_set*/ nullptr,
    /*tp_dictoffset*/ 0,
    /*tp_init*/ nullptr,
    /*tp_alloc*/ nullptr,
    /*tp_new*/ BPyVfsPath_new,
    /*tp_free*/ nullptr,
    /*tp_is_gc*/ nullptr,
    /*tp_bases*/ nullptr,
    /*tp_mro*/ nullptr,
    /*tp_cache*/ nullptr,
    /*tp_subclasses*/ nullptr,
    /*tp_weaklist*/ nullptr,
    /*tp_del*/ nullptr,
    /*tp_version_tag*/ 0,
    /*tp_finalize*/ nullptr,
    /*tp_vectorcall*/ nullptr,
};

/** \} */

/* -------------------------------------------------------------------- */
/** \name Module Definition
 * \{ */

PyDoc_STRVAR(
    /* Wrap. */
    py_vfs_path_func_doc,
    "path(p) -> VfsPath\n"
    "\n"
    "   Construct a VfsPath from an absolute native path, a `file://` URL, or an http(s) URL.\n"
    "   Raises ValueError for relative or invalid paths.");
static PyObject *py_vfs_path_func(PyObject *unused, PyObject *args)
{
  return BPyVfsPath_new_impl(&BPyVfsPath_Type, args, nullptr);
}

static PyMethodDef vfs_methods[] = {
    {"path", (PyCFunction)py_vfs_path_func, METH_VARARGS, py_vfs_path_func_doc},
    {nullptr, nullptr, 0, nullptr},
};

PyDoc_STRVAR(
    /* Wrap. */
    vfs_doc,
    "Python wrapper over Blender's virtual file system (VFS).\n"
    "\n"
    "Directory browsing and management for local and WebDAV paths.\n");
static PyModuleDef vfs_module_def = {
    /*m_base*/ PyModuleDef_HEAD_INIT,
    /*m_name*/ "vfs",
    /*m_doc*/ vfs_doc,
    /*m_size*/ 0,
    /*m_methods*/ vfs_methods,
    /*m_slots*/ nullptr,
    /*m_traverse*/ nullptr,
    /*m_clear*/ nullptr,
    /*m_free*/ nullptr,
};

PyObject *BPyInit_vfs()
{
  if (PyType_Ready(&BPyVfsStats_Type) < 0 || PyType_Ready(&BPyVfsPath_Type) < 0) {
    return nullptr;
  }

  PyObject *mod = PyModule_Create(&vfs_module_def);
  if (mod == nullptr) {
    return nullptr;
  }

  PyModule_AddType(mod, &BPyVfsStats_Type);
  PyModule_AddType(mod, &BPyVfsPath_Type);

  return mod;
}

/** \} */

}  // namespace blender
