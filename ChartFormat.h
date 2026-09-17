/* ============================================================================
 * ChartFormat.h  -  the .n2c baked-chart format, and a parser for it
 *
 * Pure C++: no Arduino, no SD, no LVGL. The device wraps this in ChartData.h
 * with an SD stream; the host tests wrap it with a stdio stream and read a file
 * the Python converter wrote. That is the whole reason this file is split out -
 * it lets the EXACT parser that runs on the boat be tested on a laptop against
 * the EXACT bytes the converter emits, which is the only part of the chart
 * pipeline that can be verified without GDAL and a card reader.
 *
 * WHY A BAKED FORMAT AT ALL
 * -------------------------
 * NOAA ENCs are S-57: ISO/IEC 8211 records, a catalogue of hundreds of object
 * classes, spatial primitives stitched by pointer, and sequenced update cells
 * that must be applied over the base cell before the data is even correct. That
 * is a desktop job. GDAL does it in one pass; the ESP32 then reads flat records
 * and draws lines. (There is no raster fallback either - NOAA has finished
 * sunsetting its RNC products.)
 *
 * ── FILE FORMAT v2 (.n2c, one file per baked cell) ──────────────────────────
 *
 *   Header, 32 bytes, little-endian:
 *     char   magic[4]      "N2KC"
 *     uint16 version       2
 *     uint16 flags         reserved, 0
 *     int32  minLat, minLon, maxLat, maxLon   bounding box, degrees * 1e7
 *     uint32 featureCount
 *     uint32 reserved
 *
 *   Then featureCount records, each 10 bytes plus its points:
 *     uint8  type          ChartFeatureType
 *     uint8  flags         bit0 = closed ring (polygon); bits 1-7 reserved
 *     int16  attr          type-dependent, see ChartFeatureType
 *     uint32 scaleMin      SCAMIN as a scale DENOMINATOR; 0 = always draw
 *     uint16 pointCount
 *     pointCount * { int32 lat, int32 lon }   degrees * 1e7
 *
 * WHAT CHANGED IN v2, AND WHY IT HAD TO
 * -------------------------------------
 * v1 had no scaleMin. S-57 gives nearly every object a SCAMIN attribute: the
 * scale beyond which it must not be drawn. Ignore it and a harbour cell renders
 * every buoy, beacon and sounding in the port when you zoom out to a 30 nm
 * passage view - simultaneously far too slow and completely illegible. SCAMIN
 * is not decoration, it is what makes a vector chart readable at range, so it
 * belongs in the record rather than being re-derived on the device.
 *
 * Degrees * 1e7 gives ~1.1 cm resolution, fits int32 with room to spare, and is
 * how S-57 itself stores coordinates. Absolute coordinates rather than deltas:
 * a corrupt record then cannot drag every subsequent point out of position,
 * which matters for a card living on a boat.
 *
 * Features are written PRE-SORTED by type so the renderer paints back-to-front
 * (depth areas, contours, coastline, then aids) in one linear pass.
 * ============================================================================ */
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Draw order is the enum order: lower values are painted first (underneath).
enum ChartFeatureType : uint8_t {
  CF_DEPTH_AREA    = 0,   // attr = depth at the shallow edge of the band, decimetres
  CF_DEPTH_CONTOUR = 1,   // attr = contour depth, decimetres
  CF_LAND_AREA     = 2,   // attr unused
  CF_COASTLINE     = 3,   // attr unused
  CF_SOUNDING      = 4,   // single point; attr = depth, decimetres
  CF_BUOY          = 5,   // single point; attr = category code
  CF_BEACON        = 6,   // single point; attr = category code
  CF_LIGHT         = 7,   // single point; attr = light characteristic code
  CF_OBSTRUCTION   = 8,   // attr = depth over it, decimetres; -1 = unknown/awash
  CF_TYPE_COUNT
};

#define CHART_MAGIC      "N2KC"
#define CHART_VERSION    2
#define CHART_HDR_BYTES  32
#define CHART_FEAT_BYTES 10

struct ChartPoint { int32_t lat, lon; };            // degrees * 1e7

struct ChartFeature {
  uint8_t  type;
  uint8_t  flags;
  int16_t  attr;
  uint32_t scaleMin;         // 0 = draw at every zoom
  uint16_t pointCount;
  uint32_t pointOffset;      // index into the point pool (not stored in the file)
};

struct ChartCellMeta {
  double   minLat = 0, minLon = 0, maxLat = 0, maxLon = 0;
  uint32_t featureCount = 0;
  uint32_t pointCount   = 0;
};

inline bool chartFeatureIsClosed(const ChartFeature& f) { return (f.flags & 0x01) != 0; }
inline double chartI32ToDeg(int32_t v) { return (double)v * 1e-7; }

// ── little-endian readers ───────────────────────────────────────────────────
// Explicit byte assembly rather than casting a struct over the buffer: the file
// is little-endian by definition regardless of the CPU, and the records are not
// naturally aligned (1+1+2+4+2, then 8-byte points).
inline uint16_t chartLE16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t chartLE32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline int16_t  chartLEi16(const uint8_t* p) { return (int16_t)chartLE16(p); }
inline int32_t  chartLEi32(const uint8_t* p) { return (int32_t)chartLE32(p); }

// ── the parser ──────────────────────────────────────────────────────────────
// `Stream` needs one method:  bool read(void* dst, size_t n)  returning false
// on short read. Callers supply the pools; nothing is allocated here.
//
// Fails cleanly and completely. A truncated or corrupt cell must not
// half-load: a chart showing half a coastline is more dangerous than one
// showing none, because the missing half looks like open water.
template <typename Stream>
bool chartParse(Stream& s,
                ChartFeature* feats, uint32_t maxFeats,
                ChartPoint* pts, uint32_t maxPts,
                ChartCellMeta& meta, char* err, size_t errN) {
  auto fail = [&](const char* m) { if (err && errN) snprintf(err, errN, "%s", m); return false; };

  uint8_t h[CHART_HDR_BYTES];
  if (!s.read(h, sizeof h))                  return fail("truncated header");
  if (memcmp(h, CHART_MAGIC, 4) != 0)        return fail("bad magic");
  uint16_t version = chartLE16(h + 4);
  if (version != CHART_VERSION) {
    if (err && errN) snprintf(err, errN, "unsupported version %u", (unsigned)version);
    return false;
  }

  meta.minLat = chartI32ToDeg(chartLEi32(h + 8));
  meta.minLon = chartI32ToDeg(chartLEi32(h + 12));
  meta.maxLat = chartI32ToDeg(chartLEi32(h + 16));
  meta.maxLon = chartI32ToDeg(chartLEi32(h + 20));
  uint32_t featCount = chartLE32(h + 24);

  if (featCount > maxFeats) {
    if (err && errN)
      snprintf(err, errN, "cell too big: %u features (limit %u)",
               (unsigned)featCount, (unsigned)maxFeats);
    return false;
  }

  uint32_t nPts = 0;
  for (uint32_t i = 0; i < featCount; i++) {
    uint8_t fh[CHART_FEAT_BYTES];
    if (!s.read(fh, sizeof fh)) return fail("truncated feature header");

    ChartFeature& f = feats[i];
    f.type        = fh[0];
    f.flags       = fh[1];
    f.attr        = chartLEi16(fh + 2);
    f.scaleMin    = chartLE32(fh + 4);
    f.pointCount  = chartLE16(fh + 8);
    f.pointOffset = nPts;

    if ((uint32_t)f.pointCount + nPts > maxPts) {
      if (err && errN)
        snprintf(err, errN, "point pool full at feature %u (limit %u)",
                 (unsigned)i, (unsigned)maxPts);
      return false;
    }
    for (uint16_t k = 0; k < f.pointCount; k++) {
      uint8_t pb[8];
      if (!s.read(pb, sizeof pb)) return fail("truncated point data");
      pts[nPts].lat = chartLEi32(pb + 0);
      pts[nPts].lon = chartLEi32(pb + 4);
      nPts++;
    }
  }

  meta.featureCount = featCount;
  meta.pointCount   = nPts;
  if (err && errN) err[0] = 0;
  return true;
}

// Is this feature too fine to draw at the current display scale? SCAMIN is a
// scale DENOMINATOR, so a bigger number means "visible when further zoomed out".
// Skip when the current denominator exceeds it - i.e. we are zoomed out past
// the point where the chart's own producer said this object should show.
inline bool chartFeatureTooFine(const ChartFeature& f, double scaleDenom) {
  return f.scaleMin != 0 && scaleDenom > (double)f.scaleMin;
}
