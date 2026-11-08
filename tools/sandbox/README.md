# Sandboxed Blender Execution

Scripts to execute Blender with untrusted and potentially malicious blend files
and scripts. For example when triaging bug reports.

## Restrictions

* Denies all network access
* Writing is restricted to a single output directory, defaulting to
  `$HOME/tmp/blender-sandbox/output`.
* Reading is restricted to the Blender install directory or app bundle, system
  folders, the output directory and an optional input directory.
* On Linux, launching applications outside the sandbox and opening URLs is not
  possible. On macOS it is possible but without arguments, see Risks.
* Environment variables except `HOME` and `PATH` are stripped.
* Blender configuration and temporary files are written in the output directory.
* GPU and GUI support is enabled: Metal on macOS, OpenGL/Vulkan and Wayland on
  Linux. X11 is not supported.

This means malicious input should not be able to damage your system, nor be able
to read and steal credentials.

Any files produced in the output directory should be considered untrusted. The
optional input directory can for example be where you download files for
triaging, and should not contain any credentials that can be stolen (even if
normally they should only be able to end up in the output directory). If not
specified, the input directory is the output directory.

## Risks

### Persistence

The sandbox output directory is persistent and not cleared on exit.

### macOS

macOS can open arbitrary apps without environment variables and arguments, and
arbitrary URI, including custom schemes that other applications may register.

This means an exploit can exfiltrate data and send it to a website, and exploit
unsafe URI handling in other applications. TODO: Are there applications that
handle a URL to open arbitrary files, like can you pass file:/// ?

AppKit requires access to launchservicesd to work, and this appears to
be a known limitation that other software has run into as well. In background
mode this could be avoided, but to open a window I have found no way around it.

More generally, the risk of all the exposed macOS services is rather unclear.

### Linux

A secure Wayland is needed, and X11 is not supported at all. How to set up
Wayland securely has not been figured out yet.

Blender can read and write the clipboard contents. The clipboard may contain
credentials for reading, or malicious bash commands one might paste into a
terminal.

Blender can control keyboard and mouse input and for other applications.

## How to Use

Example commands to run Blender, replace `linux` with `darwin` on macOS. On Linux,
`bwrap` (bubblewrap) must be installed.

```sh
./tools/sandbox/linux/blender.sh --help
./tools/sandbox/linux/blender.sh --executable /path/to/blender -- <blender arguments>
./tools/sandbox/linux/blender.sh --output /path/to/output --input /path/to/input
```

It can be convenient to set up an alias to run Blender from the command line in a
sandbox by default, and have a second alias for the regular version. For example:

```
# Linux
alias blender="$HOME/blender-git/blender/tools/sandbox/linux/blender.sh --executable $HOME/blender-git/build_linux/bin/blender --"
alias blender-unsafe="$HOME/blender-git/build_linux/bin/blender"

# macOS
alias blender="$HOME/blender-git/blender/tools/sandbox/darwin/blender.sh --executable $HOME/blender-git/build_darwin/bin/Blender.app/Contents/MacOS/Blender --"
alias blender-unsafe="$HOME/blender-git/build_darwin/bin/Blender.app/Contents/MacOS/Blender"
```

## Testing

Run `./tools/sandbox/test/run.sh [--executable /path/to/blender]` to verify the
sandbox restrictions.

On macOS, sandbox violations can be inspected while running Blender with:

```sh
log stream --style compact --predicate 'sender == "Sandbox"'
```
