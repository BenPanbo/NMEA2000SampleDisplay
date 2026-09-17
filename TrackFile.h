/* ============================================================================
 * TrackFile.h  -  one file per trip on the microSD, and reading them back
 *
 * A track is written while a trip is open (TripStats.h decides when that is)
 * and closed when the trip ends. One file per trip, in /tracks.
 *
 * SURVIVING A POWER CUT IS THE DESIGN CONSTRAINT
 * ----------------------------------------------
 * A boat display loses power without warning - a battery switch, a blown fuse,
 * someone tidying the panel. The summary fields (point count, distance, fuel,
 * duration) are only known when the trip ENDS, so the natural design writes
 * them last, into a header patched on close. Do that naively and every
 * power-cut trip is unreadable: the header still says zero points.
 *
 * So the reader NEVER TRUSTS the header's point count. It derives the real
 * count from the file size, and uses the header only for the summary figures -
 * which are themselves shown as estimates when the count disagrees. A trip
 * interrupted by a power cut therefore still draws its full track; you just
 * lose the distance/fuel totals for that one leg, which are recoverable by
 * eye anyway.
 *
 * ── FILE FORMAT (.trk) ──────────────────────────────────────────────────────
 *
 *   Header, 32 bytes, little-endian:
 *     char   magic[4]      "N2KT"
 *     uint16 version       1
 *     uint16 flags         reserved
 *     uint32 startEpoch    wall clock at trip start, 0 if the clock was unset
 *     uint32 pointCount    patched on close; 0 means "derive from file size"
 *     uint32 durationSec
 *     float  distanceM
 *     float  fuelL
 *     uint32 reserved
 *
 *   Then pointCount records of 12 bytes:
 *     int32  lat, lon      degrees * 1e7, same scale as the chart cells
 *     uint16 dtSec         seconds since the previous point
 *     uint16 sogCms        cm/s, 0xFFFF = not available
 *
 * 12 bytes per point at one point every few seconds is about 9 KB per hour -
 * a season of cruising fits on any card.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <SD.h>
#include <esp_heap_caps.h>
#include "ChartData.h"      // ChartPoint, shared with the ENC renderer
#include "N2kLogger.h"     // g_sdReady, loggerNextName()
#include "TripStats.h"

#define TRK_HEADER_BYTES 32
#define TRK_POINT_BYTES  12
#define TRK_VERSION      1

// Cap on what one track can draw. A 10-hour passage logged every 3 s is 12000
// points; anything longer is decimated on load rather than refused, because a
// coarse track is still a useful track.
#ifndef TRACK_MAX_POINTS
#define TRACK_MAX_POINTS 8000
#endif

// ── recording ───────────────────────────────────────────────────────────────
inline File     g_trkFile;
inline bool     g_trkOpen      = false;
inline char     g_trkName[32]  = "";
inline uint32_t g_trkPoints    = 0;
inline uint32_t g_trkLastPtMs  = 0;
inline double   g_trkLastLat   = NAN, g_trkLastLon = NAN;

// Log a point at most this often, and only after this much movement. Looser
// than the on-screen breadcrumb (2 s / 5 m) because a stored track is read at
// passage scale, not docking scale.
static const uint32_t TRK_INTERVAL_MS = 3000;
static const double   TRK_MIN_MOVE_M  = 10.0;

inline void trkU16(uint8_t* p, uint16_t v) { p[0]=v&0xFF; p[1]=(v>>8)&0xFF; }
inline void trkU32(uint8_t* p, uint32_t v) {
  p[0]=v&0xFF; p[1]=(v>>8)&0xFF; p[2]=(v>>16)&0xFF; p[3]=(v>>24)&0xFF;
}
inline void trkI32(uint8_t* p, int32_t v)  { trkU32(p, (uint32_t)v); }
inline void trkF32(uint8_t* p, float v)    { uint32_t u; memcpy(&u,&v,4); trkU32(p,u); }
inline uint16_t trkRdU16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1]<<8)); }
inline uint32_t trkRdU32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
inline int32_t  trkRdI32(const uint8_t* p) { return (int32_t)trkRdU32(p); }
inline float    trkRdF32(const uint8_t* p) { uint32_t u=trkRdU32(p); float f; memcpy(&f,&u,4); return f; }

inline void trkWriteHeader(File& f, uint32_t startEpoch, uint32_t points,
                           uint32_t durationSec, float distanceM, float fuelL) {
  uint8_t h[TRK_HEADER_BYTES] = { 0 };
  h[0]='N'; h[1]='2'; h[2]='K'; h[3]='T';
  trkU16(h + 4, TRK_VERSION);
  trkU16(h + 6, 0);
  trkU32(h + 8,  startEpoch);
  trkU32(h + 12, points);
  trkU32(h + 16, durationSec);
  trkF32(h + 20, distanceM);
  trkF32(h + 24, fuelL);
  trkU32(h + 28, 0);
  f.write(h, sizeof h);
}

inline bool trackRecordStart(uint32_t startEpoch) {
  if (!g_sdReady || g_trkOpen) return g_trkOpen;
  loggerNextName("/tracks", "trk", g_trkName, sizeof g_trkName);
  g_trkFile = SD.open(g_trkName, FILE_WRITE);
  if (!g_trkFile) { Serial.printf("[trk] cannot create %s\n", g_trkName); return false; }
  trkWriteHeader(g_trkFile, startEpoch, 0, 0, 0, 0);   // placeholders, patched on close
  g_trkFile.flush();
  g_trkPoints   = 0;
  g_trkLastPtMs = 0;
  g_trkLastLat  = g_trkLastLon = NAN;
  g_trkOpen     = true;
  Serial.printf("[trk] recording -> %s\n", g_trkName);
  return true;
}

inline void trackRecordPoint(double lat, double lon, float sogMs, uint32_t nowMs) {
  if (!g_trkOpen || isnan(lat) || isnan(lon)) return;

  uint32_t dtMs = g_trkLastPtMs ? (uint32_t)(nowMs - g_trkLastPtMs) : TRK_INTERVAL_MS;
  if (g_trkLastPtMs && dtMs < TRK_INTERVAL_MS) return;
  if (!isnan(g_trkLastLat) &&
      geoDistanceM(g_trkLastLat, g_trkLastLon, lat, lon) < TRK_MIN_MOVE_M) return;

  uint8_t p[TRK_POINT_BYTES];
  trkI32(p + 0, (int32_t)llround(lat * 1e7));
  trkI32(p + 4, (int32_t)llround(lon * 1e7));
  trkU16(p + 8, (uint16_t)(dtMs / 1000 > 65534 ? 65534 : dtMs / 1000));
  trkU16(p + 10, isnan(sogMs) ? 0xFFFF
                              : (uint16_t)(sogMs * 100.0f > 65534.0f ? 65534 : sogMs * 100.0f));
  if (g_trkFile.write(p, sizeof p) != sizeof p) {
    Serial.println("[trk] point write failed - closing track");
    g_trkFile.close(); g_trkOpen = false;
    return;
  }
  g_trkPoints++;
  g_trkLastPtMs = nowMs ? nowMs : 1;
  g_trkLastLat = lat; g_trkLastLon = lon;

  // Flush periodically so a power cut costs seconds of track, not the lot.
  if (g_trkPoints % 20 == 0) g_trkFile.flush();
}

inline void trackRecordStop(const TripStats& t) {
  if (!g_trkOpen) return;
  g_trkFile.flush();
  // Patch the header now that the totals are known. If this never happens
  // (power cut), the reader falls back to the file size - see the file comment.
  if (g_trkFile.seek(0)) {
    trkWriteHeader(g_trkFile, t.startedEpoch, g_trkPoints, (uint32_t)t.underwaySec,
                   (float)t.distanceM, (float)t.fuelL);
  }
  g_trkFile.flush();
  g_trkFile.close();
  g_trkOpen = false;
  Serial.printf("[trk] closed %s: %u points, %.2f nm, %.1f L\n",
                g_trkName, (unsigned)g_trkPoints,
                t.distanceM / 1852.0, t.fuelL);
}

// ── the catalogue ───────────────────────────────────────────────────────────
#define TRACK_LIST_MAX 40

struct TrackInfo {
  char     path[40];
  uint32_t startEpoch  = 0;
  uint32_t pointCount  = 0;      // always the TRUE count, from file size
  uint32_t durationSec = 0;
  float    distanceM   = 0;
  float    fuelL       = 0;
  bool     complete    = false;  // header agreed with the file size
};

inline TrackInfo g_trackList[TRACK_LIST_MAX];
inline int       g_trackCount = 0;

inline bool trackReadInfo(const char* path, TrackInfo& out) {
  File f = SD.open(path, FILE_READ);
  if (!f) return false;
  uint8_t h[TRK_HEADER_BYTES];
  if (f.read(h, sizeof h) != (int)sizeof h ||
      h[0] != 'N' || h[1] != '2' || h[2] != 'K' || h[3] != 'T') { f.close(); return false; }

  uint32_t size = f.size();
  f.close();

  snprintf(out.path, sizeof out.path, "%s", path);
  out.startEpoch  = trkRdU32(h + 8);
  out.durationSec = trkRdU32(h + 16);
  out.distanceM   = trkRdF32(h + 20);
  out.fuelL       = trkRdF32(h + 24);

  // The truth about how many points exist is the file length, not the header.
  uint32_t fromSize = (size > TRK_HEADER_BYTES) ? (size - TRK_HEADER_BYTES) / TRK_POINT_BYTES : 0;
  uint32_t claimed  = trkRdU32(h + 12);
  out.pointCount = fromSize;
  out.complete   = (claimed == fromSize && claimed != 0);
  return true;
}

// Rebuild the in-memory catalogue from /tracks. Newest last, which is the
// order SD returns numbered names in.
inline int trackScan() {
  g_trackCount = 0;
  if (!g_sdReady) return 0;
  File dir = SD.open("/tracks");
  if (!dir) return 0;
  while (g_trackCount < TRACK_LIST_MAX) {
    File e = dir.openNextFile();
    if (!e) break;
    const char* nm = e.name();
    size_t len = nm ? strlen(nm) : 0;
    // Same AppleDouble filter as the chart loader: "._0002.trk" is macOS
    // metadata, not a track.
    bool isTrk = len > 4 && strcmp(nm + len - 4, ".trk") == 0 &&
                 !(len > 2 && nm[0] == '.' && nm[1] == '_');
    // SD.openNextFile() may hand back a bare name or a full path depending on
    // core version; normalise before opening it again.
    char full[48];
    if (nm && nm[0] == '/') snprintf(full, sizeof full, "%s", nm);
    else                    snprintf(full, sizeof full, "/tracks/%s", nm ? nm : "");
    e.close();
    if (!isTrk) continue;
    if (trackReadInfo(full, g_trackList[g_trackCount])) g_trackCount++;
  }
  dir.close();
  Serial.printf("[trk] catalogue: %d track(s)\n", g_trackCount);
  return g_trackCount;
}

// ── loading tracks for display ──────────────────────────────────────────────
// Up to TRACK_DISP_SLOTS trips can be overlaid on the chart at once - "where
// do I usually run this cut" is a question about several passes, not one.
// Each slot owns its own PSRAM buffer, allocated the first time the slot is
// used: six slots of 8000 points is 384 KB, which the 8 MB part absorbs, but
// only if it is actually asked for.
#define TRACK_DISP_SLOTS 6

struct TrackDisp {
  ChartPoint* pts = nullptr;      // PSRAM, allocated on first use
  uint32_t    n   = 0;            // 0 = slot empty
  TrackInfo   info;
};
inline TrackDisp g_trackDisp[TRACK_DISP_SLOTS];

// Which slot is showing this file, or -1.
inline int trackDisplaySlotOf(const char* path) {
  for (int i = 0; i < TRACK_DISP_SLOTS; i++)
    if (g_trackDisp[i].n && strcmp(g_trackDisp[i].info.path, path) == 0) return i;
  return -1;
}

inline int trackDisplayCount() {
  int c = 0;
  for (int i = 0; i < TRACK_DISP_SLOTS; i++) if (g_trackDisp[i].n) c++;
  return c;
}

inline void trackDisplayClear() {
  for (int i = 0; i < TRACK_DISP_SLOTS; i++) g_trackDisp[i].n = 0;
}

// Load a track into a free slot. Longer tracks are DECIMATED (every Nth point)
// to fit the buffer rather than truncated - a whole coarse passage is far more
// useful than the first two hours of a fine one. Returns false when the file
// cannot be read or every slot is taken.
inline bool trackDisplayLoad(const TrackInfo& info) {
  if (trackDisplaySlotOf(info.path) >= 0) return true;   // already up
  int slot = -1;
  for (int i = 0; i < TRACK_DISP_SLOTS && slot < 0; i++)
    if (g_trackDisp[i].n == 0) slot = i;
  if (slot < 0) return false;                            // all six in use
  TrackDisp& d = g_trackDisp[slot];

  if (!d.pts) {
    d.pts = (ChartPoint*)heap_caps_malloc(sizeof(ChartPoint) * TRACK_MAX_POINTS,
                                          MALLOC_CAP_SPIRAM);
    if (!d.pts) { Serial.println("[trk] no PSRAM for track display"); return false; }
  }

  File f = SD.open(info.path, FILE_READ);
  if (!f) { Serial.printf("[trk] cannot open %s\n", info.path); return false; }
  if (!f.seek(TRK_HEADER_BYTES)) { f.close(); return false; }

  uint32_t step = 1;
  if (info.pointCount > TRACK_MAX_POINTS)
    step = (info.pointCount + TRACK_MAX_POINTS - 1) / TRACK_MAX_POINTS;

  uint32_t n = 0, idx = 0;
  uint8_t p[TRK_POINT_BYTES];
  while (n < TRACK_MAX_POINTS && f.read(p, sizeof p) == (int)sizeof p) {
    if (idx++ % step == 0) {
      d.pts[n].lat = trkRdI32(p + 0);
      d.pts[n].lon = trkRdI32(p + 4);
      n++;
    }
  }
  f.close();
  d.info = info;
  d.n = n;
  Serial.printf("[trk] slot %d showing %s: %u of %u points (step %u)\n",
                slot, info.path, (unsigned)n, (unsigned)info.pointCount,
                (unsigned)step);
  return n > 0;
}

// Toggle a track: 1 = now shown, 0 = now hidden, -1 = no free slot.
inline int trackDisplayToggle(const TrackInfo& info) {
  int slot = trackDisplaySlotOf(info.path);
  if (slot >= 0) { g_trackDisp[slot].n = 0; return 0; }
  return trackDisplayLoad(info) ? 1 : -1;
}

// "17 Aug 14:32  12.4 nm" style summary for the browser list.
inline void trackLabel(const TrackInfo& t, char* out, size_t n, const UnitPrefs& u) {
  char when[24];
  if (t.startEpoch > 1600000000u) {
    time_t tt = (time_t)t.startEpoch; struct tm lt;
    if (localtime_r(&tt, &lt)) strftime(when, sizeof when, "%d %b %H:%M", &lt);
    else snprintf(when, sizeof when, "unknown time");
  } else {
    snprintf(when, sizeof when, "no clock");
  }
  char dur[16]; uFmtHM((float)t.durationSec, dur, sizeof dur);
  snprintf(out, n, "%s   %.1f %s   %s h%s", when,
           uDist(t.distanceM, u.dist), uDistLbl(u.dist), dur,
           t.complete ? "" : "   (interrupted)");
}
