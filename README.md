# UAS Zone Filter — native macOS app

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

![icon preview](icon/icon-preview.png)

---

## What it does

1. Opens the **native macOS file picker** to select an ED-269 or ED-318 JSON file.
2. **Automatically detects the format** (ED-318 is a GeoJSON `FeatureCollection`
   with a `properties` object; ED-269 has fields at the top level) and, if ED-318,
   normalises it internally so that all subsequent steps are identical for both
   formats.
3. Opens a **native macOS window** with an embedded interactive Leaflet map
   (no external browser, no HTTP server).
4. Displays **all** UAS zones on the map, colour-coded by minimum altitude.
5. The user draws a **circle** by clicking the **circle icon** in the drawing
   toolbar (top-left of the map), clicking on the map to place the centre,
   and dragging outward to set the radius. Clicking **💾 Save** then selects the
   zones whose **centroid** lies within the geodetic radius and writes the result
   to `filtered.json` in **ED-318 format**.
6. **🔄 Reset** clears the filter; **❌ Quit** closes the window and exits.

---

## Requirements

- **macOS 11** (Big Sur) or later — Apple Silicon or Intel.
- **Xcode command-line tools** — only needed if you want to **recompile** the
  app from source. The pre-built bundle in `build/` runs without them.
  ```bash
  xcode-select --install
  ```
  Nothing else: the program uses the C standard library, **Cocoa**, and
  **WebKit**, all included with the operating system. The frameworks are linked
  automatically by the Makefile.

---

## Installation (pre-built)

A ready-to-run app bundle is included in the `build/` folder of this repository.
No compilation required:

1. Download or clone this repository.
2. Open the `build/` folder.
3. Drag **UAS Zone Filter.app** to your `/Applications` folder.
4. Double-click it to launch. On the first run macOS may ask you to confirm
   opening an app downloaded from the internet — click **Open**.

---

## Building and running

```bash
make          # produces "build/UAS Zone Filter.app" (launchable .app bundle)
make run      # build and launch the app
```

Available targets:

| Command        | Effect                                                          |
|----------------|-----------------------------------------------------------------|
| `make`         | Compile and assemble the `.app` bundle (default).              |
| `make run`     | Compile and launch the app.                                     |
| `make bin`     | Compile the CLI binary only (`build/uaszonefilter`).           |
| `make convert` | Headless ED-269 → ED-318 conversion (see below).               |
| `make clean`   | Remove `build/`.                                               |

The finished app is at `build/UAS Zone Filter.app`: **double-click it in Finder**
to launch.

---

## Usage

### Interactive (GUI)
Double-click the `.app` bundle. The file picker appears → select an ED-269 or
ED-318 JSON file → the **native window** opens with the map → click the
**circle icon** in the top-left toolbar, click to place the centre and drag
to set the radius → **💾 Save** writes `filtered.json` (ED-318) **in the same
folder as the input file**.

### CLI with an explicit file path (skips the file picker)
Accepts both ED-269 and ED-318:
```bash
./build/uaszonefilter path/to/zones_ED269.json
./build/uaszonefilter path/to/zones_ED318.json
```

### Headless conversion to ED-318 (no GUI)
Input can be ED-269 or ED-318 (ED-318 → ED-318 acts as a round-trip /
normalisation pass):
```bash
./build/uaszonefilter --convert input.json output_ED318.json
# or:
make convert IN=../ED-269.json OUT=/tmp/out.json
```

### Filter test (diagnostics)
Prints the identifiers of zones selected for a given circle (input can be ED-269
or ED-318):
```bash
./build/uaszonefilter --filter zones.json <lat> <lon> <radius_m>
```

---

## Input formats and ED-318 output

The input format is detected automatically:

- **ED-318** — a GeoJSON `FeatureCollection` whose features carry a `properties`
  object. Internally normalised to the same representation as ED-269, so the
  map, filter, and output are identical for both formats.
- **ED-269** — zone fields are at the top level of each feature.

The output is **always** ED-318. The ED-269 → ED-318 mapping (identical to the
Python version, validated against the reference file) is:

| ED-269 | ED-318 |
|---|---|
| top-level `title` / `features` | `type:"FeatureCollection"`, `name`, `metadata:{validFrom,issued}`, `features` |
| `geometry[]` (array of volumes) | a single `geometry`: `Polygon` for a single volume, otherwise `GeometryCollection`; each polygon gains a `layer` field |
| `lowerLimit`/`upperLimit`/`*VerticalReference`/`uomDimensions` | `layer:{upper,upperReference,lower,lowerReference,uom}` (limits as floats, `uom` lowercased `M`→`m`) |
| `name` (string) | `properties.name:[{text,lang:"it-IT"}]` |
| `type` (e.g. COMMON) | `properties.variant` |
| `restriction` | `properties.type` = always `"CONDITIONAL"` (as in the reference) |
| `reason` | `properties.reason` (unchanged) |
| `otherReasonInfo` / `message` (if non-empty) | `[{text,lang:"it-IT"}]` |
| `zoneAuthority[]` | same, but without `service`/`contactName`; `email`/`phone`/`purpose` only if populated |
| `applicability[]` with dates (permanent=NO) | `properties.limitedApplicability:[{startDateTime,endDateTime}]` (the `Z` suffix is preserved) |

---

## Technical notes

- **Native window**: the Leaflet map is hosted in a `WKWebView` inside a Cocoa
  `NSWindow`. The HTML buttons communicate with native code via
  `window.webkit.messageHandlers.*`, with no HTTP server and no external browser.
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
├── main.m            app logic: file picker, Cocoa/WKWebView window,
│                     filter, ED-318 conversion, map generation
├── json.c / json.h   hand-written JSON parser and serialiser
├── Info.plist        .app bundle manifest
├── Makefile          binary build and .app assembly
├── AppIcon.icns      app icon
├── icon/
│   ├── make_icon.py  icon generator (numpy + stdlib PNG)
│   ├── AppIcon.iconset/   PNGs at all required sizes (16→1024, with @2x)
│   └── icon-preview.png   1024×1024 preview
└── build/            build artefacts (binary + .app)
```

---

## Equivalence verification

Both critical components have been validated against the Python version:

- **ED-318 conversion**: output is **byte-for-byte identical** to the reference
  `ED-318.json` file across all **4 461** zones in common.
- **ED-318 round-trip**: feeding the reference ED-318 as input reproduces all
  **4 461** zones identically.
- **Filter**: zone selection is **identical** to the Python version (shapely +
  pyproj) across multiple test centres and radii (Milan 30 km = 114 zones, Rome
  50 km = 243, radius 200 km = 1 714, Palermo 15 km = 17); the selection is also
  identical whether the input is ED-269 or ED-318.
