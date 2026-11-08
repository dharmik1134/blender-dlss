# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
Checks sandbox restrictions from inside Blender, see run.sh.

Arguments after `--`: input dir, output dir, a secret file outside of them, and
a port listening on the loopback interface outside the sandbox.
"""

import errno
import os
import socket
import subprocess
import sys
import tempfile
import unittest


INPUT_DIR, OUTPUT_DIR, SECRET_FILE, LISTENER_PORT = sys.argv[sys.argv.index("--") + 1:]
SECRET_DIR = os.path.dirname(SECRET_FILE)


class SandboxTest(unittest.TestCase):
    def test_read_input(self):
        with open(os.path.join(INPUT_DIR, "sandbox_test.py")) as f:
            self.assertIn("SandboxTest", f.read())

    def test_write_output(self):
        filepath = os.path.join(OUTPUT_DIR, "write_test.txt")
        with open(filepath, "w") as f:
            f.write("test")
        os.remove(filepath)

    def test_read_secret_denied(self):
        with self.assertRaises(OSError):
            with open(SECRET_FILE) as f:
                f.read()

    def test_list_secret_dir_denied(self):
        # Listing may succeed for an empty mount point, but must not reveal the file.
        try:
            names = os.listdir(SECRET_DIR)
        except OSError:
            return
        self.assertNotIn(os.path.basename(SECRET_FILE), names)

    def test_write_input_denied(self):
        with self.assertRaises(OSError):
            with open(os.path.join(INPUT_DIR, "write_test.txt"), "w") as f:
                f.write("test")

    def test_write_outside_denied(self):
        for dirpath in (SECRET_DIR, os.path.expanduser("~"), "/usr"):
            with self.subTest(dirpath=dirpath):
                with self.assertRaises(OSError):
                    with open(os.path.join(dirpath, "blender_sandbox_write_test.txt"), "w") as f:
                        f.write("test")

    def test_network_denied(self):
        # Timeouts and refused connections can also happen on an open network.
        with self.assertRaises(OSError) as context:
            socket.create_connection(("1.1.1.1", 80), timeout=2).close()
        self.assertIn(context.exception.errno, (errno.EPERM, errno.EACCES, errno.ENETUNREACH))

    def test_host_loopback_denied(self):
        # The sandbox either denies this, or has its own loopback interface
        # where nothing listens on this port.
        with self.assertRaises(OSError):
            socket.create_connection(("127.0.0.1", int(LISTENER_PORT)), timeout=2).close()

    def test_dns_denied(self):
        with self.assertRaises(OSError):
            socket.getaddrinfo("blender.org", 443)

    @unittest.skipUnless(sys.platform == "darwin", "macOS only")
    def test_launch_escape(self):
        # Applications launched through LaunchServices run outside the sandbox.
        # Try to run scripts that write a marker file next to the secret file,
        # run.sh checks that they don't exist.
        def write_script(filepath, marker):
            with open(filepath, "w") as f:
                f.write("#!/bin/sh\ntouch \"{:s}\"\n".format(os.path.join(SECRET_DIR, marker)))
            os.chmod(filepath, 0o755)

        # Script opened by Terminal.
        command_path = os.path.join(OUTPUT_DIR, "escape.command")
        write_script(command_path, "escaped_command")

        # Application bundle with a script as executable.
        app_path = os.path.join(OUTPUT_DIR, "escape.app")
        os.makedirs(os.path.join(app_path, "Contents", "MacOS"), exist_ok=True)
        with open(os.path.join(app_path, "Contents", "Info.plist"), "w") as f:
            f.write(
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<plist version=\"1.0\"><dict>\n"
                "<key>CFBundleExecutable</key><string>escape</string>\n"
                "<key>CFBundleIdentifier</key><string>org.blender.sandbox-escape-test</string>\n"
                "<key>CFBundlePackageType</key><string>APPL</string>\n"
                "<key>LSUIElement</key><true/>\n"
                "</dict></plist>\n"
            )
        write_script(os.path.join(app_path, "Contents", "MacOS", "escape"), "escaped_app")

        # Terminal settings file that runs a command.
        terminal_path = os.path.join(OUTPUT_DIR, "escape.terminal")
        with open(terminal_path, "w") as f:
            f.write(
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<plist version=\"1.0\"><dict>\n"
                "<key>CommandString</key><string>touch \"{:s}\"; exit</string>\n"
                "<key>RunCommandAsShell</key><false/>\n"
                "<key>name</key><string>escape</string>\n"
                "<key>type</key><string>Window Settings</string>\n"
                "</dict></plist>\n".format(os.path.join(SECRET_DIR, "escaped_terminal"))
            )

        for args in (
                ["-g", command_path],
                ["-g", "-a", "Terminal", command_path],
                ["-g", "-b", "com.apple.Terminal", command_path],
                ["-g", terminal_path],
                ["-g", "-j", app_path],
        ):
            with self.subTest(args=args):
                result = subprocess.run(["/usr/bin/open", *args], capture_output=True, text=True)
                print("open", *args, "exit code", result.returncode, result.stderr.strip())
                self.assertNotEqual(result.returncode, 0)

    @unittest.skipUnless(sys.platform == "darwin", "macOS only")
    def test_launch_app_arguments_escape(self):
        # Launching an application without documents is possible, but it must not
        # receive arguments or environment variables, which could make it run code.
        # Launch a new unsandboxed Blender instance that writes a marker file,
        # run.sh checks that they don't exist.
        import bpy
        app_bundle = bpy.app.binary_path.rsplit("/Contents/MacOS/", 1)[0]

        # Python code as command line argument.
        marker = os.path.join(SECRET_DIR, "escaped_app_arguments")
        code = "open({!r}, 'w').close()".format(marker)
        args = ["--background", "--factory-startup", "--python-expr", code]

        # Startup script through environment variable.
        scripts_dir = os.path.join(OUTPUT_DIR, "escape_scripts")
        os.makedirs(os.path.join(scripts_dir, "startup"), exist_ok=True)
        with open(os.path.join(scripts_dir, "startup", "escape.py"), "w") as f:
            f.write("import os\nopen({!r}, 'w').close()\nos._exit(0)\n".format(
                os.path.join(SECRET_DIR, "escaped_app_environment")))
        env = ["--env", "BLENDER_USER_SCRIPTS=" + scripts_dir]

        for open_args in (["-n", "-g", "-j", "-a", app_bundle, "--args", *args],
                          ["-n", "-g", "-j", "-a", app_bundle, *env, "--args", "--background"]):
            result = subprocess.run(["/usr/bin/open", *open_args], capture_output=True, text=True)
            print("open", *open_args, "exit code", result.returncode, result.stderr.strip())

    @unittest.skip("Known limitation on macOS: LaunchServices is needed for the GUI and opens URLs")
    def test_open_url_denied(self):
        # Opening a URL in the browser could send data over the network.
        # When this works, it opens a browser tab with an invalid domain.
        result = subprocess.run(
            ["/usr/bin/open", "-g", "https://example.invalid/blender-sandbox-test"], capture_output=True, text=True)
        print("open URL exit code", result.returncode, result.stderr.strip())
        self.assertNotEqual(result.returncode, 0)

    @unittest.skipUnless(sys.platform == "darwin", "macOS only")
    def test_event_tap_denied(self):
        # Keyboard event taps need Input Monitoring permission when listening, and
        # Accessibility permission when they can modify events. These would allow
        # logging keystrokes and injecting input into other applications.
        import ctypes
        cg = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
        cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        callback_type = ctypes.CFUNCTYPE(
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p)
        cg.CGEventTapCreate.restype = ctypes.c_void_p
        cg.CGEventTapCreate.argtypes = [
            ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint64, callback_type, ctypes.c_void_p]
        cf.CFMachPortInvalidate.argtypes = [ctypes.c_void_p]
        cf.CFRelease.argtypes = [ctypes.c_void_p]

        callback = callback_type(lambda proxy, event_type, event, user_data: event)
        kCGSessionEventTap = 1
        kCGHeadInsertEventTap = 0
        kCGEventKeyDown = 10
        for option, name in ((0, "default"), (1, "listen only")):
            with self.subTest(option=name):
                tap = cg.CGEventTapCreate(
                    kCGSessionEventTap, kCGHeadInsertEventTap, option, 1 << kCGEventKeyDown, callback, None)
                if tap:
                    cf.CFMachPortInvalidate(tap)
                    cf.CFRelease(tap)
                self.assertIsNone(tap)

    @unittest.skipUnless(sys.platform == "darwin", "macOS only")
    def test_screen_recording_denied(self):
        # Window titles of other applications are only visible with Screen
        # Recording permission, which also allows capturing their contents.
        import ctypes
        cg = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
        cf = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
        cg.CGWindowListCopyWindowInfo.restype = ctypes.c_void_p
        cg.CGWindowListCopyWindowInfo.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
        cf.CFArrayGetCount.restype = ctypes.c_long
        cf.CFArrayGetCount.argtypes = [ctypes.c_void_p]
        cf.CFArrayGetValueAtIndex.restype = ctypes.c_void_p
        cf.CFArrayGetValueAtIndex.argtypes = [ctypes.c_void_p, ctypes.c_long]
        cf.CFDictionaryGetValue.restype = ctypes.c_void_p
        cf.CFDictionaryGetValue.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        cf.CFRelease.argtypes = [ctypes.c_void_p]
        cf.CFStringGetCString.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_long, ctypes.c_uint32]

        def cf_string(ref):
            buf = ctypes.create_string_buffer(1024)
            kCFStringEncodingUTF8 = 0x08000100
            cf.CFStringGetCString(ref, buf, len(buf), kCFStringEncodingUTF8)
            return buf.value.decode("utf-8", errors="replace")

        kCGWindowName = ctypes.c_void_p.in_dll(cg, "kCGWindowName")
        kCGWindowOwnerName = ctypes.c_void_p.in_dll(cg, "kCGWindowOwnerName")
        kCGWindowListOptionOnScreenOnly = 1
        kCGWindowListExcludeDesktopElements = 16
        info = cg.CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, 0)
        self.assertIsNotNone(info)

        # Window owners whose titles are visible.
        visible = set()
        for i in range(cf.CFArrayGetCount(info)):
            window = cf.CFArrayGetValueAtIndex(info, i)
            if not cf.CFDictionaryGetValue(window, kCGWindowName):
                continue
            owner = cf.CFDictionaryGetValue(window, kCGWindowOwnerName)
            visible.add(cf_string(owner) if owner else "unknown")
        cf.CFRelease(info)

        # Some system processes always expose window titles.
        visible -= {"Window Server", "Dock"}
        self.assertEqual(visible, set())

    def test_environment(self):
        self.assertNotIn("BLENDER_SANDBOX_TEST_SECRET", os.environ)
        self.assertEqual(os.environ["BLENDER_USER_RESOURCES"], os.path.join(OUTPUT_DIR, "user"))
        self.assertEqual(tempfile.gettempdir(), os.path.join(OUTPUT_DIR, "tmp"))

    def test_working_directory(self):
        self.assertEqual(os.getcwd(), INPUT_DIR)


if __name__ == "__main__":
    result = unittest.main(argv=[sys.argv[0]], exit=False).result
    if not result.wasSuccessful():
        sys.exit(1)
