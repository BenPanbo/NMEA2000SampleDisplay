# tools/ — baking NOAA ENCs for the display

| file | what it is |
|---|---|
| `enc2n2c.py` | The converter. NOAA ENC (S-57) → `.n2c`. Needs GDAL. |
| `n2c.py` | Reader/writer for the `.n2c` format. No dependencies. |
| `make_test_cell.py` | Writes a synthetic cell that the C++ host test parses back. |

---

## Quick start

```bash
brew install gdal
```

```bash
python3 tools/enc2n2c.py US5MA13M.000 -o /Volumes/NO\ NAME/charts/US5MA13M.n2c
```

Put the `.n2c` files in `/charts` on the card. The display picks the first cell
covering your position at boot, or via **Menu → Reload Chart**.

---

## Getting the charts

NOAA ENCs are free from the Coast Survey **Chart Downloader**. There is no
raster alternative any more — NOAA has finished sunsetting its RNC products, so
ENC is the only NOAA chart data that still exists.

Cell names encode the scale band: `US{band}{region}.000`, where the band digit is

| band | usage | typical scale | good for |
|---|---|---|---|
| 1 | overview | 1:1,500,000 | ocean passages |
| 2 | general | 1:600,000 | coastal passage planning |
| 3 | coastal | 1:150,000 | day runs along a coast |
| 4 | approach | 1:50,000 | approaching a port |
| **5** | **harbour** | **1:12,000** | **manoeuvring, anchoring** |
| 6 | berthing | 1:4,000 | docking |

Start with a band 4 or 5 cell for your home port.

### Updates are not optional

A cell ships as `US5MA13M.000` with corrections in `.001`, `.002`, … These carry
moved buoys and re-surveyed depths. Keep them **in the same directory as the
base cell** — the converter sets GDAL's `UPDATES=APPLY` and they are applied
automatically, but only if GDAL can find them.

---

## Fitting a cell on the device

The display allocates fixed PSRAM pools: **20,000 features** and **400,000
points** (`CHART_MAX_FEATURES` / `CHART_MAX_POINTS` in `ChartData.h`, about
3.4 MB together). A detailed harbour cell can exceed that — soundings alone run
to thousands of points, and each depth-area polygon carries a long vertex ring.

The converter prints its totals and **refuses to write an over-budget cell**
rather than producing one the ESP32 will reject at sea. When that happens:

```bash
# thin near-duplicate vertices (0.00001 deg is about 1 m)
python3 tools/enc2n2c.py US5MA13M.000 --simplify 0.00002

# keep every 4th sounding
python3 tools/enc2n2c.py US5MA13M.000 --sounding-step 4

# drop soundings entirely — depth areas and contours still show the shape
python3 tools/enc2n2c.py US5MA13M.000 --no-soundings

# drop the finest detail regardless of what the chart says
python3 tools/enc2n2c.py US5MA13M.000 --min-scamin 20000
```

Soundings are usually the first thing to thin: they are the bulk of the points
and the depth-area shading already carries the important information.

If your board has PSRAM to spare, raising the pools in `ChartData.h` is equally
valid — 8 MB total, with roughly 2.3 MB committed to LVGL's frame buffers.

---

## SCAMIN, and why the chart declutters as you zoom out

Nearly every S-57 object carries **SCAMIN** — the scale beyond which its
producer says it should not be drawn. The converter carries it into each record
and the renderer checks it on every redraw, comparing against the real display
scale derived from the view range and the panel's physical pixel pitch
(`chartScaleDenom()` in `ChartGeo.h`).

Without this, a harbour cell paints every buoy, beacon and sounding in the port
when you are zoomed out to a 30 nm passage view: simultaneously unreadable and
slow. It is also the single biggest saving in draw time at range.

If detail seems to appear or vanish at the wrong zoom, the likely cause is
`GEO_PX_PITCH_M` in `ChartGeo.h` — it is set for a 5-inch 800×480 panel
(187 dpi). Getting it wrong breaks nothing, it just shifts the thresholds.

Use `--ignore-scamin` to store zero for every feature and disable filtering
entirely, which is useful when checking whether something is missing from the
cell or merely being filtered.

---

## What gets converted

| S-57 class | → | attribute carried |
|---|---|---|
| `DEPARE`, `DRGARE` | depth area | `DRVAL1`, decimetres |
| `DEPCNT` | depth contour | `VALDCO`, decimetres |
| `LNDARE` | land area | — |
| `COALNE`, `SLCONS` | coastline | — |
| `SOUNDG` | sounding | depth, decimetres |
| `BOY*` | buoy | `BOYSHP` shape code |
| `BCN*` | beacon | `BCNSHP` shape code |
| `LIGHTS` | light | `COLOUR` |
| `OBSTRN`, `WRECKS`, `UWTROC` | obstruction | `VALSOU`, decimetres; −1 = unknown |

Everything else in the catalogue is skipped.

**This is a plot, not an ECDIS.** There is no S-52 symbology — no real chart
symbols, no light sectors or arcs, no official colour tables, no text labels.
Depths are shaded shallow-light to deep-dark by convention, and that is the
extent of it. Carry paper.

---

## Verifying the format without GDAL

The byte-level contract between converter and device is tested on a laptop:

```bash
python3 tools/make_test_cell.py test/testcell.n2c
cd test && c++ -std=c++17 -Wall -Wextra -I.. host_test.cpp -o /tmp/host_test && /tmp/host_test
```

`make_test_cell.py` writes a cell containing the awkward cases — a closed
polygon, single-point features, southern and western coordinates, a negative
attribute, a mix of SCAMIN values, features deliberately out of draw order —
and `host_test.cpp` parses it with **`chartParse()`, the same function that runs
on the boat**. If Python and C++ ever disagree about endianness, field order,
record size or point-pool accounting, it fails there rather than at sea.

The one link this cannot cover is GDAL → features, which needs a real ENC.
