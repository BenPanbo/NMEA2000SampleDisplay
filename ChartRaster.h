/* ============================================================================
 * ChartRaster.h  -  NOAA raster chart tiles: cache and blit
 *
 * The vector ENC view draws thousands of line segments per redraw and, because
 * LVGL's polygon fill is convex-only (see lv_draw_sw_polygon.c), it cannot fill
 * a coastline or a depth area without a scanline rasteriser of our own. So it
 * looks like contours, and making it look like a chart would cost more CPU than
 * the S3 has.
 *
 * Raster tiles invert that. All the cartography - fills, symbols, soundings,
 * labels - is rendered once on a desktop by NOAA's own chart service, and the
 * device does nothing but copy pixels. It is BOTH better looking and cheaper
 * than the vector path, which is the unusual case where there is no trade.
 *
 * Tiles are stored as raw little-endian RGB565, exactly LVGL's pixel format on
 * this panel, so a tile goes from the card to the screen with no decode step.
 * See tools/noaa_tiles.py.
 *
 * TWO LIMITS, STATED UP FRONT
 * ---------------------------
 * 1. ZOOM IS A LADDER, NOT CONTINUOUS, AND STOPS AT ABOUT 3.2 nm ACROSS.
 *    Tiles are snapped to draw 1:1 because LVGL only blits fast when the zoom
 *    factor is exactly LV_IMG_ZOOM_NONE; anything else inverse-maps every
 *    output pixel. Rotation unavoidably uses that slower path, but bounded by
 *    the viewport rather than by upscaled tiles.
 *
 * 2. DETAIL STOPS AT ABOUT 8.5 m/PIXEL. NOAA's cache holds nothing deeper than
 *    standard zoom 14. Zoom past that and the tiles simply scale up and go
 *    soft. This is exactly why the vector view is kept: it still has full
 *    precision at docking zoom, and it is what the depth alarm reads.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <SD.h>
#include <esp_heap_caps.h>
#include <lvgl.h>
#include "ChartGeo.h"

#define RT_TILE_PX    256
#define RT_TILE_BYTES (RT_TILE_PX * RT_TILE_PX * 2)
#define RT_MIN_ZOOM   6
#define RT_MAX_ZOOM   14        // NOAA caches nothing deeper

// One screenful at 800x400 is 4x2 tiles, plus a row and column of edges as the
// boat moves: 12 covers it, 16 gives slack when panning. 16 x 128 KB = 2 MB.
#ifndef RT_CACHE_TILES
#define RT_CACHE_TILES 16
#endif

struct RasterTile {
  int      z = -1, x = -1, y = -1;
  uint32_t lastUseMs = 0;
  bool     present = false;      // false = no data on the card for this tile
  uint8_t* px = nullptr;         // PSRAM, RT_TILE_BYTES
};

inline RasterTile g_rtCache[RT_CACHE_TILES];
inline bool       g_rtReady   = false;
inline bool       g_rasterOn  = false;     // is the raster view selected?
inline uint32_t   g_rtHits = 0, g_rtLoads = 0, g_rtMissing = 0;

// Which zoom levels are actually present in /tiles, as a bitmask over z.
//
// The ladder spans z6..z14, but a card only holds what was downloaded. Offering
// a level with no tiles produces a correct-looking scale label over an empty
// black plot, which reads as a bug in the chart rather than as missing data —
// that is exactly what happened after a 12 nm z11-z14 download: zooming past
// 25 nm asked for z10 and drew nothing.
inline uint32_t g_rtLevels = 0;
// What the last redraw asked for and what it got. A blank plot has two very
// different causes - no card, or no tiles downloaded at this zoom - and both
// look identical unless the display says which.
inline int      g_rtWantLast = 0, g_rtDrawnLast = 0, g_rtZoomLast = 0;
inline int      g_rtMinLevel = RT_MIN_ZOOM, g_rtMaxLevel = RT_MAX_ZOOM;

inline bool rtHasLevel(int z) {
  return z >= 0 && z < 32 && (g_rtLevels & (1u << z)) != 0;
}

// ── web-mercator tile maths ─────────────────────────────────────────────────
// Standard slippy scheme, which is what the service uses once its LOD offset is
// accounted for (tools/noaa_tiles.py does that; on the device we only ever deal
// in standard zoom).
inline double rtTileX(double lonDeg, int z) {
  return (lonDeg + 180.0) / 360.0 * (double)(1 << z);
}
inline double rtTileY(double latDeg, int z) {
  if (latDeg >  GEO_LAT_LIMIT) latDeg =  GEO_LAT_LIMIT;
  if (latDeg < -GEO_LAT_LIMIT) latDeg = -GEO_LAT_LIMIT;
  double s = sin(latDeg * GEO_D2R);
  return (0.5 - log((1 + s) / (1 - s)) / (4 * M_PI)) * (double)(1 << z);
}
inline double rtLonOfTileX(double tx, int z) {
  return tx / (double)(1 << z) * 360.0 - 180.0;
}
inline double rtLatOfTileY(double ty, int z) {
  double n = M_PI - 2.0 * M_PI * ty / (double)(1 << z);
  return GEO_R2D * atan(0.5 * (exp(n) - exp(-n)));
}

// Ground resolution, metres per pixel, at a zoom and latitude.
inline double rtMetresPerPx(int z, double latDeg) {
  return 156543.03392804097 * cos(latDeg * GEO_D2R) / (double)(1 << z);
}

// The view range at which tiles land EXACTLY 1:1 for this viewport width.
//
// This matters far more than it looks. LVGL blits an image with a fast path
// only when zoom == LV_IMG_ZOOM_NONE; any other factor goes through the
// transform path, which inverse-maps and samples every OUTPUT pixel. The first
// version picked the finest zoom whose pixels were no FINER than the screen's,
// which always meant upscaling: at 1 nm it drew four tiles at 815 px each and
// pushed 2.7 million pixels through that slow path per redraw, against 0.24
// million for a straight viewport-sized blit. That is what made the tab - and
// with it the whole LVGL thread, and therefore touch - crawl.
inline double rtRangeNmForZoom(const ChartView& v, int z) {
  double lonSpan = (double)v.w * (2.0 * M_PI) /
                   ((double)RT_TILE_PX * (double)(1 << z));
  return lonSpan * GEO_R_EARTH_M * cos(v.centerLat * GEO_D2R) / 1852.0;
}

// Nearest tile zoom to a requested range, compared in log space so "nearest"
// means nearest by ratio rather than by absolute nautical miles - the levels
// are a power-of-two ladder, so 4 nm is equidistant from 3.2 and 6.4 only on a
// log scale.
inline int rtZoomForRange(const ChartView& v, double rangeNm) {
  int best = -1;
  double bestErr = 1e30;
  // Only levels the card actually holds. Before the directory has been scanned
  // g_rtLevels is 0 and this falls back to the full ladder, which is right for
  // the brief window before rasterInit() runs.
  for (int z = RT_MIN_ZOOM; z <= RT_MAX_ZOOM; z++) {
    if (g_rtLevels && !rtHasLevel(z)) continue;
    double r = rtRangeNmForZoom(v, z);
    if (r <= 0) continue;
    double err = fabs(log(r / rangeNm));
    if (err < bestErr) { bestErr = err; best = z; }
  }
  return best < 0 ? RT_MAX_ZOOM : best;
}

// The range limits the card can actually serve, so the zoom buttons can stop at
// the edge of the data instead of walking off it into a black screen.
inline double rtWidestRangeNm(const ChartView& v) {
  return rtRangeNmForZoom(v, g_rtMinLevel);
}
inline double rtClosestRangeNm(const ChartView& v) {
  return rtRangeNmForZoom(v, g_rtMaxLevel);
}

inline int rtBestZoom(const ChartView& v) {
  return rtZoomForRange(v, chartRangeNm(v));
}

// ── cache ───────────────────────────────────────────────────────────────────
inline bool rasterInit() {
  if (g_rtReady) return true;
  for (int i = 0; i < RT_CACHE_TILES; i++) {
    g_rtCache[i].px = (uint8_t*)heap_caps_malloc(RT_TILE_BYTES, MALLOC_CAP_SPIRAM);
    if (!g_rtCache[i].px) {
      Serial.printf("[raster] PSRAM exhausted after %d tiles - raster view disabled\n", i);
      for (int k = 0; k < i; k++) { heap_caps_free(g_rtCache[k].px); g_rtCache[k].px = nullptr; }
      return false;
    }
  }
  g_rtReady = true;
  Serial.printf("[raster] tile cache: %d x %d KB = %d KB PSRAM\n",
                RT_CACHE_TILES, RT_TILE_BYTES / 1024,
                RT_CACHE_TILES * RT_TILE_BYTES / 1024);
  return true;
}

// Learn which zoom levels the card holds by looking for /tiles/<z>. One stat
// per level, done once, rather than discovering emptiness a tile at a time.
inline void rasterScanLevels() {
  g_rtLevels = 0;
  g_rtMinLevel = RT_MAX_ZOOM;
  g_rtMaxLevel = RT_MIN_ZOOM;
  for (int z = RT_MIN_ZOOM; z <= RT_MAX_ZOOM; z++) {
    char p[24];
    snprintf(p, sizeof p, "/tiles/%d", z);
    File d = SD.open(p);
    if (!d) continue;
    bool isDir = d.isDirectory();
    d.close();
    if (!isDir) continue;
    g_rtLevels |= (1u << z);
    if (z < g_rtMinLevel) g_rtMinLevel = z;
    if (z > g_rtMaxLevel) g_rtMaxLevel = z;
  }
  if (!g_rtLevels) {
    g_rtMinLevel = RT_MIN_ZOOM; g_rtMaxLevel = RT_MAX_ZOOM;
    Serial.println("[raster] no /tiles/<z> directories found");
  } else {
    Serial.printf("[raster] tile levels z%d..z%d present\n", g_rtMinLevel, g_rtMaxLevel);
  }
}

// Fetch a tile, from cache or card. Returns nullptr when the card has no tile
// there - which is normal, not an error: NOAA's cache is sparse and the
// downloader skips what does not exist.
inline const uint8_t* rasterTile(int z, int x, int y, uint32_t now) {
  if (!g_rtReady) return nullptr;
  if (x < 0 || y < 0 || x >= (1 << z) || y >= (1 << z)) return nullptr;

  int lru = 0;
  for (int i = 0; i < RT_CACHE_TILES; i++) {
    RasterTile& t = g_rtCache[i];
    if (t.z == z && t.x == x && t.y == y) {
      t.lastUseMs = now;
      g_rtHits++;
      return t.present ? t.px : nullptr;   // negative results are cached too
    }
    if ((uint32_t)(now - t.lastUseMs) > (uint32_t)(now - g_rtCache[lru].lastUseMs))
      lru = i;
  }

  // Evict the least recently used and load into it.
  RasterTile& t = g_rtCache[lru];
  char path[48];
  snprintf(path, sizeof path, "/tiles/%d/%d/%d.565", z, x, y);
  t.z = z; t.x = x; t.y = y; t.lastUseMs = now; t.present = false;

  File f = SD.open(path, FILE_READ);
  if (!f) { g_rtMissing++; return nullptr; }
  // A short or oversized file is corruption, not a tile; refuse it rather than
  // blitting whatever happens to be in the buffer.
  if (f.size() != RT_TILE_BYTES) {
    Serial.printf("[raster] %s is %u bytes, expected %d\n",
                  path, (unsigned)f.size(), RT_TILE_BYTES);
    f.close(); g_rtMissing++; return nullptr;
  }
  int got = f.read(t.px, RT_TILE_BYTES);
  f.close();
  if (got != RT_TILE_BYTES) { g_rtMissing++; return nullptr; }

  t.present = true;
  g_rtLoads++;
  return t.px;
}

// Drop everything, e.g. after the card is swapped.
inline void rasterFlushCache() {
  for (int i = 0; i < RT_CACHE_TILES; i++) { g_rtCache[i].z = -1; g_rtCache[i].present = false; }
}

// ── drawing ─────────────────────────────────────────────────────────────────
// Blits every tile intersecting the viewport. Called from the chart's
// DRAW_MAIN handler before anything else, so own ship, AIS and the track all
// paint on top.
inline void rasterDraw(lv_draw_ctx_t* ctx, const lv_area_t* area,
                       const ChartView& v, uint32_t now) {
  if (!g_rtReady) return;

  const int z = rtBestZoom(v);
  const lv_coord_t ox = area->x1, oy = area->y1;
  g_rtZoomLast = z;
  g_rtWantLast = g_rtDrawnLast = 0;

  // Tile range covering the viewport. All FOUR corners, because once the view
  // is rotated the two-corner shortcut no longer bounds what is on screen and
  // tiles go missing from the leading edges.
  double minLat = 90, maxLat = -90, minLon = 180, maxLon = -180;
  { const float cx[4] = { 0, (float)v.w, 0, (float)v.w };
    const float cy[4] = { 0, 0, (float)v.h, (float)v.h };
    for (int i = 0; i < 4; i++) {
      double la, lo;
      screenToGeo(v, cx[i], cy[i], la, lo);
      if (la < minLat) minLat = la;
      if (la > maxLat) maxLat = la;
      if (lo < minLon) minLon = lo;
      if (lo > maxLon) maxLon = lo;
    } }

  int tx0 = (int)floor(rtTileX(minLon, z));
  int tx1 = (int)floor(rtTileX(maxLon, z));
  int ty0 = (int)floor(rtTileY(maxLat, z));
  int ty1 = (int)floor(rtTileY(minLat, z));

  // Backstop: a wild fix could otherwise ask for thousands of tiles.
  const int MAX_SPAN = 6;
  if (tx1 - tx0 > MAX_SPAN) tx1 = tx0 + MAX_SPAN;
  if (ty1 - ty0 > MAX_SPAN) ty1 = ty0 + MAX_SPAN;

  static lv_img_dsc_t dsc;
  dsc.header.always_zero = 0;
  dsc.header.w  = RT_TILE_PX;
  dsc.header.h  = RT_TILE_PX;
  dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
  dsc.data_size = RT_TILE_BYTES;

  lv_draw_img_dsc_t idsc;
  lv_draw_img_dsc_init(&idsc);
  idsc.antialias = 0;                 // nearest-neighbour: sharper and faster
  idsc.pivot.x = 0;                   // transform about the top-left, so a
  idsc.pivot.y = 0;                   // rotated mosaic stays rigid

  double tilePxExact = v.pxPerMerc * (2.0 * M_PI) / (double)(1 << z);
  int tilePx = (int)lround(tilePxExact);
  if (tilePx < 8 || tilePx > 4096) return;      // nonsense scale: draw nothing
  idsc.zoom = (uint16_t)tilePx;                 // 256 == 1:1 == the fast path

  // Rotating the mosaic about the view centre is the same operation as placing
  // each tile at its rotated position and spinning it about its own top-left by
  // the same angle.
  const bool rotated = (v.rotationRad != 0.0f);
  double rotC = 1.0, rotS = 0.0;
  if (rotated) {
    float deg = v.rotationRad * (float)GEO_R2D * 10.0f;   // LVGL uses 0.1 degrees
    int a = (int)lroundf(deg) % 3600;
    if (a < 0) a += 3600;
    idsc.angle = (int16_t)a;
    rotC = cos(v.rotationRad);
    rotS = sin(v.rotationRad);

    // Draw each tile ONE PIXEL larger so neighbours overlap instead of risking
    // a gap. Rounding each tile's position to a whole pixel leaves up to half a
    // pixel of error against its neighbour, and a gap shows the background
    // through as a bright seam, whereas an overlap is invisible - the shared
    // pixel is the same chart either way. Costs nothing here because rotation
    // is already on the transform path.
    idsc.zoom = (uint16_t)(tilePx + 1);
  }

  // ONE anchor, and every other tile placed at an exact offset from it. The
  // offsets are rotated by the same angle, so the lattice stays rigid whether
  // or not the view is turned. Projecting each tile independently and rounding
  // it independently was what produced the shimmering seams: neighbouring tiles
  // rounded in different directions and the boundary flickered as the view
  // moved.
  float rx, ry;
  geoToScreen(v, rtLatOfTileY(ty0, z), rtLonOfTileX(tx0, z), rx, ry);
  const int baseX = ox + (int)lroundf(rx);
  const int baseY = oy + (int)lroundf(ry);

  for (int tx = tx0; tx <= tx1; tx++) {
    for (int ty = ty0; ty <= ty1; ty++) {
      g_rtWantLast++;
      const uint8_t* px = rasterTile(z, tx, ty, now);
      if (!px) continue;              // no data here: leave the background
      g_rtDrawnLast++;

      const double offx = (double)(tx - tx0) * (double)tilePx;
      const double offy = (double)(ty - ty0) * (double)tilePx;
      int px0, py0;
      if (rotated) {
        px0 = baseX + (int)lround(offx * rotC - offy * rotS);
        py0 = baseY + (int)lround(offx * rotS + offy * rotC);
      } else {
        px0 = baseX + (int)offx;
        py0 = baseY + (int)offy;
      }

      dsc.data = px;

      // coords must describe the image at its NATURAL size - LVGL reads
      // lv_area_get_width(coords) as the SOURCE stride and applies zoom itself.
      // Passing the already-scaled rectangle told it a 256-pixel buffer was
      // ~96 pixels wide, so every row was read at the wrong offset and the
      // tiles came out as horizontal streaks of colour.
      lv_area_t coords;
      coords.x1 = (lv_coord_t)px0;
      coords.y1 = (lv_coord_t)py0;
      coords.x2 = coords.x1 + RT_TILE_PX - 1;
      coords.y2 = coords.y1 + RT_TILE_PX - 1;

      lv_draw_img(ctx, &idsc, &coords, &dsc);
    }
  }
}

inline void rasterStatus(char* out, size_t n) {
  if (!g_rtReady)  { snprintf(out, n, "raster off"); return; }
  if (!g_rtLevels) { snprintf(out, n, "no /tiles on card"); return; }
  if (g_rtWantLast > 0 && g_rtDrawnLast == 0) {
    // Name the likely cause rather than leaving a black rectangle to interpret.
    if (!rtHasLevel(g_rtZoomLast))
      snprintf(out, n, "z%d not downloaded\n(have z%d-z%d)",
               g_rtZoomLast, g_rtMinLevel, g_rtMaxLevel);
    else
      snprintf(out, n, "z%d: no tiles here\ncard out, or outside coverage",
               g_rtZoomLast);
    return;
  }
  snprintf(out, n, "z%d  %d/%d tiles", g_rtZoomLast, g_rtDrawnLast, g_rtWantLast);
}

// Re-read the card's tile levels. Called when a redraw comes up empty, so a
// card that was pulled and put back recovers without a reboot.
inline void rasterRescanIfEmpty(uint32_t now) {
  static uint32_t lastScan = 0;
  if (g_rtWantLast == 0 || g_rtDrawnLast > 0) return;
  if (lastScan && (uint32_t)(now - lastScan) < 5000) return;
  lastScan = now ? now : 1;
  rasterFlushCache();
  rasterScanLevels();
}
