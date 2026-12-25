# KitFS

KitFS is a C++20 file API for local storage, WebDAV, FTP and SMB. You can use it
without a window, or embed the optional file browser in a Kit2D application.

| I need... | Link | Start here |
|---|---|---|
| File access, streams, transfers or archives | `KitFS::core` | [FileSystem](include/kitfs/FileSystem.hpp) and [Resource](include/kitfs/Resource.hpp) |
| A complete browser screen | `KitFS::ui` | [BrowserStage](include/kitfs/ui/BrowserStage.hpp) and the [runnable demo](demo/Main.cpp) |
| A browser inside my existing UI | `KitFS::ui` | [BrowserView](include/kitfs/ui/BrowserView.hpp) and [BrowserConfig](include/kitfs/ui/BrowserConfig.hpp) |

## Add KitFS to an application

Use CMake 3.24 or newer. The core needs Threads and ZLIB. See [protocol support](#protocol-support)
for optional dependencies. Only the UI needs Kit2D (0.7.1 or newer in the 0.7 series).

```cmake
# Source checkout. Omit the first line for a core-only subproject.
set(KITFS_BUILD_UI ON)
add_subdirectory(../kitfs kitfs-build)
target_link_libraries(my_app PRIVATE KitFS::ui) # Includes KitFS::core
```

The UI reuses an existing `Kit2D::scene` target. Otherwise set
`KITFS_KIT2D_SOURCE_DIR` to a checkout, place `kit2d` next to `kitfs`, or install
Kit2D and set `CMAKE_PREFIX_PATH`. Kit2D supplies all drawing, fonts and input.
The core does not look for Kit2D.

```cmake
# Installed SDK, instead of add_subdirectory. The core component never imports the UI.
find_package(KitFS 0.2 CONFIG REQUIRED COMPONENTS core)
target_link_libraries(my_app PRIVATE KitFS::core)
```

For the installed browser, request `COMPONENTS ui` and link `KitFS::ui`.
The [consumer project](tests/consumer) builds both configurations.

## Read a directory

```cpp
#include <kitfs/kitfs.hpp>
#include <iostream>

void printDirectory(kitfs::FileSystem& fs, std::string_view pathOrUri) {
    auto directory = fs.resolve(pathOrUri);
    if (!directory) {
        std::cerr << directory.error().message << '\n';
        return;
    }
    auto entries = directory->list();
    if (!entries) {
        std::cerr << entries.error().message << '\n';
        return;
    }
    for (const auto& entry : *entries) std::cout << entry.name << '\n';
}
```

- Keep `FileSystem` alive longer than its `Resource` handles, browser and workers.
  Resources are lightweight handles; resolving a path does not read the file.
- Use `openRead()` for streaming, `readAll(maxBytes)` for bounded data, or
  `materializeToLocalFile()` for libraries that require a local path. Keep the
  returned `MaterializedFile` alive while using its path. Its destructor removes
  temporary downloads, never the original local file.
- Core operations return `Result<T>`. Check it before accessing the value.
  Use `error().code` for decisions and `error().message` for diagnostics.

## Embed a browser

### Drop-in screen

Create a `BrowserStage` with a live `kit2d::Application`. The stage owns its view
and handles preparation, input, timers and rendering.

```cpp
#include <kitfs/ui/ui.hpp>
#include <kit2d/core.hpp>

void showPicker(kit2d::Application& app, kitfs::FileSystem& fs,
                std::function<void(kitfs::Resource)> onPick) {
    kitfs::ui::BrowserConfig config;
    config.title = "Choose a video";
    config.content.filter = kitfs::ui::Filter::VIDEO;
    config.content.actions = kitfs::ui::Actions::NONE;
    config.desktopMouse = kit2d::deviceFormFactor() == kit2d::DeviceFormFactor::Desktop;
    config.autoDiscovery = false;
    config.callbacks.onOpenFile = std::move(onPick);
    config.callbacks.onRequestClose = [&app] { app.close(); };

    auto stage = std::make_unique<kitfs::ui::BrowserStage>(app, fs, std::move(config));
    stage->controller().openPath(".");
    app.setStage(std::move(stage));
}
```

Use `openSourcesRoot()` to show configured mounts instead of an initial directory.
Set `mode = BrowserMode::SelectDirectory` and `callbacks.onSelectDirectory` for a
folder picker. Callbacks run on the host thread; avoid blocking work there.
An asynchronous `openPath()` returning true means the request started, not that
the listing is ready. Use `onDirectoryChanged` for completion and `toast()` for errors.

### Existing Kit2D loop

Create one `BrowserView(fs, config)` and call `prepare()` on the graphics thread.
Open the initial path through `view.controller()`. For each frame choose **one**
input path:

```cpp
// Host owns the frame loop. The viewport maps the render coordinates into the browser.
auto frame = window.pollEvents();
if (frame.quitRequested) return;
view.update(frame, dt, &viewport);
batch.setProjection(viewport.getProjection());
batch.begin(graphics);
view.render(batch, {0, 0, 1280, 720});
batch.end();
```

- For a `kit2d::Window::loop()` callback, use `view.update(window.getInput(), dt, &viewport)`
  instead. Do not poll a second time or call `tick()` after `update()`.
- If the app remaps controls or owns overlays, forward only unconsumed input:
  call `view.handleInput(event, &viewport)` for each `frame.pointerEvents` entry
  in order. Map navigation to `controller().handleCommand()`, route text when
  `wantsTextInput()` is true, and call `view.tick(dt)` once. Rebuild the atlas
  with `view.rebuildGraphics()` on `frame.renderReset`.
- Omit the viewport when the host already uses browser coordinates. For a
  draggable phone layout, poll with `kit2d::MouseMode::EmulateTouch`.

### Migrating from 0.1

`KitFS::kitfs` remains an alias for `KitFS::core`. Enable `KITFS_BUILD_UI` when
embedding the UI. Replace positional theme/options arguments with `BrowserConfig`:
assign `theme`, `content` and `callbacks` before construction. Views now default
to asynchronous operations; set `asyncOperations = false` for synchronous tests.
Replace the old pointer/gesture argument lists with Kit2D events. Bitmap glyphs
and UTF-8 helpers moved to `<kit2d/core/BitmapFont.hpp>` in namespace `kit2d`.

## Browser action flags, custom actions and file filters

Use `config.content` to configure a view or stage. Call `controller.setOptions()`
to replace its filter, built-in action groups and custom actions together without
fetching the directory again. The rail, touch sheet and desktop popup use the
same policy.

```cpp
using namespace kitfs::ui;
BrowserConfig config;
config.content.actions = Actions::CLIPBOARD | Actions::SELECT | Actions::ARCHIVE;
config.content.filter = Filter::VIDEO | Filter::IMAGE;
BrowserView files(fs, std::move(config));
```

`CLIPBOARD` covers Copy/Cut/Paste. `ARCHIVE` adds Compress to ZIP and the existing
ZIP/RAR extraction actions. `OPEN_WITH` requires `onOpenWith`; `RUN` requires
both `onRun` and a platform-specific `canRun(Resource)` predicate. KitFS routes
these callbacks through its normal authentication flow; the adopting application
decides how to open a chooser, install an APK, or run a supported executable.
No launch occurs simply because a file appears in the list.
FileBlast prepares remote APKs on a background worker in its private cache before
opening the system installer; normal remote browsing and playback stay streamed.

### Recycling, permanent deletion and restore

`Actions::RECYCLE` enables **Move to Recycle Bin**, **Restore** and **Restore All**.
`Actions::DELETE` enables **Delete Permanently...**. Both groups are included in
`Actions::ALL`; file pickers should explicitly select their permitted groups
(or use `Actions::NONE`).

- **Move to Recycle Bin** immediately asks the OS to recycle the focused file,
  folder or selection, without an application confirmation dialog. It is local-only.
  An unsupported volume or a native failure produces an error; KitFS never falls
  back to permanently deleting the item.
- **Delete Permanently...** opens an explicit confirmation showing the target
  names and count. **Cancel** is selected initially; Back also cancels. Confirmed
  deletion includes directory contents. This works locally and on writable
  remote backends that support deletion. Deleting a local symbolic link removes
  the link, not its target.
- **Recycle Bin** appears in Sources only when the native integration supports
  listing the system bin, restoring, and permanently deleting its contents. It
  contains OS-reported items, including those recycled by other applications,
  independent of the browser's file filter. KitFS does not keep a private index
  or browse undocumented trash directories.
- In the bin, use **Restore** for a focused item or selection, **Restore All**
  for all listed items, or **Delete Permanently...** for confirmed deletion.
  Restoring never overwrites an existing destination. Missing original folders,
  conflicting names and permission failures remain explicit errors; KitFS does
  not invent a replacement location.
- Batches stop on the first failure and report the completed count. Cancellation
  takes effect before the next top-level item; it does not undo completed work
  or interrupt an OS deletion already in progress.

| Native integration | Move to bin | In-app system bin / restore |
|---|---|---|
| macOS | `NSFileManager` Trash API | Hidden: no supported full listing/restore API is used |
| Linux with GIO | `g_file_trash` | Available when the desktop's GVfs `trash:///` service is supported |
| Linux without GIO, Android, tvOS, other builds | Unavailable | Hidden; no KitFS-managed substitute |

Linux builds discover `gio-2.0` with pkg-config when available. GIO/GLib retains
its LGPL licensing; GVfs is a system service, not bundled by KitFS. macOS uses
Foundation, not a UI toolkit. All browser rendering and input remain in Kit2D.

For core-only integration, use `resource.moveToRecycleBin()` or
`fs.moveToRecycleBin(uri)` and check the returned `Result<void>`. The
[`RecycleBin`](include/kitfs/RecycleBin.hpp) service is available through
`fs.recycleBin()` for capability queries and native item operations. IDs returned
by `list()` are opaque: pass them to `restore()` / `deletePermanently()`, never
to VFS operations. `Resource::remove()` remains an unconditional permanent-delete
API; confirmation is a browser responsibility. Embedders may supply another
native `RecycleBin` implementation as the optional second `FileSystem` constructor
argument; it must preserve the no-fallback and no-overwrite contracts.

To provide an application-specific menu, disable the built-ins and register
custom actions in their desired display order:

```cpp
BrowserOptions options;
options.actions = Actions::NONE;
options.filter = Filter::VIDEO;
options.customActions = {
    {"play", "Play", [&](kitfs::Resource file) { play(file); }},
    {"restart", "Play from Beginning", [&](kitfs::Resource file) { playFromBeginning(file); }}
};
files.controller().setOptions(std::move(options));
```

Each custom action has a unique ID, label and handler, plus optional file/folder
targeting, extension filters, visibility and enabled predicates. IDs remain stable
when an authentication prompt retries an action. `setActions`, `setCustomActions`
and `setFileFilter` can update a browser at runtime. An empty action set removes
the TV rail. Custom actions appear on both TV and phone.

Filters combine with `|`. Groups include `VIDEO`, `IMAGE`/`IMAGES`, `AUDIO`,
`ARCHIVE`, `SUBTITLE`, `DOCUMENT` and `EXECUTABLE`; formats include `AVI`, `MP4`,
`MKV`, `JPEG`, `PNG`, `ZIP`, `RAR`, `SRT`, `APK`, and others in
`BrowserOptions.hpp`. Matching ignores extension case. To add formats, use
`FileFilter{Filter::NONE, {"nes", ".fds", "zip"}}`. `ALL` shows every file and
`NONE` hides files. Directories and parent/source navigation remain available.
Changing a filter reuses the loaded directory listing rather than fetching it again.

ZIP creation uses streaming DEFLATE, preserves Unicode names and empty folders,
reports progress, supports cancellation, and never overwrites an existing archive.
The UI chooses a numbered filename on collisions. The initial writer supports
classic ZIP limits (under 4 GiB per archive and 65,535 entries).

### Smooth fonts and held navigation

When Kit2D is built with `KIT2D_BUILD_TEXT=ON`, KitFS uses `Kit2D::text` and
the bundled Noto Sans font. Rendered labels are cached as antialiased GPU textures;
icons still share the compact atlas. `BrowserView::setFont(path, pixelScale)`
selects another font. The Kit2D bitmap fallback works without the text module.
Installed hosts can point `setFont()` at `share/kitfs/fonts/NotoSans-Regular.ttf`
under their installation prefix or bundle their own font.
Android hosts package `kitfs/assets` in their APK assets. The font and dependency
license notices are included there.

`BrowserView::update(input, dt)` already handles held navigation. Hosts with
custom event loops send the initial Up/Down command and call
`controller.setNavigationHeld(-1 / +1 / 0)` with the live state each frame.
`tick(dt)` repeats after 350 ms, then every 85 ms; releasing stops immediately.
Avoid forwarding OS repeat events as extra commands when using this API.

---

## TV vs Phone Controls & UX

`BrowserView` defaults to `LayoutMode::Auto`:
- **TV / Desktop layout** (wide landscape screens without touch): persistent **File List + Actions Rail** on the right. Left opens a Settings panel over the left side of the list; its Settings button is also clickable. Settings remain reachable at Sources root and inside directories.
- **Phone / Touch layout** (portrait/narrow screens where `height > width` or `width < 820`, or once real touch input is detected): full-width file list, larger touch rows (`>= 56px`), top-left **`< BACK`** button and a top-right settings icon, vertical finger drag-scrolling, **hold-finger-for-Actions** bottom sheet with haptic feedback, and a bottom quick-action bar when Select Mode or Clipboard is active.

Desktop hosts can call `browserView.setDesktopMouseMode(true)` independently of the layout. Right-click opens a compact menu at the pointer, and holding the left button no longer opens the touch sheet. Click an action to run it, or click outside or press `Escape` to dismiss. Finger long-press and D-pad navigation are unchanged.

Phone lists follow vertical drags pixel by pixel and coast with decelerating
momentum after a finger flick. Rows and the scrollbar move together, with partial
rows clipped to the list and taps targeting the visible row. Touching again stops
the coast without opening a file; cancellation, navigation, and overlays stop
momentum too. A stationary hold before release does not fling. Mouse drags in
phone layout are smooth but do not coast; TV navigation and mouse-wheel steps
remain row-based. Embedded apps inherit this through the existing `handleInput()`
and `tick()` calls, with no opt-in setting.

The shared Settings panel contains **Hidden files** and **Filename encoding** (the global fallback; per-source encoding overrides still
apply). Up/Down selects a setting and OK changes it. Right or Back closes the
panel without changing the selected file. Phones open the same settings using
the top-right sliders icon; tap a setting to change it, or tap outside to close.
Settings values are session state; hosts can persist their configuration using
the `BrowserCallbacks::onSettingsChanged` hook (hidden-files flag and filename encoding), or the controller and FileSystem APIs. The main header contains location
and status information, rather than a row of individual settings controls.

### TV Navigation & Editing Contract (Remote / Gamepad / Keyboard)

| Context | Input | Action |
|---|---|---|
| **File List** | `Up` / `Down` (D-Pad / Arrows / `W`/`S` / Scroll) | Move strictly vertically through files and folders |
| **File List** | `Left` or click **Settings** | Opens the left Settings panel, including at Sources root |
| **File List** | `Right` (D-Pad Right / Arrow Right / `D` / Right-Click by default) | Enters the **Actions Rail** (`Extract`, `Extract (Auto)` for `.zip`/`.rar` files, plus `Copy`, `Cut`, `Paste`, `Select`, `Favourite`, `Copy Path`) |
| **File List** | `Confirm` (`Enter` / `Space` / Gamepad `A` / Click) | Normal mode: open folder or open file (`onOpenFile(Resource)`). **Select mode**: toggle file selection |
| **File List** | `Back` (`Escape` / `Backspace` / Gamepad `B`) | Exit Select mode (if active), or navigate up to parent folder / Sources |
| **Actions Rail** | `Right` or `Down` / `Up` | Step through **`Copy` → `Cut` → `Paste` → `Select` → `Favourite` → `Copy Path`** (with **`Extract` → `Extract (Auto)`** prepended when a `.zip` or `.rar` archive is focused) |
| **Actions Rail** | `Confirm` | Execute focused action |
| **Actions Rail** | `Left` or `Back` | Return focus to the exact row in the File List |

### Phone Navigation & Editing Contract (Touchscreen)

| Gesture | Action |
|---|---|
| **Tap** a file, folder, mount, or favourite | Open it immediately (or toggle selection when in **Select Mode**) |
| **Tap `< BACK`** (top-left header) | Navigate up to parent folder / Sources |
| **Drag vertically** | Scroll the file list smoothly (automatically cancels tap and long-press) |
| **Hold finger (`~0.45s`)** over any file or folder | Shows a progress bar + haptic buzz and opens the bottom **Context Actions Sheet** (`Extract Here` and `Extract (Auto Subfolder)` for `.zip`/`.rar` files, plus `Copy`, `Cut`, `Paste`, `Select Multiple`, `Add/Remove Favourite`, `Copy Path`, `Cancel`). Releasing after long-press never triggers a stray tap; tap the dimmed backdrop or `CANCEL` to dismiss |
| **Multi-Select** | Hold an item → tap **`Select Multiple`** (pre-selects the held item) → tap additional items → tap **`ACTIONS (N)`** or **`EXIT SELECT`** on the bottom bar |
| **Paste** | Navigate to target folder → tap **`PASTE HERE (N)`** (or **`CLEAR`**) on the bottom bar, or hold a subfolder → **`Paste`** |
| **Credentials Sign-In** | Tap Username / Password / Domain to open the touchable on-screen keyboard directly, tap keys, then tap **`CONNECT & RETRY`** |

### Paste, Favourites, Copy Path & Async Progress
- **Paste targeting**: Paste over a directory pastes **inside** it; paste over a file pastes into **that file's directory**; paste on `..` or an empty folder pastes into the current directory.
- **Conflict resolution** (including cross-protocol transfers such as FTP ↔ Local or WebDAV ↔ SMB):
  - `ConflictPolicy::MergeKeepExisting` — merges directories recursively; keeps existing colliding files.
  - `ConflictPolicy::MergeOverwrite` — merges directories recursively; overwrites colliding files.
  - `ConflictPolicy::Overwrite` — replaces colliding files/directories completely.
  - `ConflictPolicy::Fail` — aborts with `ErrorCode::AlreadyExists`.
- **Folder Favourites**: Pinning a folder via `Favourite` lists it at the top of **Page 1 (Sources)** and persists it via `FileSystem::favourites().enablePersistence(path)`.
- **Copy Path**: Copies the focused file/folder path or URI and invokes `BrowserCallbacks::onCopyPathToClipboard`.
- **ZIP & RAR Archive Extraction**: Focus any `.zip` or `.rar` file (Local, SMB, WebDAV, or FTP) to unlock **`Extract`** (extracts directly into the current folder) and **`Extract (Auto Subfolder)`** (inspects entries ignoring `__MACOSX`/`.DS_Store`: extracts directly if the archive already wraps contents in a single top-level folder, or creates `<archive_stem>/` when files are loose) with Zip-Slip path sanitization, non-blocking progress + Cancel, and `Resource::listArchiveEntries()` / `Resource::extractTo()` APIs.
- **Hidden files**: Dotfiles (`.*`), AppleDouble (`._*`), `.DS_Store`, `Thumbs.db`, and `desktop.ini` are hidden by default (`BrowserController::setShowHiddenFiles(bool)`).
- **Non-blocking Progress Overlay**: Enable with `BrowserController::setAsyncOperationsEnabled(true)` (on by default in `BrowserStage`) to keep the UI responsive with an animated indeterminate bar for slow remote folder opens and a determinate percentage/file/byte progress bar with **Cancel** for copy/move operations.

### LAN Auto-Discovery, Saved Credentials & Automatic Reconnect
- **LAN Auto-Discovery**: `BrowserController::setAutoDiscoveryEnabled(true)` automatically discovers SMB, WebDAV/WebDAVS, and FTP/FTPS servers on Page 1 via mDNS/Bonjour and a fast parallel subnet probe with live incremental results.
- **Encrypted Credential Vault**: Call `fs.credentials().enablePersistence(vaultPath)` to persist saved logins (`0600` permissions) for zero-prompt auto-reconnect across launches.
- **Automatic Reconnect**: Every `list`, `stat`, `openRead`, `openWrite`, `mkdir`, `remove`, `rename`, `copy`, and `move` runs through `FileSystem`'s reconnect guard, transparently retrying transient drops and opening the Credentials Modal on `AuthRequired` errors.
- **Sign-in form**: Username and Password are followed by Connect/Cancel, then
  Save credentials (checked by default when persistence is enabled). SMB's
  optional Domain field is under the collapsed Advanced button. Touch, mouse
  and TV navigation use the same order; collapsing Advanced keeps entered values.

### Filename Encodings (Cyrillic, Greek & Legacy Servers)
KitFS lets adopting apps supply their preferred fallback filename encoding (default `TextEncoding::Auto`), plus optional per-mount overrides (`MountConfig::filenameEncoding`):
- Valid UTF-8 filenames are **always preserved untouched**.
- Non-UTF-8 legacy server bytes (e.g. `cp1251`, `cp1253`, `iso-8859-7`, `koi8-r`, `cp1250`, `cp1252`, `cp1254`–`cp1257`) are decoded to UTF-8 for display (`Entry::name`, `Resource::displayName()`, `Resource::displayPath()`, breadcrumbs, favourites), while raw wire bytes remain preserved in `Uri` so remote `openRead()` / `copy()` calls continue to succeed.

---

## Protocol Support

| Protocol | URI Schemes | Backend | Notes |
|---|---|---|---|
| **Local** | `file://`, plain paths | `std::filesystem` + `FILE*` | Direct seekable streaming & zero-copy `materializeToLocalFile()` |
| **WebDAV** | `webdav://`, `webdavs://`, `http://`, `https://` | `libcurl` + built-in namespace-aware DAV XML parser | Full `PROPFIND`, `GET`, `PUT`, `MKCOL`, `DELETE`, `MOVE`, `COPY`, Basic/Digest auth |
| **FTP / FTPS** | `ftp://`, `ftps://` | `libcurl` | `MLSD` with automatic Unix/DOS `LIST` fallback, `RETR`, `STOR`, `MKD`, `RMD`, `DELE`, `RNFR`/`RNTO` |
| **SMB / SMBS** | `smb://`, `smbs://` | `libsmb2` (when available) or `libcurl` fallback | Install `libsmb2` or configure with `-DKITFS_FETCH_LIBSMB2=ON` for full SMB2/SMB3 browsing, share enumeration, mkdir, delete & streaming; `libcurl` fallback supports authenticated file read/write |

Android builds default `KITFS_FETCH_CURL=ON`: when no target libcurl is installed,
KitFS builds pinned curl and Mbed TLS sources for the selected NDK ABI. Keep
`KITFS_ENABLE_CURL=ON` in the consuming app to include WebDAV/WebDAVS and FTP/FTPS.
The first configure needs network access. TLS certificate and hostname checking
remain enabled, using Android's `/system/etc/security/cacerts` trust directory.
Private/self-signed certificates must be in the system trust store; KitFS does not
disable verification. Mbed TLS is Apache-2.0 OR GPL-2.0-or-later; curl uses the
curl license. KitFS's install rules include their libraries and license notices.

---

## Source map

- [Core](src/core): handles, operations, transfers and materialization. Archive
  readers and discovery providers have their own directories.
- [Backends](src/backends): protocol implementations and directory listing parsers.
- [Controller](src/ui/controller): navigation, visible actions, selection, dialogs
  and jobs. [View](src/ui/view): input, geometry, hit testing and drawing.
- [Public headers](include/kitfs): the supported integration surface. Applications
  do not need private source directories or native platform headers.

---

## Building & Testing

### Headless test suite

```sh
cmake -S . -B build-headless -DKIT2D_BACKEND=external
cmake --build build-headless --parallel
ctest --test-dir build-headless --output-on-failure
```

### Standalone demo and installed consumer

```sh
cmake -S . -B build -DKITFS_BUILD_UI=ON
cmake --build build --parallel
./build/kitfs-demo /path/to/start/dir
cmake --install build --prefix "$PWD/build/sdk"
cmake -S tests/consumer -B build/consumer -DCMAKE_PREFIX_PATH="$PWD/build/sdk" -DWITH_BROWSER=ON
cmake --build build/consumer --parallel
```

For a core-only build set `-DKITFS_BUILD_UI=OFF`. To omit network backends set
`-DKITFS_ENABLE_CURL=OFF -DKITFS_ENABLE_LIBSMB2=OFF`. ZLIB is still required.

Optional environment variables for the demo:
- `KITFS_WEBDAV_URL=webdav://host:port/path`
- `KITFS_FTP_URL=ftp://host:port/path`
- `KITFS_SMB_URL=smb://host/share`

To enable full SMB2/SMB3 browsing when `libsmb2` is not installed system-wide:

```sh
cmake -S . -B build -DKITFS_FETCH_LIBSMB2=ON
```

---

## License

KitFS is licensed under the [MIT License](LICENSE).
