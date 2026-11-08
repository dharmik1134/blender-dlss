#!/bin/sh
set -e

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd -P)

INPUT_DIR=""
OUTPUT_DIR="$HOME/tmp/blender-sandbox/output"
BLENDER_EXECUTABLE=""

while [ $# -gt 0 ]; do
  case "$1" in
  --input)
    INPUT_DIR="$2"
    shift 2
    ;;
  --output)
    OUTPUT_DIR="$2"
    shift 2
    ;;
  --executable)
    BLENDER_EXECUTABLE="$2"
    shift 2
    ;;
  --)
    shift
    break
    ;;
  *)
    echo "Usage: $0 [--input DIR] [--output DIR] [--executable BLENDER] [-- blender args]" >&2
    exit 1
    ;;
  esac
done

# Once the sandbox has run, the output directory may contain symbolic links
# planted from inside it, so only write there when it is new.
NEW_USER_DIR=""
if [ ! -e "$OUTPUT_DIR/user" ]; then
  NEW_USER_DIR=1
fi

mkdir -p "$OUTPUT_DIR/user" "$OUTPUT_DIR/tmp" "$OUTPUT_DIR/cache"
OUTPUT_DIR=$(cd "$OUTPUT_DIR" && pwd -P)

# Input directory defaults to the output directory.
if [ -z "$INPUT_DIR" ]; then
  INPUT_DIR="$OUTPUT_DIR"
fi
mkdir -p "$INPUT_DIR"
INPUT_DIR=$(cd "$INPUT_DIR" && pwd -P)

# Default blender build if not specified.
if [ -z "$BLENDER_EXECUTABLE" ]; then
  BLENDER_EXECUTABLE="$SCRIPT_DIR/../../../../build_linux/bin/blender"
fi

# Readable install directory containing the executable, which may be a symbolic
# link to the actual install.
BLENDER_EXECUTABLE=$(realpath "$BLENDER_EXECUTABLE")
BLENDER_DIR=$(dirname "$BLENDER_EXECUTABLE")

# Create bookmark for easy access to input/output dir.
BOOKMARKS="$OUTPUT_DIR/user/config/bookmarks.txt"
if [ -n "$NEW_USER_DIR" ]; then
  mkdir -p "$(dirname "$BOOKMARKS")"
  if [ "$INPUT_DIR" = "$OUTPUT_DIR" ]; then
    printf '[Bookmarks]\n%s/\n[Recent]\n' "$OUTPUT_DIR" >"$BOOKMARKS"
  else
    printf '[Bookmarks]\n%s/\n%s/\n[Recent]\n' "$INPUT_DIR" "$OUTPUT_DIR" >"$BOOKMARKS"
  fi
fi

# Build bwrap arguments in the positional parameters, after the Blender arguments.
# The Blender arguments are moved to the end again before running.
NUM_BLENDER_ARGS=$#

# System folders, read-only. Usually /bin, /lib etc. are symlinks into /usr.
for dir in /bin /sbin /lib /lib64 /lib32; do
  if [ -L "$dir" ]; then
    set -- "$@" --symlink "$(readlink "$dir")" "$dir"
  elif [ -d "$dir" ]; then
    set -- "$@" --ro-bind "$dir" "$dir"
  fi
done
set -- "$@" --ro-bind /usr /usr --ro-bind /etc /etc

# GPU access for OpenGL and Vulkan. /dev/dri is used by Mesa drivers, the other
# devices by the proprietary NVIDIA driver. Compute devices are not included.
set -- "$@" --ro-bind /sys /sys --dev-bind-try /dev/dri /dev/dri
for dev in /dev/nvidiactl /dev/nvidia-modeset /dev/nvidia[0-9]*; do
  if [ -e "$dev" ]; then
    set -- "$@" --dev-bind "$dev" "$dev"
  fi
done

# Wayland display. X11 is not supported, as it lets clients snoop on and inject
# input into other windows, which can be used to escape the sandbox. Wayland
# compositors can allow the same, wayland_security_context.py guards against it
# and provides the bwrap arguments for the display.
RUNTIME_DIR="/run/user/$(id -u)"
set -- "$@" --tmpfs /run --dir "$RUNTIME_DIR" --chmod 0700 "$RUNTIME_DIR" \
  --setenv XDG_RUNTIME_DIR "$RUNTIME_DIR"
WAYLAND_SOCKET_PATH=""
if [ -n "$WAYLAND_DISPLAY" ] && [ -n "$XDG_RUNTIME_DIR" ]; then
  case "$WAYLAND_DISPLAY" in
  /*) WAYLAND_SOCKET_PATH="$WAYLAND_DISPLAY" ;;
  *) WAYLAND_SOCKET_PATH="$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ;;
  esac
  set -- "$@" --args @WAYLAND_ARGS_FD@
fi

# Mounts are applied in order, so these come after the system folders to not be
# hidden when located inside them. A directory nested in another must come after
# it, and when input and output are the same directory it must be writable.
set -- "$@" --ro-bind "$BLENDER_DIR" "$BLENDER_DIR"
if [ "$INPUT_DIR" = "$OUTPUT_DIR" ]; then
  set -- "$@" --bind "$OUTPUT_DIR" "$OUTPUT_DIR"
else
  case "$INPUT_DIR/" in
  "$OUTPUT_DIR"/*) set -- "$@" --bind "$OUTPUT_DIR" "$OUTPUT_DIR" --ro-bind "$INPUT_DIR" "$INPUT_DIR" ;;
  *) set -- "$@" --ro-bind "$INPUT_DIR" "$INPUT_DIR" --bind "$OUTPUT_DIR" "$OUTPUT_DIR" ;;
  esac
fi

# Keep working directory if it is accessible, for relative paths in arguments.
case "$(pwd -P)/" in
"$INPUT_DIR"/* | "$OUTPUT_DIR"/*) WORK_DIR=$(pwd -P) ;;
*) WORK_DIR="$OUTPUT_DIR" ;;
esac

# Make the root read-only, after all mount points were created in it.
set -- "$@" --remount-ro /

# Move Blender arguments to the end, after the executable.
set -- "$@" "$BLENDER_EXECUTABLE"
while [ $NUM_BLENDER_ARGS -gt 0 ]; do
  set -- "$@" "$1"
  shift
  NUM_BLENDER_ARGS=$((NUM_BLENDER_ARGS - 1))
done

# Mounts are applied in order, so the bwrap arguments built above must come
# after /dev to not be hidden by it.
set -- bwrap \
  --unshare-all \
  --die-with-parent \
  --new-session \
  --clearenv \
  --setenv HOME "$HOME" \
  --setenv PATH "$PATH" \
  --setenv TMPDIR "$OUTPUT_DIR/tmp" \
  --setenv XDG_CACHE_HOME "$OUTPUT_DIR/cache" \
  --setenv BLENDER_USER_RESOURCES "$OUTPUT_DIR/user" \
  --proc /proc \
  --dev /dev \
  --tmpfs /tmp \
  --chdir "$WORK_DIR" \
  "$@"

exec "$@"
