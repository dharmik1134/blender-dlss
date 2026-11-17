# Files and folder permissions on iPadOS

Open Blender's file browser and use **iPad Files > Authorize Folder** to choose a
folder in the native Files picker. The folder appears under **iPad Files** and
**System**. Click it to browse its contents and subdirectories using Blender's
normal file browser. A folder choice preserves the current Save As filename.

The iCloud root `/private/var/mobile/Library/Mobile Documents/com~apple~CloudDocs/`
(also exposed without `/private`) is named **iCloud Drive** in the sidebar.
Subfolders keep their own names, and custom Favorites names are preserved. This
display name does not change the stored URL or confer permission by itself.

**Import File** always creates a durable copy in `Documents/Imports/<unique directory>`.
This applies to native file selection, Files opening a `.blend`, and third-party sharing,
even when the source's parent folder is already authorized. It never changes the source
or stores an individual-file permission. Textures and linked files are not copied automatically.
To edit a complete project in place, authorize its folder and browse to the original file
inside Blender. Selecting a file in the native picker preserves Blender's pending operator
options; confirm the operation in Blender after the copy finishes.

The Open panel offers Import File and Authorize Folder. Save/Save As offers only a destination
folder picker and the authorized locations; choosing a folder preserves the filename. The
ordinary Save action updates the current local copy or the original in an authorized folder.
The old single-file open action and OPEN API mode are removed. Only directory grants are persisted.
This integration assumes a fresh installation; there is no legacy permission migration.

**Export a Copy** exports the file currently named in the browser. The source
must already exist in Blender's sandbox. Unsaved changes must be saved before exporting. Export is a separate action in the standalone
file browser, not a Save/Save As panel action. Exporting keeps the local source and does not claim permission
to reopen the exported URL. Authorize its folder
if subsequent access is needed.

## Permission lifetime

- Original folder URLs from the picker are retained. Import URLs are scoped only while copying. Rebuilding
  an `NSURL` from a stored path does not create a permission.
- Minimal bookmark data is saved atomically in the app's private
  `Library/Application Support/Blender/FileAccess.plist`, with a versioned schema.
  The store is excluded from device backups; capabilities belong to this app
  installation. A damaged store is backed up before reselection replaces it.
- Bookmarks resolve at startup, with no authorization dialogs. Stale bookmarks
  are renewed. Unavailable or denied bookmarks remain listed so the user can
  reconnect the provider, restore permission in Settings, or select the item
  again. **Refresh Permissions** retries resolution.
- Each successful scope start is balanced on the same URL. Grants stay alive for
  the session to support Blender's delayed image, library, and cache reads.
  Up to 64 grants are retained; an unused grant must be forgotten before adding
  another once the limit is reached.
- **Forget Permission** removes that bookmark without deleting any user file.
  An independent grant to a containing folder can still provide access. An
  operation already in progress retains its grant until its accessor finishes.
- Path comparisons resolve existing ancestors and symlinks, including for files
  that do not exist yet. Prefix collisions and symlink escapes do not inherit a
  folder grant. Blender reports paths too long for its file browser instead of
  silently truncating them.

Blender's ordinary Favorites bookmarks are path shortcuts, not iPadOS permission
grants. Use Authorize Folder before adding an external directory as a Favorite
or an asset-library path.

## File coordination and saving

The iOS backend uses `NSFileCoordinator` for directory enumeration, browsing
datablocks inside blend libraries, and main blend-file reads and writes. Header
and data reads finish before window replacement and load callbacks; callbacks
may initiate their own saves without nesting a write inside a coordinated read.
Writes coordinate both the target file and its containing directory.

Blend saves create temporary siblings and can rotate `.blend1` backups. A file
grant alone therefore does not enable Save to that location. Authorize the
destination folder, or save inside Documents and export a copy. Permission and
provider failures are reported instead of falling through to an uncoordinated
read or write.

External grants register `NSFilePresenter` instances on serial background
operation queues. Moves update their URLs and bookmarks; external changes are
shown in the iPad Files panel. Blender does not automatically overwrite unsaved
work or resolve another app's version conflicts. Presenters are removed on
background/disconnect and restored on foreground, as required by iPadOS.

This is the initial document-access integration. Third-party add-ons and all
individual image/video/cache/import/export readers do not yet route their I/O
through this coordinator. Folder grants provide sandbox access to those paths,
but concurrent provider edits, eviction, and conflict handling in those readers
need further adaptation. Importing a local copy remains available for standalone
resources. Physical iPad testing is required for iCloud download failures,
third-party providers, removable drives, and Settings revocation.

## Apple references

- [Providing access to directories](https://developer.apple.com/documentation/uikit/providing-access-to-directories):
  folder grants cover descendants; iOS bookmark creation uses `minimalBookmark`.
- [UIDocumentPickerViewController](https://developer.apple.com/documentation/uikit/uidocumentpickerviewcontroller):
  modern open/import and export/copy initializers, returned URL ownership, and
  external-document requirements.
- [NSFileCoordinator](https://developer.apple.com/documentation/foundation/nsfilecoordinator):
  per-operation coordination and iOS background rules for file presenters.
- [Coordinated writing](https://developer.apple.com/documentation/foundation/nsfilecoordinator/coordinate(writingitemat:options:error:byaccessor:)):
  coordinating a directory does not serialize writes to its individual files.
- [Replacement writes](https://developer.apple.com/documentation/foundation/nsfilecoordinator/writingoptions/forreplacing):
  replacement semantics for atomic saves.

The installed iOS SDK's `NSURL.h` was also checked: `WithSecurityScope` creation
and resolution flags are unavailable on iOS; they are not used. Resolution uses
`WithoutImplicitStartAccessing` (available before this port's iOS 16 minimum),
followed by an explicit, balanced scope start.

## Regression tests

Build `ghost_ios_document_test` from `intern/ghost/test/ios` using the simulator
configuration described in the main iOS README. It exercises production bookmark
storage, path boundaries, Foundation coordination, scope balancing, and UIKit
presentation. Supply a host fixture outside the simulator app container with
`Project/模型 test.txt` containing `fixture`, `Project/Textures/`, and
`Project-other/secret.txt`. Pass its path as
`SIMCTL_CHILD_GHOST_IOS_DOCUMENT_FIXTURE` when using `simctl launch`.

The native simulator test substitutes NSURL's start/stop results for that fixture
only. This is a controlled permission test, not a real File Provider grant.
It restores those methods after completion and writes
`Documents/document-test-result.json`.

For the full app, build the simulator-only `ghost_ios_document_probe` library,
copy it and `release/ios/filesystem_smoke_test.py` into Blender's Documents, and
launch Blender with `--factory-startup --disable-autoexec --python <script>`.
Set `SIMCTL_CHILD_BLENDER_IOS_FILE_PROBE` to the copied dylib. The test sends
sandbox fixture URLs to the real picker delegate; it does not inject private
UIKit events or override permissions in Blender. Run once with
`SIMCTL_CHILD_BLENDER_IOS_FILE_PHASE=select`, then terminate and relaunch with
`restore` to verify startup restoration. Results are
`Documents/filesystem-select.json` and `Documents/filesystem-restore.json`.

The app test checks actual directory listings, sidebar updates, native file and
folder selection, cancellation, durable imports, export cancellation, and blend
save/open. Successful remote export must additionally be tested with a real
provider; a simulated delegate callback is not proof that a provider saved data.
