/* ============================================================================
 * ChartData.h  -  SD glue for the baked chart format
 *
 * The format itself and the parser live in ChartFormat.h, which is pure C++ so
 * the same parsing code can be exercised on a laptop against bytes the Python
 * converter wrote (test/host_test.cpp). This file is only the device half:
 * PSRAM pools, an SD stream adapter, and picking which cell to load.
 *
 * See tools/enc2n2c.py for the converter, and tools/README.md for how to get
 * NOAA ENCs and bake them.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <SD.h>
#include <esp_heap_caps.h>
#include "ChartFormat.h"
#include "ChartGeo.h"

// Memory budget. The point pool dominates at 8 bytes each.
//
// These are far larger than the first version's 4000/60000. A real NOAA HARBOUR
// cell (band 5) runs to many thousands of features - soundings alone are
// thousands of points, and each DEPARE polygon carries a long vertex ring - so
// the original budget would have rejected exactly the cells worth loading. At
// 20000 features and 400000 points this costs ~240 KB + ~3.1 MB of PSRAM, which
// fits alongside LVGL's triple frame buffers (~2.3 MB) in the 8 MB part.
#ifndef CHART_MAX_FEATURES
#define CHART_MAX_FEATURES 20000
#endif
// 200000, not 400000. The largest cell baked so far (a band-4 approach cell,
// 18 nm across) came to 83k points, so this is still better than 2x headroom -
// and halving it frees 1.6 MB for the raster tile cache, which buys far more
// than unused vector capacity does.
#ifndef CHART_MAX_POINTS
#define CHART_MAX_POINTS   200000
#endif

struct ChartCell {
  bool          loaded = false;
  char          name[24] = { 0 };
  ChartCellMeta meta;
  ChartFeature* features = nullptr;   // PSRAM
  ChartPoint*   points   = nullptr;   // PSRAM
};

inline ChartCell g_chartCell;
inline char      g_chartStatus[64] = "no chart loaded";
inline char      g_chartPath[64]   = "";     // full path of the loaded cell

// ── PSRAM pools ─────────────────────────────────────────────────────────────
// Allocated once and reused across cell loads, so panning across a cell
// boundary never fragments the heap. Internal RAM is committed to LVGL's draw
// buffers and the N2K task; neither may fail because the chart churned memory.
inline bool chartAlloc() {
  if (g_chartCell.features && g_chartCell.points) return true;
  g_chartCell.features = (ChartFeature*)heap_caps_malloc(
      sizeof(ChartFeature) * CHART_MAX_FEATURES, MALLOC_CAP_SPIRAM);
  g_chartCell.points = (ChartPoint*)heap_caps_malloc(
      sizeof(ChartPoint) * CHART_MAX_POINTS, MALLOC_CAP_SPIRAM);
  if (!g_chartCell.features || !g_chartCell.points) {
    Serial.println("[chart] PSRAM allocation failed - chart features disabled");
    if (g_chartCell.features) { heap_caps_free(g_chartCell.features); g_chartCell.features = nullptr; }
    if (g_chartCell.points)   { heap_caps_free(g_chartCell.points);   g_chartCell.points   = nullptr; }
    snprintf(g_chartStatus, sizeof(g_chartStatus), "no PSRAM for chart");
    return false;
  }
  Serial.printf("[chart] pools: %u features (%u KB), %u points (%u KB)\n",
                (unsigned)CHART_MAX_FEATURES,
                (unsigned)(sizeof(ChartFeature) * CHART_MAX_FEATURES / 1024),
                (unsigned)CHART_MAX_POINTS,
                (unsigned)(sizeof(ChartPoint) * CHART_MAX_POINTS / 1024));
  return true;
}

// ── SD stream adapter ───────────────────────────────────────────────────────
// Reads through a buffer rather than issuing one File::read per field. A cell
// is millions of small reads otherwise, each with VFS and FatFs overhead, and
// load time goes from seconds to minutes.
struct ChartSdStream {
  File&    f;
  uint8_t  buf[512];
  size_t   have = 0, pos = 0;

  explicit ChartSdStream(File& file) : f(file) {}

  bool read(void* dst, size_t n) {
    uint8_t* out = (uint8_t*)dst;
    while (n) {
      if (pos == have) {
        int got = f.read(buf, sizeof buf);
        if (got <= 0) return false;
        have = (size_t)got; pos = 0;
      }
      size_t take = have - pos;
      if (take > n) take = n;
      memcpy(out, buf + pos, take);
      pos += take; out += take; n -= take;
    }
    return true;
  }
};

inline bool chartLoadCell(const char* path) {
  if (!chartAlloc()) return false;

  File f = SD.open(path, FILE_READ);
  if (!f) {
    snprintf(g_chartStatus, sizeof(g_chartStatus), "cannot open %s", path);
    Serial.printf("[chart] %s\n", g_chartStatus);
    return false;
  }

  ChartSdStream s(f);
  ChartCellMeta meta;
  char err[64] = { 0 };
  uint32_t t0 = millis();
  bool ok = chartParse(s, g_chartCell.features, CHART_MAX_FEATURES,
                       g_chartCell.points, CHART_MAX_POINTS, meta, err, sizeof err);
  f.close();

  if (!ok) {
    // Leave any previously loaded cell intact rather than half-replacing it.
    snprintf(g_chartStatus, sizeof(g_chartStatus), "%s", err);
    Serial.printf("[chart] %s: %s\n", path, err);
    return false;
  }

  g_chartCell.meta   = meta;
  g_chartCell.loaded = true;
  snprintf(g_chartPath, sizeof(g_chartPath), "%s", path);
  { const char* base = strrchr(path, '/');
    snprintf(g_chartCell.name, sizeof(g_chartCell.name), "%s", base ? base + 1 : path); }

  snprintf(g_chartStatus, sizeof(g_chartStatus), "%s: %u feat, %u pts",
           g_chartCell.name, (unsigned)meta.featureCount, (unsigned)meta.pointCount);
  Serial.printf("[chart] loaded %s in %u ms\n", g_chartStatus,
                (unsigned)(millis() - t0));
  return true;
}

// Is a position inside the loaded cell? Lets the renderer say "no chart for
// this area" rather than drawing a coastline from three hundred miles away.
inline bool chartCellCovers(double lat, double lon) {
  return g_chartCell.loaded &&
         lat >= g_chartCell.meta.minLat && lat <= g_chartCell.meta.maxLat &&
         lon >= g_chartCell.meta.minLon && lon <= g_chartCell.meta.maxLon;
}

// Choose the BEST cell in /charts for this position: the one with the smallest
// coverage area that still contains it, i.e. the finest detail available here.
//
// "First one that covers" was wrong the moment a second cell existed. With both
// a harbour cell (4.5 nm across) and an approach cell (18 nm) loaded for the
// same anchorage, directory order decides which you get - and alphabetically
// US4 (approach) beats US5 (harbour), so you would always be handed the coarser
// chart while the detailed one sat unused on the card.
//
// Area rather than the NOAA band digit in the filename: it needs no naming
// convention, so a hand-made or renamed cell sorts correctly too.
//
// Only the 32-byte header of each candidate is read to get its bounding box;
// the winner alone is fully parsed.
inline bool chartHeaderBBox(const char* path, double& minLat, double& minLon,
                            double& maxLat, double& maxLon) {
  File f = SD.open(path, FILE_READ);
  if (!f) return false;
  uint8_t h[CHART_HDR_BYTES];
  bool ok = (f.read(h, sizeof h) == (int)sizeof h) &&
            memcmp(h, CHART_MAGIC, 4) == 0 &&
            chartLE16(h + 4) == CHART_VERSION;
  f.close();
  if (!ok) return false;
  minLat = chartI32ToDeg(chartLEi32(h + 8));
  minLon = chartI32ToDeg(chartLEi32(h + 12));
  maxLat = chartI32ToDeg(chartLEi32(h + 16));
  maxLon = chartI32ToDeg(chartLEi32(h + 20));
  return true;
}

inline bool chartAutoLoad(double lat, double lon) {
  File dir = SD.open("/charts");
  if (!dir) { snprintf(g_chartStatus, sizeof(g_chartStatus), "no /charts on card"); return false; }

  char best[64] = { 0 };
  char firstAny[64] = { 0 };
  double bestArea = 1e30;
  int seen = 0;

  while (true) {
    File e = dir.openNextFile();
    if (!e) break;
    const char* nm = e.name();
    size_t len = nm ? strlen(nm) : 0;
    // Skip macOS AppleDouble sidecars: copying to a FAT card leaves a
    // "._US5FL3MM.n2c" beside every file, and it matches a naive suffix test.
    bool isCell = len > 4 && strcmp(nm + len - 4, ".n2c") == 0 &&
                  !(len > 2 && nm[0] == '.' && nm[1] == '_');
    char path[64];
    if (nm && nm[0] == '/') snprintf(path, sizeof path, "%s", nm);
    else                    snprintf(path, sizeof path, "/charts/%s", nm ? nm : "");
    e.close();
    if (!isCell) continue;
    seen++;
    if (!firstAny[0]) snprintf(firstAny, sizeof firstAny, "%s", path);

    double a, o, b2, p;
    if (!chartHeaderBBox(path, a, o, b2, p)) continue;
    if (isnan(lat) || isnan(lon)) continue;                  // no fix: decide later
    if (lat < a || lat > b2 || lon < o || lon > p) continue;  // does not cover us

    double area = (b2 - a) * (p - o);
    if (area < bestArea) { bestArea = area; snprintf(best, sizeof best, "%s", path); }
  }
  dir.close();

  if (!seen) { snprintf(g_chartStatus, sizeof(g_chartStatus), "no cells in /charts"); return false; }

  if (best[0]) {
    if (strcmp(best, g_chartPath) == 0) return true;         // already the right one
    return chartLoadCell(best);
  }

  // Nothing covers this position. With no fix yet, load something so the tab is
  // not blank; the periodic check will correct it the moment GNSS settles.
  if (isnan(lat) || isnan(lon)) {
    if (g_chartCell.loaded) return true;
    return chartLoadCell(firstAny);
  }
  snprintf(g_chartStatus, sizeof(g_chartStatus), "no cell covers this position");
  return false;
}

// Called from the UI tick. The cell loaded at boot was chosen with no GNSS fix,
// so it is essentially arbitrary; and a boat that crosses a cell edge needs the
// next one without the skipper going to a menu. Both were real: the display
// booted on the harbour cell and then sat there reading "OUTSIDE this cell"
// once the fix arrived a few hundred metres west of its western limit.
//
// Runs on the LVGL thread so it cannot race the draw callback, and only every
// RELOAD_INTERVAL, because scanning headers and parsing a cell is SD I/O that
// briefly hitches the UI.
inline void chartAutoReload(double lat, double lon, uint32_t now) {
  static const uint32_t RELOAD_INTERVAL_MS = 15000;
  static uint32_t lastTry = 0;
  if (isnan(lat) || isnan(lon)) return;
  if (g_chartCell.loaded && chartCellCovers(lat, lon)) return;   // nothing to do
  if (lastTry && (uint32_t)(now - lastTry) < RELOAD_INTERVAL_MS) return;
  lastTry = now ? now : 1;
  chartAutoLoad(lat, lon);
}
