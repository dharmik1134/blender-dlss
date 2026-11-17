# Blender for iPadOS

This branch builds an arm64 iPad application and an arm64 iOS Simulator application.
Use separate build and dependency directories for macOS, iOS devices, and the simulator.
An arm64 macOS library cannot be linked into either iOS target.

See [Pointer, keyboard, and trackpad input](input.md) for cursor styles, custom
Keymap behavior, input regression tests, and the current pointer-lock limitation.

## Dependencies

- Use Xcode 26 or newer selected with `xcode-select`, CMake, and Git LFS.
- The existing x265 dependency sources use legacy CMake policies. Their rebuild
  was validated with CMake 3.31; application builds were validated with CMake 4.4.
- The minimum deployment target is iOS 16. Newer Metal APIs have runtime availability checks.
- Rebuild x265 after changing its assembly deployment flags; prebuilt assembly
  objects must have the same minimum OS version as the rest of the target libraries.
- Native Mac dependencies must match the revision recorded by `lib/macos_arm64`.
  Code generators such as `makesdna`, `makesrna`, and `shader_tool` run on the Mac.
- Build target dependencies using the versions and patches in
  `build_files/build_environment`. After syncing `main`, check for new packages;
  the current dependency set includes external Draco, meshoptimizer, KTX, Jolt and
  OpenTimelineIO packages. Build these for both device and simulator SDKs. OTIO
  Python extensions use the target Python ABI and link as iOS dynamic libraries;
  the device packager moves them into signed frameworks with matching dSYMs.
- Fetch runtime data before configuring:

  ```sh
  git lfs pull --include='release/datafiles/**,release/ios/**,release/darwin/**,assets/**,scripts/startup/bl_app_templates_system/**' --exclude=''
  ```

## Configure and build

From the repository root, using your simulator dependency directory:

```sh
cmake -S . -B build_ipados_simulator -G Xcode \
  -DAPPLE_TARGET_DEVICE=ios-simulator \
  -DLIBDIR="$PWD/build_ios_simulator_deps/Release" \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO
cmake --build build_ipados_simulator --config Release --target blender --parallel 8
```

`APPLE_TARGET_DEVICE` selects the system and SDK before compiler detection.
For an iPad device build, use `ios`, a separate build directory, device dependencies,
and the appropriate Xcode signing settings.

`CROSSCOMPILE_HOST_LIBDIR` can point to a separate checkout of the matching Mac
dependencies. `CROSSCOMPILE_TOOLDIR` defaults to `host-tools` inside the application
build directory. This avoids sharing generated tools between unrelated builds.
Preserve the feature options used to build your dependency set when reconfiguring.
`LIBDIR` can also be an overlay of symlinks to complete target dependency packages;
both the overlay and its resolved package directories are included in SDK searches.

Package into a clean application bundle after changing the dependency layout or
updating from an older packaging configuration. Installation excludes development
objects and dSYMs; it does not migrate or purge an existing bundle.

### Repairing an existing Xcode build

If `ZERO_CHECK` reports `CMAKE_SYSTEM_NAME='Darwin'` for an iOS target, the build
directory may still contain a macOS system/compiler cache from an older configure.
Check `CMakeFiles/<cmake-version>/CMakeSystem.cmake`, not just `CMakeCache.txt`.
Back up the cache and regenerate with `cmake --fresh`, supplying the same feature,
dependency, deployment, and signing options. This recreates the generated system
files. Verify that `CMakeSystem.cmake` selects `iOS` before building again.

If Xcode cannot create `bin/Release/Blender.app`, check whether that path is a
dangling symlink left by an archive. Remove only the dangling link after backing
it up, then let Xcode recreate the app directory. Keep valid links and existing
app directories intact.

If Archive's `CMake PostBuild Rules` fails while packaging the meshopt bridge,
with a missing library path containing repeated `ArchiveIntermediates` directories,
regenerate the Xcode project with the updated CMake files. Xcode makes the bridge
build product a relative symlink during Archive; the installer now resolves that
link before copying the library into the app.

### Archive debug symbols

Device Release and MinSizeRel builds retain their optimization settings and
compile with debug information. Xcode writes dSYMs to its archive products
directory, rather than CMake's custom `bin` and `lib` directories. This lets
Archive collect both the application symbols and the runtime framework symbols.

Runtime dependencies also need debug information from their own builds. The
dependency build enables it for iOS and retains each target's LTO objects for
symbol generation. NumPy saves its dSYMs before cleaning Meson's object
directories. Rebuild existing dependencies whose Release objects
were compiled without debug information. To save symbols from an unstripped
dependency build while its object files are still available, run:

```sh
python3 build_files/cmake/platform/apple_generate_dsym.py /path/to/runtime-dependencies
```

Keep each `<library>.dSYM` beside its library in the dependency directory. The
framework packager finds symbols by UUID, renames the DWARF file for the packaged
framework, and places its dSYM in Xcode's symbol directory. It rejects empty
symbols, mismatched UUIDs, and incomplete symbol generation. Symbol bundles are
excluded from the application's resources and remain in the archive for export
and crash reports.

Validate the new archive's `dSYMs` directory against its application and framework
executables. Rebuilding does not recover matching symbols for an older IPA that
was compiled without debug information. See Apple's [debug-symbol build guidance](https://developer.apple.com/documentation/xcode/building-your-app-to-include-debugging-information)
and [locating a missing dSYM](https://developer.apple.com/documentation/xcode/locating-a-missing-debug-symbol-file).

## Apple Pencil and touch input

For continued rendering on iPadOS 26+, background GPU access, signing requirements,
and cancellation tests, see [Background rendering](background_tasks.md).

For native Files imports, persistent folder permissions, external project
directories, and filesystem tests, see [Files and folder permissions](filesystem.md).

Pencil contact sends a stylus press immediately, without waiting for a drag
gesture. Each coalesced UIKit sample carries its precise position, normalized
pressure, tilt, and relative sample time into Blender. Hardware without pressure
reporting uses constant pressure. Hover uses zero pressure and, on iOS 16.4 and
later, reports the available tilt.

While a Pencil stroke is active, finger navigation gestures pause. Resting fingers
must lift before beginning a new gesture after the stroke; lifting a finger does
not end the Pencil contact. Cancellation or loss of window focus releases the
stylus button and restores finger gestures. Two-finger pan and pinch can still
operate together when the Pencil is lifted.

UIKit can revise estimated sensor values after delivering a sample. The latest
active sample accepts these corrections. GHOST cannot rewrite paint events
already consumed by an editor, so older estimates are not replayed over committed
strokes. See Apple's documentation on [coalesced touches](https://developer.apple.com/documentation/uikit/getting-high-fidelity-input-with-coalesced-touches)
and [Pencil estimates](https://developer.apple.com/documentation/uikit/handling-input-from-apple-pencil).

## Metal regression test

The standalone test uses the production `GHOST_ContextIOS` with real `MTKView`
drawables. It covers two views, 120 successful submissions, resizing, temporary
drawable loss, missing callbacks, duplicate and reentrant frame rejection, and
release of the shared command queue when the last context is destroyed.
It does not require Blender's external dependency bundle.

```sh
cmake -S intern/ghost/test/ios -B build_ghost_ios_test -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphonesimulator \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build_ghost_ios_test --parallel 6
xcrun simctl list devices available
```

Choose a booted iPad simulator and assign its identifier to `SIMULATOR_UDID`:

```sh
xcrun simctl install "$SIMULATOR_UDID" build_ghost_ios_test/ghost_ios_metal_test.app
SIMCTL_CHILD_MTL_DEBUG_LAYER=1 \
  xcrun simctl launch --console-pty "$SIMULATOR_UDID" org.blender.ghost-metal-test
```

Success prints `GHOST_IOS_METAL_TEST_PASS` and writes `Documents/metal-test-result.txt`
in the test app's data container. A failed assertion prints
`GHOST_IOS_METAL_TEST_FAIL` and aborts. Stop the test app after collecting the result:

```sh
xcrun simctl terminate "$SIMULATOR_UDID" org.blender.ghost-metal-test
```

## Pencil regression tests

The standalone build above also provides `ghost_ios_pencil_test`. It exercises the
production input adapter with controlled UIKit samples: pressure and tilt,
coalesced ordering, finger/Pencil ownership, estimated values, cancellation, and
touch lifetime. These checks do not require a physical Pencil.

```sh
cmake --build build_ghost_ios_test --target ghost_ios_pencil_test
xcrun simctl install "$SIMULATOR_UDID" build_ghost_ios_test/ghost_ios_pencil_test.app
IOS_INPUT_DATA=$(xcrun simctl get_app_container "$SIMULATOR_UDID" org.blender.ghost-pencil-test data)
rm -f "$IOS_INPUT_DATA/Documents/pencil-test-result.json"
xcrun simctl launch --terminate-running-process "$SIMULATOR_UDID" org.blender.ghost-pencil-test
cat "$IOS_INPUT_DATA/Documents/pencil-test-result.json"
```

Wait for the new result file to appear before reading it; a successful launch
command alone does not establish that the test passed.

For an integration check in the running Blender simulator app, build the test
probe and copy it with the Python test into the app's Documents directory. First
install Blender as described below, then use its `IOS_DATA` path:

```sh
cmake --build build_ghost_ios_test --target ghost_ios_pencil_probe
cp build_ghost_ios_test/libghost_ios_pencil_probe.dylib "$IOS_DATA/Documents/"
cp release/ios/pencil_smoke_test.py "$IOS_DATA/Documents/"
rm -f "$IOS_DATA/Documents/blender-pencil-result.json"
SIMCTL_CHILD_BLENDER_IOS_PENCIL_PROBE="$IOS_DATA/Documents/libghost_ios_pencil_probe.dylib" \
SIMCTL_CHILD_BLENDER_IOS_PENCIL_RESULT="$IOS_DATA/Documents/blender-pencil-result.json" \
SIMCTL_CHILD_MTL_DEBUG_LAYER=1 \
  xcrun simctl launch --terminate-running-process --console-pty "$SIMULATOR_UDID" \
    org.blenderfoundation.blender --factory-startup --disable-autoexec \
    --python "$IOS_DATA/Documents/pencil_smoke_test.py"
```

Inspect `blender-pencil-result.json` for `status: pass`. The probe drives the
production GHOST window and checks the resulting Blender events, including
drawable coordinate scaling, pressure and tilt, balanced button events, and
pausing/restoring finger gestures. A modal test operator consumes these inputs so
they do not edit the startup scene. The probe is built only for the simulator and
is not part of the application. Restart Blender after this test.

## Application validation

The application smoke test checks the startup scene, Metal backend, native Python
modules, secondary window creation and closure, and switching between the Python
console and the 3D viewport. Choose a booted iPad simulator and set `SIMULATOR_UDID`,
then run from the repository root:

```sh
IOS_APP="$PWD/build_ipados_simulator/bin/Release/Blender.app"
xcrun simctl install "$SIMULATOR_UDID" "$IOS_APP"
IOS_DATA=$(xcrun simctl get_app_container "$SIMULATOR_UDID" org.blenderfoundation.blender data)
cp release/ios/smoke_test.py "$IOS_DATA/Documents/blender_ipados_smoke.py"
```

Stop any running Blender instance before starting the test. Keep the app in the
foreground until the result changes from `running` to `pass` or `fail`:

```sh
rm -f "$IOS_DATA/Documents/blender-ios-smoke-result.json"
SIMCTL_CHILD_MTL_DEBUG_LAYER=1 \
SIMCTL_CHILD_BLENDER_IOS_DEBUG_INPUT=1 \
SIMCTL_CHILD_BLENDER_IOS_DEBUG_RESIZE=1 \
SIMCTL_CHILD_BLENDER_IOS_SMOKE_RESULT="$IOS_DATA/Documents/blender-ios-smoke-result.json" \
  xcrun simctl launch --console-pty "$SIMULATOR_UDID" org.blenderfoundation.blender \
    --factory-startup --disable-autoexec --python "$IOS_DATA/Documents/blender_ipados_smoke.py"
```

The app stays open after the test. In another terminal, inspect
`$IOS_DATA/Documents/blender-ios-smoke-result.json` and capture the viewport with
`xcrun simctl io "$SIMULATOR_UDID" screenshot viewport.png`. A successful launch
command alone does not prove the app survived startup; check the result file and
runtime logs. Also check rotation/resizing and background/foreground transitions. Use
`BLENDER_IOS_DEBUG_INPUT=1` and `BLENDER_IOS_DEBUG_RESIZE=1` for lifecycle and size
diagnostics. With `simctl`, prefix these environment variables with `SIMCTL_CHILD_`.
Inspect the logs for Metal validation errors, Python import failures, and crashes.

Indirect drawing and compute dispatch use synchronized argument readback followed
by direct Metal commands on the simulator. This is slower than the native indirect
path used by physical iPads, so simulator frame rates are not a performance baseline.
The startup warning about a missing standalone Python executable is expected for
the embedded iOS runtime; spawning Python subprocesses is not supported.

Simulator tests do not establish device performance, Apple Pencil behavior, or
signing correctness; those checks require a physical iPad.
