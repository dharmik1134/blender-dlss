# iPad pointer, keyboard, and trackpad input

Blender keeps its normal event system and the user's **Preferences > Keymap**.
The iPad backend translates UIKit input into GHOST events; it does not choose
operators or install a separate shortcut map. Number-pad emulation, mouse-button
emulation, custom shortcuts, and repeat bindings remain Blender preferences.
The native secondary-window close button remains available without installing a
priority Command-W key binding over the user's Keymap. Shortcuts reserved by
iPadOS may be handled by the system before reaching Blender.

## Pointer appearance

The Metal canvas owns a `UIPointerInteraction`. The default pointer and text beam
use native UIKit styles. Resize, crosshair, hand, navigation, eyedropper, knife,
busy, and other tool pointers use Blender's existing SVG cursor artwork. The
backend advertises RGBA cursor support and copies each bitmap before Blender
frees it. Image dimensions and the click hot spot use the same display scale.

UIKit has no arbitrary RGBA cursor-and-hot-spot API. Custom artwork is therefore
displayed in a noninteractive Core Animation layer while the native pointer is
hidden over the canvas. Changes invalidate the pointer interaction immediately;
layer updates have no implicit animation. Native text fields and UIKit controls
retain their own pointer interaction. Leaving the canvas, window deactivation,
Pencil ownership, and mouse disconnection hide the custom layer.

This does not implement pointer lock or unlimited relative dragging. Public UIKit
absolute pointer input cannot warp the hardware cursor. Warp and relative-grab
requests report failure instead of moving only Blender's cached position. A future
relative-input implementation must request and observe an actual UIKit pointer
lock before using GameController raw mouse deltas. The current absolute path
preserves the user's system pointer speed and trackpad settings.

## Keyboard and navigation

Hardware keys use `UIKey.keyCode` HID usages. Printable Latin shortcut letters
follow the keyboard layout; key-up uses the mapping recorded when that physical
key was pressed. Number-row, keypad, navigation, and function keys remain distinct.
Left/right Shift, Control, Option, and Command are tracked separately. Each key
event includes a modifier snapshot so releasing one side cannot cancel the other
side's shortcut state when queued events reach Blender.

Repeated presses carry Blender's repeat flag. Control/Command combinations do
not inject printable text. UTF-8 characters are preserved. While native text
entry is active, UIKit owns composition, dead keys, selection, and text editing;
the committed text is copied before the field is cleared, including empty text.
Window deactivation and keyboard disconnection release held keys.

Indirect pointer touches map primary, secondary, middle, and buttons 4/5 into
Blender mouse events. Press and release are delivered separately, so right clicks,
repeated/double clicks, selection drags, and middle-button navigation use the normal
Keymap. On supported iPadOS versions, an ended touch's button mask identifies the
released buttons; the backend removes those buttons from its held state while
preserving the rest of a mouse chord. A late move after cancellation, window reset,
or Pencil takeover cannot start a new drag without a fresh press. Control, Shift,
Option, and Command modifiers remain available to the user's mouse bindings.

Mouse disconnection releases its buttons without cancelling
an unrelated keyboard chord or Pencil stroke. Trackpad continuous scrolling and
mouse-wheel notches remain separate event types. Continuous scrolling retains
fractional movement and the last delta on gesture completion. Indirect pinch and
rotation use scale/angle deltas and do not require on-screen touch locations.
Continuous trackpad translation uses the same content direction as direct
two-finger panning. Its GHOST direction flag prevents view orbit from reversing
that translation again; Shift-panning keeps the original translation deltas.
Nonfinite gesture samples are ignored. Event-type filtering keeps touchless
trackpad transforms out of the direct finger-pinch recognizer, and touches that
start on native text fields or controls are excluded from canvas gestures.
All of these events use the normal Keymap.

## Simulator checks

Configure the standalone tests as described in [README.md](README.md), then build:

```sh
cmake --build build_ghost_ios_test --target ghost_ios_pointer_test ghost_ios_input_probe
xcrun simctl install "$SIMULATOR_UDID" build_ghost_ios_test/ghost_ios_pointer_test.app
xcrun simctl launch --terminate-running-process "$SIMULATOR_UDID" org.blender.ghost-pointer-test
```

Read `Documents/pointer-test-result.json` from the test app's data container. A
launch command succeeding is insufficient: the result must contain `status: pass`.
The test checks the production adapter's image ownership, hot spot, display scale,
style/visibility changes, native-control interaction, and destruction.

For the full UIKit/GHOST/Blender event chain, install Blender and set `IOS_DATA` to
its current simulator data container, as shown in the README:

```sh
cp build_ghost_ios_test/libghost_ios_input_probe.dylib "$IOS_DATA/Documents/"
cp release/ios/input_smoke_test.py "$IOS_DATA/Documents/"
SIMCTL_CHILD_BLENDER_IOS_INPUT_PROBE="$IOS_DATA/Documents/libghost_ios_input_probe.dylib" \
SIMCTL_CHILD_BLENDER_IOS_INPUT_RESULT="$IOS_DATA/Documents/input-test-result.json" \
SIMCTL_CHILD_MTL_DEBUG_LAYER=1 \
  xcrun simctl launch --terminate-running-process --console-pty "$SIMULATOR_UDID" \
    org.blenderfoundation.blender --factory-startup --disable-autoexec \
    --python "$IOS_DATA/Documents/input_smoke_test.py"
```

Inspect `input-test-result.json`. The test consumes generated inputs, temporarily
registers a shortcut in `keyconfigs.user`, verifies that Blender executes it, and
removes that item without saving preferences. It also checks modifier chords,
layout/repeat handling, Unicode, all five mouse buttons, cancellation/disconnection,
scrolling, zero-touch pinch/rotation, native text ownership, and actual tool cursor
artwork. Mouse regressions include iPadOS release masks, consecutive right clicks,
right-button drag coordinates, independently releasing chorded buttons, modified
right clicks, stale moves after cancellation/reset, and gesture event routing.
Dedicated press and double-click bindings verify that each user operation runs
exactly once. Navigation checks pass both direct and trackpad gestures through the
real 3D View Keymap, compare resulting view rotations and Shift-pan locations in
all four directions, and restore the initial view. The result file records
progress by step and reports cleanup errors.
Restart Blender afterwards. The simulator-only probe is not shipped.

Physical iPad validation is still required for mouse/trackpad pairing and removal,
system pointer transitions, hardware repeat timing, keyboard layouts, IME input,
and gesture feel. A simulator probe verifies translation and application behavior;
it does not emulate Apple's hardware event delivery or establish input latency.

## Apple references

- [Pointer interactions](https://developer.apple.com/documentation/uikit/pointer-interactions)
- [Integrating pointer interactions into your iPad app](https://developer.apple.com/documentation/uikit/integrating-pointer-interactions-into-your-ipad-app)
- [Handling key presses made on a physical keyboard](https://developer.apple.com/documentation/uikit/handling-key-presses-made-on-a-physical-keyboard)
- [UIPanGestureRecognizer.allowedScrollTypesMask](https://developer.apple.com/documentation/uikit/uipangesturerecognizer/allowedscrolltypesmask)
- [UIPointerLockState](https://developer.apple.com/documentation/uikit/uipointerlockstate)
- [GCMouseInput](https://developer.apple.com/documentation/gamecontroller/gcmouseinput)
