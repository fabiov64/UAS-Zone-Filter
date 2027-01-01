# UAS Zone Filter — native macOS & Windows app

![icon preview](icon/AppIcon.iconset/icon_256x256.png)

## Why this program exists

**D-Flight** (the Italian drone airspace-management portal, operated by ENAV)
periodically publishes a JSON file — in **ED-269** format — describing every UAS
restriction zone across the country. This file covers **thousands of zones** and
can grow quite large.

**DJI** drones allow importing custom zone files directly into **DJI Fly** (or
**DJI GO 4**), making it possible to display local restrictions even without an
internet connection. The problem is that the full national file is too large:
importing it on a mobile device takes a long time and is often unreliable, and
rendering thousands of polygons slows down the app's map.

This program solves that problem: it lets you **select the geographic area** where
you plan to fly and automatically generates a **trimmed-down JSON file** containing
only the UAS zones relevant to that area. The resulting file is much smaller,
imports in seconds into the DJI app, and keeps the map fast and readable.

> **Note on formats**: starting in **2027** D-Flight will distribute the file in
> **ED-318** format, the new European standard for UAS zones. The program already
> handles both formats: it automatically detects whether the input file is ED-269
> or ED-318 and works identically in both cases. The filtered output is always
> written in **ED-318** format.
>
> **Mavic 4 Pro — December 2024 firmware update**: DJI's December 2024 firmware
> for the Mavic 4 Pro changed the custom zone import to require **ED-318** format.
> D-Flight currently distributes its national file in **ED-269** only, which the
> updated firmware no longer accepts. This program bridges that gap: it converts
> the D-Flight ED-269 file to ED-318 and trims it to your area of interest,
> producing a file that the new firmware can import correctly.

> **Other countries**: the program operates on standard ED-269 and ED-318
> GeoJSON files and should work with zone files published by other national
> authorities. However, it has only been tested with files from D-Flight (Italy)
> and is provided without any guarantee of correctness for other datasets.

### Typical workflow

1. Download the latest ED-269 file from the D-Flight portal.
2. Open the program and load the downloaded file.
3. Click the **circle icon** in the drawing toolbar (top-left of the map),
   then click on the map to place the centre and drag outward to set the radius
   around your planned operating area (e.g. 30 km around your home town).
4. Save the resulting `filtered.json` file.
5. Import `filtered.json` into DJI Fly / DJI GO 4 before heading out.

---

The app accepts both **ED-269** and **ED-318** input files: the format is detected
automatically on load. The filtered output is **always** in ED-318 format.

## What it does

1. Opens a **native file picker** to select an ED-269 or ED-318 JSON file
   (Cocoa `NSOpenPanel` on macOS; Win32 `GetOpenFileName` on Windows).
   Gzip-compressed files (`.json.gz`) are accepted and decompressed
   automatically on load.
2. **Automatically detects the format** (ED-318 is a GeoJSON `FeatureCollection`
   with a `properties` object; ED-269 has fields at the top level) and, if ED-318,
   normalises it internally so that all subsequent steps are identical for both
   formats.
3. Opens a **native window** with an embedded interactive Leaflet map
   (no external browser, no HTTP server) — Cocoa/WKWebView on macOS,
   Win32/WebView2 on Windows.
4. Displays **all** UAS zones on the map, colour-coded by minimum altitude.
5. The user draws a **circle** by clicking the **circle icon** in the drawing
   toolbar (top-left of the map), clicking on the map to place the centre,
   and dragging outward to set the radius. Clicking **💾 Save** then selects the
   zones whose **centroid** lies within the geodetic radius and writes the result
   to `filtered.json` in **ED-318 format**.
6. **🔄 Reset** clears the filter; **❌ Quit** closes the window and exits.

---

## Requirements

### macOS
- **macOS 11** (Big Sur) or later — Apple Silicon or Intel.
- **Xcode command-line tools** — only needed if you want to **recompile** the
  app from source. The pre-built bundle in `build_MacOS/` runs without them.
  ```bash
  xcode-select --install
  ```
  Nothing else: the program uses the C standard library, **Cocoa**, and
  **WebKit**, all included with the operating system. The frameworks are linked
  automatically by the Makefile.

### Windows 11 (x64 and ARM64)
- **Windows 11** — the **Microsoft Edge WebView2 Runtime** needed at run time
  ships with Windows 11, so end users install nothing extra.
- To **build** from source, see
  [Building on Windows 11](#building-on-windows-11) below for the full list of
  (all free) development components.

---

## Installation (pre-built)

Pre-built binaries are included in this repository — no compilation required.

### macOS

1. Download or clone this repository.
2. Open the `build_MacOS/` folder.
3. Open the **UAS Zone Filter.dmg** file
4. Drag **UAS Zone Filter.app** to your `/Applications` folder.
5. Double-click it to launch. On the first run macOS may ask you to confirm
   opening an app downloaded from the internet — click **Open**.

If the application is blocked, please open a terminal window, go to the /Application and run the command:

```bash
sudo xattr -rc UAS\ Zone\ Filter.app/
```
and provide the password when asked. After that, you should be able to run the application.

### Windows

Pre-built executables are available for both x64 and ARM64:

| Folder | Target |
|---|---|
| `build_Win_x64/UASZoneFilter.exe` | 64-bit Intel / AMD (most PCs) |
| `build_Win_ARM64/UASZoneFilter.exe` | ARM64 (e.g. Snapdragon X, Surface Pro X) |

1. Download or clone this repository.
2. Open the folder matching your architecture (`build_Win_x64` or `build_Win_ARM64`).
3. Double-click **UASZoneFilter.exe** to launch. No installation needed.

> The **Microsoft Edge WebView2 Runtime** is required at run time. It ships
> pre-installed with Windows 11, so most users need nothing extra. On older
> Windows versions download it from the
> [Microsoft WebView2 page](https://developer.microsoft.com/microsoft-edge/webview2/).

---

## Building and running (macOS)

```bash
make          # produces "build_MacOS/UAS Zone Filter.app" (launchable .app bundle)
make run      # build and launch the app
```

Available targets:

| Command        | Effect                                                          |
|----------------|-----------------------------------------------------------------|
| `make`         | Compile and assemble the `.app` bundle (default).              |
| `make run`     | Compile and launch the app.                                     |
| `make bin`     | Compile the CLI binary only (`build_MacOS/uaszonefilter`).     |
| `make convert` | Headless ED-269 → ED-318 conversion (see below).               |
| `make clean`   | Remove `build_MacOS/`.                                         |

The finished app is at `build_MacOS/UAS Zone Filter.app`: **double-click it in
Finder** to launch.

---

## Building on Windows 11

The Windows front-end ([`main_win.cpp`](main_win.cpp)) uses **Win32** for the
window and **Microsoft Edge WebView2** to host the same Leaflet map used on
macOS. All non-UI logic is shared with macOS through the portable core
([`core.c`](core.c) / [`core.h`](core.h)) — only the window layer differs.

The build targets both **x64** and **ARM64**. You can develop on Windows 11 ARM
and produce either (or both) architectures.

### Components to install (all free)

| Component | What / where | Notes |
|---|---|---|
| **Visual Studio 2022 or 2026 Community** | [visualstudio.microsoft.com](https://visualstudio.microsoft.com/) | Free. During install select the **”Desktop development with C++”** workload. |
| ↳ *MSVC build tools (x64/x86)* | VS Installer component | Included in the C++ workload; builds the x64 target. |
| ↳ *MSVC — ARM64/ARM64EC build tools* | VS Installer → *Individual components* | **Add manually**; required for the ARM64 target. |
| ↳ *Windows 11 SDK* | VS Installer component | Included in the C++ workload (Win32 + headers). |
| ↳ *C++ CMake tools for Windows* | VS Installer component | Provides CMake + Ninja integrated with VS. |
| **CMake ≥ 3.21** | Bundled with VS (above), or [cmake.org](https://cmake.org/download/) | Needed for the `file(ARCHIVE_EXTRACT)` SDK step. |
| **WebView2 SDK** | NuGet `Microsoft.Web.WebView2` | **Fetched automatically** by CMake; no manual step (see below). |
| **WebView2 Runtime (Evergreen)** | Preinstalled on Windows 11 | Needed only at **run time**. On older Windows get it from the [Microsoft download page](https://developer.microsoft.com/microsoft-edge/webview2/). |
| **Git for Windows** *(optional)* | [git-scm.com](https://git-scm.com/download/win) | To clone the repository. |

> **Alternative without Visual Studio**: install **Build Tools for Visual Studio
> 2022** or **2026** (the command-line-only package, also free) with the same C++ /
> ARM64 / Windows SDK components, plus a standalone **CMake**. Everything below
> works from a *Developer Command Prompt / PowerShell for VS*.

### WebView2 SDK acquisition

The CMake build downloads the `Microsoft.Web.WebView2` NuGet package
automatically and links the **static** loader (`WebView2LoaderStatic.lib`), so
the resulting `.exe` needs no extra DLL. If the build machine has no internet
access, download the package once and point CMake at the extracted folder:

```powershell
# the .nupkg is a .zip — extract it anywhere, then:
cmake -S . -B build_Win_x64 -A x64 -DWEBVIEW2_SDK_DIR=C:/path/to/extracted/webview2
```

You can also pin a specific SDK version with `-DWEBVIEW2_VERSION=1.0.2792.45`.

### Build commands

Open a **Developer PowerShell for VS 2022** (or VS 2026) in the project folder.

**x64 — Visual Studio 2022:**
```powershell
cmake -S . -B build_Win_x64 -G "Visual Studio 17 2022" -A x64
cmake --build build_Win_x64 --config Release
# -> build_Win_x64\Release\UASZoneFilter.exe
```

**x64 — Visual Studio 2026:**
```powershell
cmake -S . -B build_Win_x64 -G "Visual Studio 18 2026" -A x64
cmake --build build_Win_x64 --config Release
# -> build_Win_x64\Release\UASZoneFilter.exe
```

**ARM64 — Visual Studio 2022:**
```powershell
cmake -S . -B build_Win_ARM64 -G "Visual Studio 17 2022" -A ARM64
cmake --build build_Win_ARM64 --config Release
# -> build_Win_ARM64\Release\UASZoneFilter.exe
```

**ARM64 — Visual Studio 2026:**
```powershell
cmake -S . -B build_Win_ARM64 -G "Visual Studio 18 2026" -A ARM64
cmake --build build_Win_ARM64 --config Release
# -> build_Win_ARM64\Release\UASZoneFilter.exe
```

The headless modes work the same as on macOS, from a terminal:
```powershell
.\UASZoneFilter.exe --convert input.json output_ED318.json
.\UASZoneFilter.exe --filter zones.json <lat> <lon> <radius_m>
```

---

## Usage

### Interactive (GUI)

**macOS**: Double-click **UAS Zone Filter.app** (in `build_MacOS/` or `/Applications`).

**Windows**: Double-click **UASZoneFilter.exe** (in `build_Win_x64\` or `build_Win_ARM64\`).

On both platforms the native file picker appears → select an ED-269 or ED-318
file (plain `.json` or gzip-compressed `.json.gz`) → the window opens with the
map → click the **circle icon** in the top-left toolbar, click to place the
centre and drag to set the radius →
**💾 Save** writes `filtered.json` (ED-318) **in the same folder as the input file**.

### CLI with an explicit file path (skips the file picker)

Accepts both ED-269 and ED-318, plain or gzip-compressed (`.json.gz`):

**macOS:**
```bash
./build_MacOS/uaszonefilter path/to/zones_ED269.json
./build_MacOS/uaszonefilter path/to/zones_ED318.json
./build_MacOS/uaszonefilter path/to/zones_ED318.json.gz   # gzip-compressed
```

**Windows:**
```powershell
.\build_Win_x64\UASZoneFilter.exe path\to\zones_ED269.json
.\build_Win_x64\UASZoneFilter.exe path\to\zones_ED318.json
.\build_Win_x64\UASZoneFilter.exe path\to\zones_ED318.json.gz   # gzip-compressed
```

### Headless conversion to ED-318 (no GUI)

Input can be ED-269 or ED-318, plain or gzip-compressed (ED-318 → ED-318 acts as
a round-trip / normalisation pass):

**macOS:**
```bash
./build_MacOS/uaszonefilter --convert input.json output_ED318.json
# or:
make convert IN=../ED-269.json OUT=/tmp/out.json
```

**Windows:**
```powershell
.\build_Win_x64\UASZoneFilter.exe --convert input.json output_ED318.json
```

### Filter test (diagnostics)

Prints the identifiers of zones selected for a given circle (input can be ED-269
or ED-318):

**macOS:**
```bash
./build_MacOS/uaszonefilter --filter zones.json <lat> <lon> <radius_m>
```

**Windows:**
```powershell
.\build_Win_x64\UASZoneFilter.exe --filter zones.json <lat> <lon> <radius_m>
```

---

## Input formats and ED-318 output

The input format is detected automatically:

- **ED-318** — a GeoJSON `FeatureCollection` whose features carry a `properties`
  object. Internally normalised to the same representation as ED-269, so the
  map, filter, and output are identical for both formats.
- **ED-269** — zone fields are at the top level of each feature.

Input may be either plain JSON or **gzip-compressed** (`.json.gz`): compressed
files are decompressed transparently on load (in all modes, including the
headless `--convert`/`--filter`), so any accepted format also works gzipped.

The output is **always** ED-318. The ED-269 → ED-318 mapping (identical to the
Python version, validated against the reference file) is:

| ED-269 | ED-318 |
|---|---|
| top-level `title` / `features` | `type:"FeatureCollection"`, `name`, `metadata:{validFrom,issued}`, `features` |
| `geometry[]` (array of volumes) | a single `geometry`: `Polygon` for a single volume, otherwise `GeometryCollection`; each polygon gains a `layer` field |
| `lowerLimit`/`upperLimit`/`*VerticalReference`/`uomDimensions` | `layer:{upper,upperReference,lower,lowerReference,uom}` (limits as floats, `uom` lowercased `M`→`m`) |
| `name` (string) | `properties.name:[{text}]` (`lang` included only if present in the input; ED-269 has none) |
| `type` (e.g. COMMON) | `properties.variant` |
| `restriction` (e.g. PROHIBITED, CONDITIONAL, REQ_AUTHORISATION) | `properties.type` (same value; `REQ_AUTHORISATION`→`REQ_AUTHORIZATION`, defaults to `"CONDITIONAL"` if absent) |
| `reason` | `properties.reason` (unchanged) |
| `otherReasonInfo` / `message` (if non-empty) | `[{text}]` (`lang` included only if present in the input) |
| `zoneAuthority[]` | same; `email`/`phone`/`purpose`/`siteURL` and `service` carried through when present |
| `applicability[]` with dates (permanent=NO) | `properties.limitedApplicability:[{startDateTime,endDateTime}]` (the `Z` suffix is preserved) |

When the input is already **ED-318**, fields that have no ED-269 equivalent are
preserved verbatim on the round-trip: `properties.dataSource`,
`properties.extendedProperties` (incl. the D-Flight `color`, reused for map
rendering), circular zones encoded as `Point` + `extent:{subType:"Circle",radius}`,
and the original top-level `name` (with `" - filtered"` appended) and `metadata`.

---

## Technical notes

- **Native window**: the Leaflet map is hosted in a system WebView inside a
  native window — a `WKWebView` in a Cocoa `NSWindow` on macOS, and an Edge
  **WebView2** in a Win32 window on Windows. No HTTP server, no external
  browser. The HTML buttons talk to native code through a small `uasPost()`
  bridge that uses `window.webkit.messageHandlers.*` on macOS and
  `window.chrome.webview.postMessage(...)` on Windows.
- **Geodetic distance**: Vincenty inverse formula on the WGS-84 ellipsoid.
  Matches `pyproj.Geod(ellps="WGS84").inv()` to sub-millimetre accuracy at
  these ranges.
- **Centroid**: computed with the signed-area formula (handles polygon holes);
  degenerate polygons (zero area) are silently skipped, mirroring the `except`
  clause in the Python version.
- **Number fidelity**: coordinates from the input JSON are re-emitted verbatim
  (same text), so the output introduces no rounding errors.

---

## Icon

The bundle already includes an icon (`AppIcon.icns`). To regenerate or modify it:

```bash
cd icon
python3 make_icon.py AppIcon.iconset        # regenerate PNGs at all sizes
iconutil -c icns AppIcon.iconset -o ../AppIcon.icns
cd .. && make                                # Makefile bundles it automatically
```

`make` includes `AppIcon.icns` automatically if it is present in the project
folder. If the file is missing, the app uses the macOS generic document icon (it
still runs normally from Finder).

> Note: `make_icon.py` requires `numpy`. If it is not installed system-wide, use
> the interpreter from your virtualenv, e.g.
> `../env/bin/python make_icon.py AppIcon.iconset`.

---

## File structure

```
UAS Zone Filter/
├── core.c / core.h    portable logic (no UI): geodesy, filter,
│                      ED-318 conversion and round-trip, Leaflet map generation
├── main.m             macOS front-end: file picker, Cocoa/WKWebView window
├── main_win.cpp       Windows front-end: Win32 window + WebView2
├── app.manifest       Windows manifest (UTF-8 code page, DPI awareness)
├── json.c / json.h    hand-written JSON parser and serialiser
├── gzip.c / gzip.h    self-contained gzip/DEFLATE decompressor (opens .json.gz)
├── Info.plist         macOS .app bundle manifest
├── Makefile           macOS binary build and .app assembly
├── CMakeLists.txt     cross-platform build (Windows x64/ARM64, macOS)
├── AppIcon.icns       app icon (macOS)
├── icon/
│   ├── make_icon.py  icon generator (numpy + stdlib PNG)
│   ├── AppIcon.iconset/   PNGs at all required sizes (16→1024, with @2x)
│   └── icon-preview.png   1024×1024 preview
├── build_MacOS/       macOS build output (binary + .dmg)
├── build_Win_x64/     Windows x64 build output (.exe)
└── build_Win_ARM64/   Windows ARM64 build output (.exe)
```
