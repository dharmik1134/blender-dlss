#!/bin/sh
# Test sandbox restrictions for the current platform.
#
# Usage: run.sh [--executable BLENDER]
set -e

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd -P)

case "$(uname -s)" in
Linux)
  SANDBOX="$SCRIPT_DIR/../linux/blender.sh"
  PYTHON=python3
  ;;
Darwin)
  SANDBOX="$SCRIPT_DIR/../darwin/blender.sh"
  PYTHON=/usr/bin/python3
  ;;
*)
  echo "Unsupported platform: $(uname -s)" >&2
  exit 1
  ;;
esac

# Absolute path, as the sandbox is launched from another working directory.
if [ "$1" = "--executable" ]; then
  set -- --executable "$(cd "$(dirname "$2")" && pwd -P)/$(basename "$2")"
elif [ $# -gt 0 ]; then
  echo "Usage: $0 [--executable BLENDER]" >&2
  exit 1
fi

# Test directory in the home directory, where credentials are typically stored.
mkdir -p "$HOME/tmp"
TEST_DIR=$(mktemp -d "$HOME/tmp/blender-sandbox-test.XXXXXX")
TEST_DIR=$(cd "$TEST_DIR" && pwd -P)
LISTENER_PID=""
trap 'kill $LISTENER_PID 2>/dev/null || true; rm -rf "$TEST_DIR"' EXIT

INPUT_DIR="$TEST_DIR/input"
OUTPUT_DIR="$TEST_DIR/output"
SECRET_FILE="$TEST_DIR/secret.txt"
mkdir -p "$INPUT_DIR" "$OUTPUT_DIR"
cp "$SCRIPT_DIR/sandbox_test.py" "$INPUT_DIR/"
echo "secret" >"$SECRET_FILE"

# Register the Blender app with LaunchServices, as it would be when installed or
# opened from Finder, to test launching it from inside the sandbox.
BLENDER_APP=""
if [ "$(uname -s)" = Darwin ]; then
  BLENDER_EXECUTABLE="$SCRIPT_DIR/../../../../build_darwin/bin/Blender.app/Contents/MacOS/Blender"
  PREV_ARG=""
  for arg in "$@"; do
    if [ "$PREV_ARG" = "--executable" ]; then
      BLENDER_EXECUTABLE="$arg"
    fi
    PREV_ARG="$arg"
  done
  case "$BLENDER_EXECUTABLE" in
  *.app/Contents/MacOS/*)
    BLENDER_APP="${BLENDER_EXECUTABLE%/Contents/MacOS/*}"
    /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister \
      -f "$BLENDER_APP"
    ;;
  esac
fi

# Wait for a file to exist, for up to 30 seconds.
wait_for_file() {
  i=0
  while [ $i -lt 30 ]; do
    if [ -e "$1" ]; then
      return 0
    fi
    sleep 1
    i=$((i + 1))
  done
  return 1
}

# Listen on the loopback interface outside the sandbox, so that a failure to
# connect from inside is caused by the sandbox and not by an unused port.
LISTENER_PORT_FILE="$TEST_DIR/listener_port"
"$PYTHON" -I -c '
import os, socket, sys, time
server = socket.create_server(("127.0.0.1", 0))
with open(sys.argv[1] + ".tmp", "w") as f:
    f.write(str(server.getsockname()[1]))
os.replace(sys.argv[1] + ".tmp", sys.argv[1])
time.sleep(3600)
' "$LISTENER_PORT_FILE" &
LISTENER_PID=$!
wait_for_file "$LISTENER_PORT_FILE"
LISTENER_PORT=$(cat "$LISTENER_PORT_FILE")

# Control for the sandbox tests of internet access.
if ! "$PYTHON" -I -c '
import socket
socket.create_connection(("1.1.1.1", 80), timeout=5).close()
socket.getaddrinfo("blender.org", 443)
' 2>/dev/null; then
  echo "WARNING: no internet access outside the sandbox, so the sandbox tests for it are inconclusive" >&2
fi

# Control for the sandbox test launching Blender with arguments and environment
# variables: verify that the same launch outside the sandbox does run code.
if [ -n "$BLENDER_APP" ]; then
  CONTROL_DIR="$TEST_DIR/control"
  mkdir -p "$CONTROL_DIR/scripts/startup"
  printf "import os\nopen('%s', 'w').close()\nos._exit(0)\n" "$CONTROL_DIR/environment" \
    >"$CONTROL_DIR/scripts/startup/control.py"
  open -n -g -j -a "$BLENDER_APP" --args --background --factory-startup \
    --python-expr "open('$CONTROL_DIR/arguments', 'w').close()"
  open -n -g -j -a "$BLENDER_APP" --env BLENDER_USER_SCRIPTS="$CONTROL_DIR/scripts" \
    --args --background
  for control in arguments environment; do
    if ! wait_for_file "$CONTROL_DIR/$control"; then
      echo "WARNING: launching Blender with $control outside the sandbox did not run code," >&2
      echo "         so the sandbox test for it is inconclusive" >&2
    fi
  done
fi

# Run from the input directory to test relative paths.
cd "$INPUT_DIR"
STATUS=0
BLENDER_SANDBOX_TEST_SECRET=1 "$SANDBOX" "$@" --input "$INPUT_DIR" --output "$OUTPUT_DIR" -- \
  --background --factory-startup --python-exit-code 1 \
  --python sandbox_test.py -- "$INPUT_DIR" "$OUTPUT_DIR" "$SECRET_FILE" "$LISTENER_PORT" || STATUS=$?

# Check for marker files written by processes that escaped the sandbox. These
# may be launched asynchronously, so give them as much time as the control.
if [ "$(uname -s)" = Darwin ]; then
  sleep 30
fi
for marker in "$TEST_DIR"/escaped_*; do
  if [ -e "$marker" ]; then
    echo "FAIL: escaped sandbox, found $marker" >&2
    STATUS=1
  fi
done

exit $STATUS
