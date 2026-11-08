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

mkdir -p "$OUTPUT_DIR/user" "$OUTPUT_DIR/tmp"
OUTPUT_DIR=$(cd "$OUTPUT_DIR" && pwd -P)

# Input directory defaults to the output directory.
if [ -z "$INPUT_DIR" ]; then
  INPUT_DIR="$OUTPUT_DIR"
fi
mkdir -p "$INPUT_DIR"
INPUT_DIR=$(cd "$INPUT_DIR" && pwd -P)

# Default blender build if not specified.
if [ -z "$BLENDER_EXECUTABLE" ]; then
  BLENDER_EXECUTABLE="$SCRIPT_DIR/../../../../build_darwin/bin/Blender.app/Contents/MacOS/Blender"
fi
BLENDER_EXECUTABLE="$(cd "$(dirname "$BLENDER_EXECUTABLE")" && pwd -P)/$(basename "$BLENDER_EXECUTABLE")"

# Readable app bundle containing the executable, or its directory if not in a bundle.
case "$BLENDER_EXECUTABLE" in
*.app/Contents/MacOS/*) BLENDER_APP="${BLENDER_EXECUTABLE%/Contents/MacOS/*}" ;;
*) BLENDER_APP=$(dirname "$BLENDER_EXECUTABLE") ;;
esac

# Create bookmark for easy access to input/output dir.
BOOKMARKS="$OUTPUT_DIR/user/config/bookmarks.txt"
if [ ! -e "$BOOKMARKS" ]; then
  mkdir -p "$(dirname "$BOOKMARKS")"
  if [ "$INPUT_DIR" = "$OUTPUT_DIR" ]; then
    printf '[Bookmarks]\n%s/\n[Recent]\n' "$OUTPUT_DIR" >"$BOOKMARKS"
  else
    printf '[Bookmarks]\n%s/\n%s/\n[Recent]\n' "$INPUT_DIR" "$OUTPUT_DIR" >"$BOOKMARKS"
  fi
fi

env -i \
  HOME="$HOME" \
  PATH="$PATH" \
  TMPDIR="$OUTPUT_DIR/tmp" \
  BLENDER_USER_RESOURCES="$OUTPUT_DIR/user" \
  /usr/bin/python3 -I "$SCRIPT_DIR/disclaim.py" \
  /usr/bin/sandbox-exec -f "$SCRIPT_DIR/blender.sb" \
  -D BLENDER_APP="$BLENDER_APP" \
  -D BLENDER_SANDBOX_INPUT_DIR="$INPUT_DIR" \
  -D BLENDER_SANDBOX_OUTPUT_DIR="$OUTPUT_DIR" \
  "$BLENDER_EXECUTABLE" "$@"
