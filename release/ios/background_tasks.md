# Continued processing on iPadOS

Interactive rendering, object/texture/light-probe baking, geometry-node baking and simulation,
point-cache, fluid, ocean and dynamic-paint jobs integrate with
`BGContinuedProcessingTask` on iPadOS 26 and later. Start the operation while Blender
is active. On a supported, correctly provisioned device, the accepted system task
can keep its worker running when the scene enters the background. The
system displays progress and provides a cancellation control.

The implementation follows Apple's [Performing long-running tasks on iOS and
iPadOS](https://developer.apple.com/documentation/backgroundtasks/performing-long-running-tasks-on-ios-and-ipados).
This is a continuation of user-started work, not a recurring background job.
Synchronous Python operations, arbitrary scripts, and reopening an app after termination do
not start continued-processing tasks through this integration. Each interactive worker owns
an independent task token. Blender retains its existing concurrency and exclusion rules.
Cancelling one system task must not cancel other workers or grant GPU access to the viewport.

## Resource requests and cancellation

Blender requests GPU resources even when Cycles uses CPU rendering: compositing,
denoising, and result transfer can use Metal elsewhere in the pipeline. Check
`BGTaskScheduler.supportedResources` before requesting the GPU. A request uses the
immediate-only `Fail` strategy; it must not enqueue work against a scene that may
have changed or been freed. Each request registers its concrete UUID identifier
once. Only the permitted identifier in Info.plist is a wildcard.

The render begins in the foreground while the scheduler responds. Only the launch
handler grants continued execution. A refused, unsupported, or still-pending
request leaves foreground rendering available; moving to the background before
acceptance cancels the render. iPadOS 16–25 retains foreground rendering.

Render callbacks update `NSProgress`, including stepped animation progress.
Sequencer callbacks already contain overall progress. Progress reaches 100% only
after the render worker has returned from the render pipeline. System expiry or
user cancellation requests cooperative cancellation, prevents subsequent Metal
submissions, and lets the worker clean up before completing the task. Work already
submitted to the GPU must drain; cancellation is not GPU preemption. Completion
runs independently of Blender's paused window-manager timer. Returning to the
foreground cannot revive a cancelled render; start a new render instead.

The submission call runs on a serial queue. Xcode 27 builds use the asynchronous
iPadOS 27 submission API when available, retaining the synchronous submission API
on iPadOS 26. Late scheduler callbacks cannot attach to a later render.

For diagnostics, Blender's Python console can inspect:

```python
from _bpy import _ios
_ios.background_status()
```

This internal API reports device support, foreground state, grant state, progress,
and the scheduler's failure reason. The simulator cannot validate real background
execution or background GPU authorization.

## Signing & Capabilities

The generated Blender target uses `release/ios/entitlements.plist`. CMake supplies
the bundle identifier to `BGTaskSchedulerPermittedIdentifiers`, so a custom signing
identifier does not leave a hard-coded task prefix behind.

| Capability | Configuration |
| --- | --- |
| Background Modes → Background processing | `UIBackgroundModes` contains `processing` |
| Background GPU Access | `com.apple.developer.background-tasks.continued-processing.gpu = true` |
| Extended Virtual Addressing | `com.apple.developer.kernel.extended-virtual-addressing = true` |
| Increased Memory Limit | Existing `com.apple.developer.kernel.increased-memory-limit = true` retained |

Apple requires the [Background GPU Access entitlement](https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.developer.background-tasks.continued-processing.gpu)
and a compatible device. The entitlement alone does not grant execution.
[Extended Virtual Addressing](https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.developer.kernel.extended-virtual-addressing)
helps address large memory-mapped assets; it does not increase physical RAM or
remove the system's memory limits.

After changing capabilities, sign in to the appropriate Apple developer account
in Xcode Settings → Accounts. Select the existing development team and bundle
identifier for the Blender target, then let automatic signing regenerate the
development profile. The new entitlements must appear in both the signed app and
its provisioning profile. If Xcode reports that the profile lacks either new
capability, regenerate the profile rather than editing the signed profile or
removing the requested entitlement to conceal the error.

From an already configured device build:

```sh
cmake -S . -B build_ios_xcode
cmake --build build_ios_xcode --config Release --target blender --parallel 6 -- -allowProvisioningUpdates
codesign --verify --deep --strict build_ios_xcode/bin/Release/Blender.app
codesign -d --entitlements :- build_ios_xcode/bin/Release/Blender.app
```

An unsigned compile can validate device code with `CODE_SIGNING_ALLOWED=NO`, but
cannot produce an installable or authorized background GPU build.

## Regression checks

The standalone iOS test build documented in README also provides
`ghost_ios_background_test`. It drives the production service with controlled
callbacks on the public scheduler interface. It covers default/GPU requests,
foreground fallback, expiry, monotonic progress, worker completion, stale callbacks,
independent concurrent jobs and GPU ownership, and destruction. It writes
`Documents/background-test-result.json`. These checks do not establish device
support or successful provisioning.

`release/ios/background_smoke_test.py` exercises real Blender interactive workers.
Copy it to an installed simulator app's Documents directory. Set `IOS_DATA` to the
app data container returned by `simctl get_app_container` and `SIMULATOR_UDID` to
the booted iPad simulator, then launch:

```sh
SIMCTL_CHILD_BLENDER_IOS_BACKGROUND_RESULT="$IOS_DATA/Documents/background-render-result.json" \
  xcrun simctl launch --terminate-running-process --console-pty "$SIMULATOR_UDID" \
    org.blenderfoundation.blender --factory-startup --disable-autoexec \
    --python "$IOS_DATA/Documents/background_smoke_test.py"
```

The default test renders a PNG and a stepped animation. In a second run, set
`SIMCTL_CHILD_BLENDER_IOS_BACKGROUND_MODE=cancel` and use a fresh result filename.
When its phase becomes `waiting_for_background`, launch Settings to move Blender
to the background, then return to Blender. On a simulator without a GPU grant,
the test expects cancellation and then verifies a fresh foreground render succeeds.
Use clean output directories so old PNGs cannot mask a missing render.

Finally, verify on a compatible physical iPad with the refreshed profile: observe
`gpu_granted = true`, start a sufficiently long image/animation render, switch apps,
and verify progress and saved output. Test the system's Cancel control separately,
then start another foreground render. Test CPU-selected rendering with GPU
compositing as well as Cycles Metal/MetalRT. Keep a device log for GPU errors and
memory termination; passing simulator tests is insufficient for these paths.

## Memory and cache boundaries

Cycles measures `os_proc_available_memory()` together with Metal's process allocation
and recommended working set at allocation boundaries. iPad path-state capacity can
shrink to 65,536 states and never grows beyond the 4,194,304-state baseline. Budget
measurement and allocation are serialized across render queues. UIKit memory warnings
invalidate the cached capacity at the next allocation boundary; active GPU buffers are
not reclaimed from the notification callback.

Project configuration and asset catalogs coordinate reads and atomic sibling writes.
Node bakes validate all output folders before clearing old frames, then coordinate
metadata and blob output per frame. Point caches and fluid frames coordinate their
read/write lifetimes; ocean and dynamic-paint image output uses coordinated image writes.
The existing per-job cancellation points remain cooperative.

`adaptation_smoke_test.py` checks actual Open/Save panel actions, default Documents,
folder-picker cancellation, Jolt runtime ABI, KTX encoding/decoding, OTIO round trips,
VSE, GSplat import, and a small interactive disk simulation bake. It requires the
simulator document probe and writes a JSON report. These tests complement, rather
than replace, physical iPad background-resource, File Provider, Pencil and memory-pressure
validation.

`cache_smoke_test.py` additionally creates, edits and reopens a project, then runs
small interactive cloth, ocean, dynamic-paint and fluid disk bakes. It verifies
written cache files, background task completion, frame restoration and rejection
of an unauthorized dynamic-paint output folder. Set `BLENDER_IOS_CACHE_RESULT` to
a fresh JSON result path and launch it in the same way as the other full-app tests.
