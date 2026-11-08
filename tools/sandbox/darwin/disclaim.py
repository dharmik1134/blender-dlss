# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""
By default macOS treats the terminal as the responsible process for anything
launched from it. This runs the command as its own resposible process to avoid
inheriting those permissions.
"""

import ctypes
import os
import signal
import sys


def main() -> int:
    argv = sys.argv[1:]
    if not argv:
        sys.stderr.write("Usage: disclaim.py /path/to/executable [args...]\n")
        return 1

    # Use an undocumented API, also used by e.g. Chrome, Firefox and LLDB.
    # https://lldb.llvm.org/cpp_reference/PosixSpawnResponsible_8h_source.html
    #
    # Equivalent C code:
    #
    #   int responsibility_spawnattrs_setdisclaim(posix_spawnattr_t *attr, int disclaim);
    #
    #   posix_spawnattr_t attr;
    #   posix_spawnattr_init(&attr);
    #   responsibility_spawnattrs_setdisclaim(&attr, 1);
    #   posix_spawn(&pid, argv[0], NULL, &attr, argv, env);
    #   posix_spawnattr_destroy(&attr);
    libc = ctypes.CDLL(None, use_errno=True)

    attr = ctypes.c_void_p()
    if err := libc.posix_spawnattr_init(ctypes.byref(attr)):
        raise OSError(err, os.strerror(err))
    if err := libc.responsibility_spawnattrs_setdisclaim(ctypes.byref(attr), 1):
        raise OSError(err, os.strerror(err))

    c_argv = (ctypes.c_char_p * (len(argv) + 1))(*[os.fsencode(arg) for arg in argv], None)
    env = [os.fsencode(f"{key}={value}") for key, value in os.environ.items()
           if not key.startswith("__PYVENV_LAUNCHER__")]
    c_env = (ctypes.c_char_p * (len(env) + 1))(*env, None)

    pid = ctypes.c_int()
    err = libc.posix_spawn(ctypes.byref(pid), os.fsencode(argv[0]), None, ctypes.byref(attr), c_argv, c_env)
    libc.posix_spawnattr_destroy(ctypes.byref(attr))
    if err:
        raise OSError(err, os.strerror(err), argv[0])

    # Ctrl+C is sent to the whole process group, so the child receives it
    # already. Other signals sent only to this process are forwarded.
    signal.signal(signal.SIGINT, lambda signum, frame: None)
    for signum in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, lambda signum, frame: os.kill(pid.value, signum))

    _, status = os.waitpid(pid.value, 0)
    exit_code = os.waitstatus_to_exitcode(status)
    return exit_code if exit_code >= 0 else 128 - exit_code


if __name__ == "__main__":
    sys.exit(main())
