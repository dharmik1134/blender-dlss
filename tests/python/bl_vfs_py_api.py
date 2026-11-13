# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# ./blender.bin --background --python tests/python/bl_vfs_py_api.py -- --verbose

__all__ = (
    "main",
)

import os
import shutil
import tempfile
import unittest

import bpy.vfs


class VfsTestCase(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.mkdtemp()
        self.root = bpy.vfs.path(self.tmpdir)

    def tearDown(self):
        shutil.rmtree(self.tmpdir, ignore_errors=True)


class TestVfsPathConstruction(VfsTestCase):
    def test_local_path_round_trip(self):
        p = self.root
        self.assertEqual(str(p), self.tmpdir)
        self.assertEqual(p.path, self.tmpdir)
        self.assertEqual(p.type, "local")
        self.assertIsInstance(p, bpy.vfs.VfsPath)
        self.assertIs(type(bpy.vfs.VfsPath(self.tmpdir)), type(p))

    def test_relative_path_rejected(self):
        with self.assertRaises(ValueError):
            bpy.vfs.path("relative/path")
        with self.assertRaises(ValueError):
            bpy.vfs.path("")

    def test_stat_exists_and_missing(self):
        self.assertTrue(self.root.stat().exists)
        self.assertFalse(self.root.join("missing").stat().exists)

    def test_parent(self):
        sub = self.root.join("sub")
        self.assertEqual(str(sub.parent), str(self.root))
        self.assertIsNone(bpy.vfs.path("/").parent)

    def test_join_invalid_components(self):
        for bad in ("", "..", "a/b"):
            with self.assertRaises(ValueError):
                self.root.join(bad)

    def test_isinstance(self):
        self.assertIsInstance(self.root.join("child"), bpy.vfs.VfsPath)


class TestVfsListDir(VfsTestCase):
    def test_empty_directory(self):
        self.assertEqual(self.root.list_dir(), [])

    def test_children(self):
        sub = self.root.join("sub")
        sub.create_folder()
        file_path = os.path.join(self.tmpdir, "file.txt")
        with open(file_path, "w") as f:
            f.write("hello")

        children = self.root.list_dir()
        self.assertEqual(sorted(str(c) for c in children), [file_path, str(sub)])

        by_str = {str(c): c for c in children}
        self.assertTrue(by_str[str(sub)].stat().is_folder)
        file_child = by_str[file_path]
        self.assertFalse(file_child.stat().is_folder)
        self.assertGreater(file_child.stat().size, 0)

    def test_list_dir_on_file_raises(self):
        file_path = os.path.join(self.tmpdir, "file.txt")
        with open(file_path, "w") as f:
            f.write("hello")
        with self.assertRaises(NotADirectoryError):
            self.root.join("file.txt").list_dir()

    def test_list_dir_on_missing_raises(self):
        # The local backend reports NotADirectory for both files and missing paths.
        with self.assertRaises(NotADirectoryError):
            self.root.join("missing").list_dir()


class TestVfsCreateFolder(VfsTestCase):
    def test_recursive(self):
        deep = self.root.join_relative("a/b/c")
        deep.create_folder(recursive=True)
        self.assertTrue(deep.stat().exists)
        # A non-recursive creation of the existing folder is an error.
        with self.assertRaises(FileExistsError):
            deep.create_folder()
        # Recursive creation of an existing folder is still `mkdir -p` and not an error.
        deep.create_folder(recursive=True)

    def test_non_recursive_missing_parent_raises(self):
        with self.assertRaises(OSError):
            self.root.join_relative("a/b/c").create_folder()


class TestVfsRename(VfsTestCase):
    def test_rename_in_place(self):
        a = self.root.join("sub")
        a.create_folder()
        result = a.rename(self.root.join("renamed"))
        self.assertIs(result, a)
        self.assertEqual(str(a), str(self.root.join("renamed")))
        self.assertFalse(self.root.join("sub").stat().exists)
        self.assertTrue(a.stat().exists)

    def test_rename_onto_existing_raises(self):
        self.root.join("a").create_folder()
        b = self.root.join("b")
        b.create_folder()
        with self.assertRaises(OSError):
            b.rename(self.root.join("a"))
        # The object is left unchanged on failure.
        self.assertEqual(str(b), str(self.root.join("b")))
        self.assertTrue(b.stat().exists)

    def test_rename_str_dest(self):
        a = self.root.join("sub")
        a.create_folder()
        a.rename(os.path.join(self.tmpdir, "renamed"))
        self.assertTrue(self.root.join("renamed").stat().exists)
        self.assertFalse(self.root.join("sub").stat().exists)


class TestVfsDelete(VfsTestCase):
    def test_delete_renamed_dir(self):
        a = self.root.join("sub")
        a.create_folder()
        a.rename(self.root.join("renamed"))
        a.delete()
        self.assertFalse(a.stat().exists)

    def test_chained_rename_delete(self):
        self.root.join("sub2").create_folder()
        self.root.join("sub2").rename(self.root.join("x")).delete()
        self.assertFalse(self.root.join("x").stat().exists)

    def test_delete_missing_raises(self):
        with self.assertRaises(OSError):
            self.root.join("missing").delete()

    def test_delete_nonempty_dir(self):
        full = self.root.join("full")
        full.create_folder()
        file_path = os.path.join(self.tmpdir, "full", "inner.txt")
        with open(file_path, "w") as f:
            f.write("content")

        with self.assertRaises(OSError):
            self.root.join("full").delete()
        self.assertTrue(self.root.join("full").stat().exists)

        self.root.join("full").delete(recursive=True)
        self.assertFalse(self.root.join("full").stat().exists)

    def test_delete_root_raises(self):
        with self.assertRaises(OSError):
            bpy.vfs.path("/").delete()


class TestVfsUnicode(VfsTestCase):
    def test_unicode_names(self):
        folder = self.root.join("über datei")
        folder.create_folder()
        file_path = os.path.join(self.tmpdir, "über datei", "ファイル.txt")
        with open(file_path, "w") as f:
            f.write("text")

        self.assertEqual([str(c) for c in self.root.list_dir()], [str(folder)])
        file_entry = folder.join("ファイル.txt")
        self.assertTrue(file_entry.stat().exists)
        self.assertGreater(file_entry.stat().size, 0)

        folder.rename(self.root.join("naamgeving"))
        self.assertTrue(folder.stat().exists)
        self.assertFalse(self.root.join("über datei").stat().exists)
        folder.delete(recursive=True)
        self.assertFalse(folder.stat().exists)

    def test_join_error_message_shows_unicode(self):
        with self.assertRaises(ValueError) as ctx:
            self.root.join("üñíçødé/sub")
        self.assertIn("üñíçødé/sub", str(ctx.exception))


def main():
    import sys
    sys.argv = [__file__] + (sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else [])
    unittest.main()


if __name__ == "__main__":
    main()
