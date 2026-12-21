# KitFS

**KitFS** is an embeddable C++20 virtual filesystem, resource access library, and **adaptive TV & Phone `kit2d` v0.7 file browser & editor** built for living-room and mobile apps like **MovieBlast** and **RetroBlast**.

It gives host applications two things through one cohesive API:
1. **Protocol-agnostic Resource Access (`KitFS::kitfs`)** — Host apps open, stream, stat, read, write, copy, move, and materialize files from **Local**, **WebDAV/WebDAVS**, **FTP/FTPS**, and **SMB/SMBS** without knowing anything about the underlying protocol. Includes LAN server auto-discovery (mDNS/Bonjour + fast subnet probe), encrypted persistent credentials vault, Page 1 folder favourites, and legacy filename encoding support (`cp1251`, `cp1253`, `koi8-r`, etc.).
2. **Adaptive TV & Phone File Browser (`KitFS::ui`)** — A zero-dependency `kit2d` UI (`BrowserView` widget and drop-in `BrowserStage`) with a built-in Unicode bitmap font (ASCII, Cyrillic, Greek, Latin-Extended), pixel icons, non-blocking async progress overlays, and automatic form-factor adaptation for **10-foot TVs** and **touchscreen phones**.

---

## Browser action flags, custom actions and file filters

Pass `BrowserOptions` to `BrowserController(fs, options)`,
`BrowserView(fs, theme, options)`, or as the last `BrowserStage` argument.
Existing callers keep all built-in actions. The TV rail and phone action sheet
use the same policy; disabled action groups cannot be invoked through the controller.

```cpp
using namespace kitfs::ui;
BrowserOptions options;
options.actions = Actions::CLIPBOARD | Actions::SELECT | Actions::ARCHIVE |
                  Actions::OPEN_WITH | Actions::FAVOURITES | Actions::COPY_PATH;
options.filter = Filter::VIDEO | Filter::IMAGE; // Or Filter::AVI alone.
BrowserView files(fs, {}, std::move(options));
```

`CLIPBOARD` covers Copy/Cut/Paste. `ARCHIVE` adds Compress to ZIP and the existing
ZIP/RAR extraction actions. `OPEN_WITH` requires `onOpenWith`; `RUN` requires
both `onRun` and a platform-specific `canRun(Resource)` predicate. KitFS routes
these callbacks through its normal authentication flow; the adopting application
decides how to open a chooser, install an APK, or run a supported executable.
No launch occurs simply because a file appears in the list.
FileBlast prepares remote APKs on a background worker in its private cache before
opening the system installer; normal remote browsing and playback stay streamed.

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
BrowserController browser(fs, std::move(options));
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

When Kit2D is built with `KIT2D_BUILD_TEXT=ON`, KitFS uses `Kit2D::text` and its
bundled Noto Sans font. Rendered labels are cached as antialiased GPU textures;
icons still share the compact atlas. `BrowserView::setFont(path, pixelScale)`
selects another font. The bitmap fallback remains available without SDL3_ttf.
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
- **TV / Desktop layout** (wide landscape screens without touch): persistent **File List + Actions Rail** on the right.
- **Phone / Touch layout** (portrait/narrow screens where `height > width` or `width < 820`, or once real touch input is detected): full-width file list, larger touch rows (`>= 56px`), top-left **`< BACK`** button, vertical finger drag-scrolling, **hold-finger-for-Actions** bottom sheet with haptic feedback, and a bottom quick-action bar when Select Mode or Clipboard is active.

### TV Navigation & Editing Contract (Remote / Gamepad / Keyboard)

| Context | Input | Action |
|---|---|---|
| **File List** | `Up` / `Down` (D-Pad / Arrows / `W`/`S` / Scroll) | Move strictly vertically through files and folders |
| **File List** | `Right` (D-Pad Right / Arrow Right / `D` / Right-Click) | **Always** enters the **Actions Rail** (`Extract`, `Extract (Auto)` for `.zip`/`.rar` files, plus `Copy`, `Cut`, `Paste`, `Select`, `Favourite`, `Copy Path`) |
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

---

## Embedding for TV & Phone

KitFS detects if `Kit2D::scene` is already defined by your project and reuses it cleanly without duplicating `kit2d` or SDL3.

### CMake

```cmake
add_subdirectory(../kitfs kitfs-build)
target_link_libraries(my_app PRIVATE KitFS::kitfs KitFS::ui)
```

Or link only `KitFS::kitfs` if you want the protocol-agnostic VFS without UI.

### Option A: Using `BrowserStage` (`kit2d::Application`)

`BrowserStage` handles gamepad, keyboard, mouse, and multi-touch automatically via `BrowserView::update(getInput(), dt, &getViewport())`:

```cpp
#include <kitfs/kitfs.hpp>
#include <kitfs/ui/ui.hpp>

// App supplies default legacy filename encoding (valid UTF-8 is always preserved)
kitfs::FileSystem fs(kitfs::TextEncoding::Cp1251);
fs.credentials().enablePersistence(dataDir / "credentials.vault");
fs.favourites().enablePersistence(dataDir / "favourites.cfg");

// TV (16:9 landscape; LayoutMode::Auto picks TV layout):
auto browser = std::make_unique<kitfs::ui::BrowserStage>(app, fs, kitfs::ui::Theme {}, 1280.0f, 720.0f);

// Phone (portrait viewport; LayoutMode::Auto automatically picks Phone layout):
// auto browser = std::make_unique<kitfs::ui::BrowserStage>(app, fs, kitfs::ui::Theme {}, 480.0f, 860.0f);
// browser->view().setLayoutMode(kitfs::ui::LayoutMode::Phone); // Optional: keep Phone layout in landscape too
// browser->view().setLongPressDuration(0.45f);                 // Optional: adjust hold duration

browser->controller().setCallbacks({
    .onOpenFile = [](kitfs::Resource file) {
        // Protocol-agnostic: works identically for Local, WebDAV, FTP, and SMB
        auto bytes = file.readAll();
        // Or materialize remote files to an RAII-managed temp path for legacy C libraries:
        auto localFile = file.materializeToLocalFile();
        if (localFile) {
            openInApp(localFile->path(), file.displayName());
        }
    }
});
app.setStage(std::move(browser));
```

### Option B: Embedded `BrowserView` in a Custom SDL3 Loop (MovieBlast / RetroBlast)

If your host app runs its own SDL3 loop instead of `kit2d::Application`:

```cpp
// 1. Advance animations, async progress modals, and touch long-press timer every frame
browserView.tick(dt);

// 2. Forward TV / remote / keyboard commands
browserView.controller().handleCommand(kitfs::ui::NavCommand::Down);

// 3. Forward phone finger events (SDL_EVENT_FINGER_DOWN/MOTION/UP/CANCELED; skip SDL_TOUCH_MOUSEID mouse events)
browserView.handleTouchInput(kitfs::ui::TouchPhase::Down,   x, y, &viewport);
browserView.handleTouchInput(kitfs::ui::TouchPhase::Move,   x, y, &viewport);
browserView.handleTouchInput(kitfs::ui::TouchPhase::Up,     x, y, &viewport);
browserView.handleTouchInput(kitfs::ui::TouchPhase::Cancel, x, y, &viewport);

// 4. Render into your active kit2d::SpriteBatch with TV or Phone bounds
browserView.render(spriteBatch, kit2d::Rect { 0, 0, viewW, viewH });
```

> **Desktop preview tip:** Calling `browserView.setLayoutMode(kitfs::ui::LayoutMode::Phone)` lets you test Phone mode with a desktop mouse too—clicking and holding over a row opens the Context Actions bottom sheet just like holding a finger on a phone.

---

## Building & Testing

### Headless Build + Full Test Suite (no SDL window required)

```sh
cmake -S . -B build-headless -DKIT2D_BACKEND=external
cmake --build build-headless --parallel
ctest --test-dir build-headless --output-on-failure
```

### Standalone TV/Desktop Demo (`kit2d` v0.7 + SDL3)

```sh
cmake -S . -B build -DKIT2D_USE_BUNDLED_SDL3=ON
cmake --build build --parallel
./build/kitfs-demo /path/to/start/dir
```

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
