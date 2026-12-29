/* ============================================================================
 * Recorder.h  -  capture every bus frame to flash, with write-behind
 *
 * Frames arrive on the CAN rx task (and, when the raw link transmits, on the
 * link task). Each is encoded to a 16-byte record and dropped into a 1 MB
 * PSRAM ring; a writer task on the other core drains the ring into the file
 * in 8-16 KB chunks. LittleFS block allocation and garbage collection can
 * stall a write for tens of milliseconds; the ring absorbs that so the rx
 * task never blocks and the driver queue never overflows.
 *
 * Stats kept live for the web UI: frame rate, bytes, unique source addresses,
 * unique PGNs, a protocol guess (N2K vs J1939 by PGN range), write rate and
 * the estimated time until the flash is full. Recording auto-stops shortly
 * before that so the file is always closed cleanly with its metadata written.
 * ============================================================================ */
#pragma once
#include <atomic>
#include "GwConfig.h"
#include "GwSettings.h"
#include "CanBus.h"
#include "Storage.h"
#include "TripStats.h"      // nextHourEpoch()
#include "Cloud.h"

struct RecStats {
  volatile bool active = false;
  volatile bool stopping = false;
  char     name[48] = "";
  uint32_t frames = 0, drops = 0, fpsWin = 0, fps = 0;
  uint64_t bytes = 0;
  int64_t  startUs = 0, lastFrameUs = 0;
  uint32_t srcCount = 0, pgnCount = 0, stdFrames = 0;
  int32_t  n2k = 0, j1939 = 0;
  float    rateBps = 0;
  uint32_t remainingS = 0;
  uint64_t bytesAtTick = 0;
  char     proto[12] = "?";
  char     lastError[48] = "";
  bool     cloud = false;          // spooling chunk files for the repository instead of one local file
  uint32_t chunkIdx = 0;
  size_t   chunkBytes = 0;
  bool     autoTrip = false;       // started by the underway detector: written in parts
  char     stem[32] = "";          // trip name without the part number
  uint32_t part = 0;
  int64_t  segStartUs = 0;
  uint32_t segEndEpoch = 0;        // wall-clock top of hour this part closes at; 0 = clock unset
  // How the last recording ended. lastError is wiped by the next start, which
  // is how a trip that died under way left no trace of why; this is not.
  volatile bool userStop = false;  // Stop was pressed (as opposed to: the recorder gave up)
  char     stopWhy[32] = "";       // reason handed to recStop()
  char     endName[48] = "";
  char     endWhy[48]  = "";
  uint32_t endUptimeS  = 0;
  uint32_t endFrames   = 0;
  bool     endError    = false;    // it ended on a fault, not on request
};
inline RecStats g_rec;

static uint8_t*              s_recRing = nullptr;
static std::atomic<uint32_t> s_recHead{0}, s_recTail{0};   // monotonically increasing byte indices
static portMUX_TYPE          s_recMux = portMUX_INITIALIZER_UNLOCKED;
static File                  s_recFile;
static uint8_t               s_srcSeen[32];
static uint32_t              s_pgnTable[512];                // open addressing, value = pgn + 1
static uint32_t              s_pgnFill = 0;

static void recNotePgn(uint32_t pgn) {
  if (s_pgnFill >= 400) return;
  uint32_t h = (pgn * 2654435761u) >> 23;
  for (int i = 0; i < 16; i++) {
    uint32_t& slot = s_pgnTable[(h + i) & 511];
    if (slot == pgn + 1) return;
    if (slot == 0) { slot = pgn + 1; s_pgnFill++; g_rec.pgnCount = s_pgnFill; return; }
  }
}

// Called from the CAN hooks. Cheap and lock-light: encode, copy 16 bytes.
inline void recPush(const CanFrame& f) {
  if (!g_rec.active) return;
  uint32_t tMs = (uint32_t)((f.tUs - g_rec.startUs) / 1000);
  uint8_t rec[16];
  logRecEncode(rec, tMs, f.id, f.ext, f.dlc, f.data);

  portENTER_CRITICAL(&s_recMux);
  uint32_t head = s_recHead.load(std::memory_order_relaxed);
  uint32_t used = head - s_recTail.load(std::memory_order_acquire);
  if (used + 16 > REC_RING_BYTES) {
    portEXIT_CRITICAL(&s_recMux);
    g_rec.drops++;
    return;
  }
  memcpy(s_recRing + (head & (REC_RING_BYTES - 1)), rec, 16);   // capacity is a multiple of 16: never straddles
  s_recHead.store(head + 16, std::memory_order_release);
  portEXIT_CRITICAL(&s_recMux);

  g_rec.frames++;
  g_rec.fpsWin++;
  g_rec.lastFrameUs = f.tUs;
  if (f.ext) {
    uint8_t src = f.id & 0xFF;
    if (!(s_srcSeen[src >> 3] & (1 << (src & 7)))) { s_srcSeen[src >> 3] |= (1 << (src & 7)); g_rec.srcCount++; }
    recNotePgn(pgnOfId(f.id));
    int c = protoClass(f.id, true);
    if (c > 0) g_rec.n2k++; else if (c < 0) g_rec.j1939++;
  } else {
    g_rec.stdFrames++;
  }
}

// Free space for a trip by dropping uploaded parts; unuploaded ones only if allowed.
static void tripMakeRoom(uint64_t need) {
  for (int i = 0; i < 40; i++) {
    uint64_t fr;
    if (!fsFreeKnown(fr) || fr >= need) return;        // never delete on a reading the card did not give
    char name[48];
    bool found = tripOldest(true, name, sizeof(name)) > 0;
    if (!found && g_settings.autoOverwrite) found = tripOldest(false, name, sizeof(name)) > 0;
    if (!found || (!strcmp(name, g_cloud.file) && !strcmp(g_cloud.state, "uploading"))) return;
    Serial.printf("[rec] making room: removing %s\n", name);
    storageDelete(name);
  }
}

// Sidecar for the trip part just closed; an empty part is removed instead.
static void tripClosePart(int64_t endUs) {
  uint32_t frames = g_rec.chunkBytes >= 16 ? (g_rec.chunkBytes - 16) / 16 : 0;
  if (!frames) { storageDelete(g_rec.name); return; }
  LogMeta m;
  m.frames = frames;
  m.durationMs = endUs > g_rec.segStartUs ? (uint32_t)((endUs - g_rec.segStartUs) / 1000) : 0;
  strlcpy(m.proto, protoName(g_rec.n2k, g_rec.j1939, g_rec.frames, g_rec.stdFrames), sizeof(m.proto));
  metaWrite(g_rec.name, m);
}

// Writer task only: close this part and carry on in the next, losing nothing
// (frames keep collecting in the ring meanwhile).
static bool tripRotate(int64_t now) {
  s_recFile.flush();
  s_recFile.close();
  tripClosePart(now);
  g_rec.part++;
  snprintf(g_rec.name, sizeof(g_rec.name), "%s_p%03lu.CAN", g_rec.stem, (unsigned long)g_rec.part);
  strlcpy(g_recOpenName, g_rec.name, sizeof(g_recOpenName));
  tripMakeRoom(TRIP_SEG_BYTES + 2 * REC_MIN_FREE_BYTES);
  g_rec.chunkBytes = 0;                                     // if the open fails there is no part to keep
  s_recFile = SD.open(recPath(g_rec.name), FILE_WRITE);
  if (!s_recFile) return false;
  uint8_t hdr[16];
  logServiceEncode(hdr, YDVR_SIG);
  s_recFile.write(hdr, 16);
  g_rec.chunkBytes = 16;
  g_rec.segStartUs = now;
  g_rec.segEndEpoch = timeValid() ? nextHourEpoch((uint32_t)time(nullptr)) : 0;
  return true;
}

static void recFinalize() {
  s_recFile.flush();
  s_recFile.close();
  // Keep how it ended, and write it down on the card: the status page only
  // has room for the latest, and "it stopped an hour ago, why?" is the question.
  g_rec.endError = g_rec.lastError[0] != 0;
  strlcpy(g_rec.endName, g_rec.name, sizeof(g_rec.endName));
  strlcpy(g_rec.endWhy, g_rec.endError ? g_rec.lastError : (g_rec.stopWhy[0] ? g_rec.stopWhy : "stopped"), sizeof(g_rec.endWhy));
  g_rec.endUptimeS = millis() / 1000;
  g_rec.endFrames = g_rec.frames;
  g_rec.stopWhy[0] = 0;
  { File ev = SD.open("/events.log", FILE_APPEND);
    if (ev) {
      char ts[24] = "no-clock";
      if (timeValid()) timeStamp(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S");
      ev.printf("%s up %lus  %s ended: %s (%lu frames, %lu dropped)\n", ts, (unsigned long)g_rec.endUptimeS,
                g_rec.endName, g_rec.endWhy, (unsigned long)g_rec.frames, (unsigned long)g_rec.drops);
      ev.close();
    } }
  if (g_rec.autoTrip) {
    tripClosePart(g_rec.lastFrameUs);
    g_recOpenName[0] = 0;
    g_storageBusy &= ~1;
    g_rec.stopping = false;
    Serial.printf("[rec] trip %s closed, %lu parts\n", g_rec.stem, (unsigned long)g_rec.part);
    return;
  }
  uint32_t durationMs = g_rec.frames ? (uint32_t)((g_rec.lastFrameUs - g_rec.startUs) / 1000) : 0;
  const char* proto = protoName(g_rec.n2k, g_rec.j1939, g_rec.frames, g_rec.stdFrames);
  if (g_rec.cloud) {
    cloudSpoolChunkClosed(g_rec.chunkIdx);
    cloudSpoolFinish(g_rec.frames, durationMs, proto);
  } else {
    LogMeta m;
    m.frames = g_rec.frames;
    m.durationMs = durationMs;
    strlcpy(m.proto, proto, sizeof(m.proto));
    metaWrite(g_rec.name, m);
    // No RAM queue any more: with the marker cleared below, the backlog scan
    // finds this file within seconds, and keeps finding it until it is up.
  }
  g_recOpenName[0] = 0;
  g_storageBusy &= ~1;
  g_rec.stopping = false;
  Serial.printf("[rec] closed %s: %lu frames, %llu bytes, %lu drops\n", g_rec.name,
                (unsigned long)g_rec.frames, (unsigned long long)g_rec.bytes, (unsigned long)g_rec.drops);
}

static void recWriterTask(void*) {
  int64_t lastWrite = 0, lastFlush = 0, lastFree = 0;
  int lowReadings = 0;
  for (;;) {
    if (!g_rec.active && !g_rec.stopping) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    int64_t now = esp_timer_get_time();
    uint32_t tail = s_recTail.load(std::memory_order_relaxed);
    uint32_t avail = s_recHead.load(std::memory_order_acquire) - tail;

    if (avail && (avail >= 8192 || now - lastWrite > 250000 || g_rec.stopping)) {
      while (avail) {
        uint32_t off = tail & (REC_RING_BYTES - 1);
        uint32_t n = REC_RING_BYTES - off;
        if (n > avail) n = avail;
        if (n > 16384) n = 16384;
        if (g_rec.cloud) {                                  // never let a chunk file exceed its size
          size_t room = CLOUD_CHUNK_BYTES - g_rec.chunkBytes;
          if (n > room) n = room;
        }
        size_t w = s_recFile.write(s_recRing + off, n);
        g_rec.chunkBytes += w;
        if (g_rec.cloud && g_rec.chunkBytes >= CLOUD_CHUNK_BYTES) {   // rotate: the uploader may ship this one now
          s_recFile.flush(); s_recFile.close();
          cloudSpoolChunkClosed(g_rec.chunkIdx);
          g_rec.chunkIdx++;
          g_rec.chunkBytes = 0;
          s_recFile = SD.open(spoolChunkPath(g_rec.chunkIdx), FILE_WRITE);
          if (!s_recFile) { strlcpy(g_rec.lastError, "cannot open spool chunk", sizeof(g_rec.lastError)); g_rec.active = false; g_rec.stopping = true; tail += w; g_rec.bytes += w; avail = 0; break; }
        }
        if (w != n) {
          strlcpy(g_rec.lastError, "write failed (card full or removed?)", sizeof(g_rec.lastError));
          g_rec.active = false;
          g_rec.stopping = true;
          tail += w; g_rec.bytes += w;
          avail = 0;
          break;
        }
        tail += n; avail -= n; g_rec.bytes += n;
      }
      s_recTail.store(tail, std::memory_order_release);
      lastWrite = now;
    }
    if (now - lastFlush > 1000000) { s_recFile.flush(); lastFlush = now; }
    if (g_rec.active && now - lastFree > 2000000) {
      lastFree = now;
      // Only on a reading the card actually gave, and only when three in a
      // row agree. This test used to run on fsFree(), where a failed query is
      // indistinguishable from an empty card - one bad answer and a trip
      // under way ended as "card full" with 28 GB free.
      uint64_t fr;
      if (fsFreeKnown(fr)) {
        if (g_rec.autoTrip && fr < REC_MIN_FREE_BYTES) { tripMakeRoom(2 * REC_MIN_FREE_BYTES); if (!fsFreeKnown(fr)) fr = REC_MIN_FREE_BYTES; }
        lowReadings = fr < REC_MIN_FREE_BYTES ? lowReadings + 1 : 0;
        if (lowReadings >= 3) {
          lowReadings = 0;
          strlcpy(g_rec.lastError, "card full - recording stopped", sizeof(g_rec.lastError));
          g_rec.active = false;
          g_rec.stopping = true;
        }
      }
    }
    // Parts break at the top of each wall-clock hour, so every hour of a long
    // passage is on its way to the repository while the boat is still moving
    // (the cloud task ships closed parts as it finds them). The duration cap
    // only matters before the clock is set; the size cap is a safety net.
    bool hourUp = g_rec.segEndEpoch && timeValid() &&
                  (uint32_t)time(nullptr) >= g_rec.segEndEpoch;
    bool noClockCap = !g_rec.segEndEpoch && now - g_rec.segStartUs >= TRIP_SEG_US;
    if (g_rec.active && g_rec.autoTrip && g_rec.chunkBytes > 16 &&
        (g_rec.chunkBytes >= TRIP_SEG_BYTES || hourUp || noClockCap) && !tripRotate(now)) {
      strlcpy(g_rec.lastError, "cannot open next trip part", sizeof(g_rec.lastError));
      g_rec.active = false;
      g_rec.stopping = true;
    }
    if (g_rec.stopping && s_recTail.load() == s_recHead.load()) recFinalize();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

inline void recorderBegin() {
  s_recRing = (uint8_t*)heap_caps_malloc(REC_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_recRing) {
    Serial.println("[rec] no PSRAM for the ring buffer - recording disabled");
    return;
  }
  gwTaskPsram(recWriterTask, "recWriter", 6144, nullptr, 3, nullptr, CORE_APP);
}

// tripPrefix set = an automatic recording: always local, written in parts.
inline bool recStart(const char* tripPrefix = nullptr) {
  if (!s_recRing) { strlcpy(g_rec.lastError, "no ring buffer", sizeof(g_rec.lastError)); return false; }
  if (!g_fsReady)  { strlcpy(g_rec.lastError, "filesystem not mounted", sizeof(g_rec.lastError)); return false; }
  if (g_rec.active || g_rec.stopping) { strlcpy(g_rec.lastError, "already recording", sizeof(g_rec.lastError)); return false; }
  if (tripPrefix) tripMakeRoom(TRIP_SEG_BYTES + 2 * REC_MIN_FREE_BYTES);
  { uint64_t fr;                    // a card that will not answer is caught by the open below, not called full
    if (fsFreeKnown(fr) && fr < 2 * REC_MIN_FREE_BYTES) { strlcpy(g_rec.lastError, "card full", sizeof(g_rec.lastError)); return false; } }

  g_rec.autoTrip = tripPrefix != nullptr;
  if (tripPrefix) {
    if (timeValid()) {
      char ts[24];
      timeStamp(ts, sizeof(ts), "%Y%m%d_%H%M%S");
      snprintf(g_rec.stem, sizeof(g_rec.stem), "%s%s", tripPrefix, ts);
    } else {
      for (int i = 1; i < 10000; i++) {
        snprintf(g_rec.stem, sizeof(g_rec.stem), "%s%04d", tripPrefix, i);
        if (!SD.exists(recPath((String(g_rec.stem) + "_p001.CAN").c_str()))) break;
      }
    }
    g_rec.part = 1;
    snprintf(g_rec.name, sizeof(g_rec.name), "%s_p001.CAN", g_rec.stem);
    strlcpy(g_recOpenName, g_rec.name, sizeof(g_recOpenName));
  } else {
    storageNextName(g_rec.name, sizeof(g_rec.name), g_settings.recPrefix);
    // The uploader's backlog now includes manual recordings, so the open one
    // needs the same "hands off" marker a trip part has always had.
    strlcpy(g_recOpenName, g_rec.name, sizeof(g_recOpenName));
  }
  g_rec.cloud = !tripPrefix && g_settings.cloudRecord && cloudConfigured();
  g_rec.chunkIdx = 0; g_rec.chunkBytes = 0;
  if (g_rec.cloud) {
    if (!cloudSpoolBegin(g_rec.name, "NMEA 2000")) { snprintf(g_rec.lastError, sizeof(g_rec.lastError), "cloud: %s", g_cloud.err); return false; }
    s_recFile = SD.open(spoolChunkPath(0), FILE_WRITE);
  } else {
    s_recFile = SD.open(recPath(g_rec.name), FILE_WRITE);
  }
  if (!s_recFile) { strlcpy(g_rec.lastError, "cannot create file", sizeof(g_rec.lastError)); return false; }
  uint8_t hdr[16];
  logServiceEncode(hdr, YDVR_SIG);
  s_recFile.write(hdr, 16);
  g_rec.chunkBytes = 16;

  memset(s_srcSeen, 0, sizeof(s_srcSeen));
  memset(s_pgnTable, 0, sizeof(s_pgnTable));
  s_pgnFill = 0;
  g_rec.frames = g_rec.drops = g_rec.fpsWin = g_rec.fps = 0;
  g_rec.bytes = 16; g_rec.bytesAtTick = 16;
  g_rec.srcCount = g_rec.pgnCount = g_rec.stdFrames = 0;
  g_rec.n2k = g_rec.j1939 = 0;
  g_rec.rateBps = 0; g_rec.remainingS = 0;
  strlcpy(g_rec.proto, "?", sizeof(g_rec.proto));
  g_rec.lastError[0] = 0;
  g_rec.userStop = false;
  g_rec.stopWhy[0] = 0;
  s_recHead.store(0); s_recTail.store(0);
  g_rec.startUs = g_rec.lastFrameUs = g_rec.segStartUs = esp_timer_get_time();
  g_rec.segEndEpoch = timeValid() ? nextHourEpoch((uint32_t)time(nullptr)) : 0;
  g_storageBusy |= 1;
  g_rec.active = true;
  Serial.printf("[rec] recording -> %s\n", g_rec.name);
  return true;
}

// Blocks (up to 3 s) until the writer has drained and closed the file.
inline void recStop(const char* why = "stopped") {
  if (!g_rec.active) return;
  strlcpy(g_rec.stopWhy, why, sizeof(g_rec.stopWhy));
  g_rec.active = false;
  g_rec.stopping = true;
  for (int i = 0; i < 300 && g_rec.stopping; i++) vTaskDelay(pdMS_TO_TICKS(10));
}

// 1 Hz from loop().
inline void recTick() {
  g_rec.fps = g_rec.fpsWin; g_rec.fpsWin = 0;
  if (!g_rec.active) return;
  uint64_t b = g_rec.bytes;
  float inst = (float)(b - g_rec.bytesAtTick);
  g_rec.bytesAtTick = b;
  g_rec.rateBps = g_rec.rateBps ? g_rec.rateBps * 0.7f + inst * 0.3f : inst;
  uint64_t freeB = fsFree();
  g_rec.remainingS = g_rec.rateBps > 1 ? (uint32_t)((freeB > REC_MIN_FREE_BYTES ? freeB - REC_MIN_FREE_BYTES : 0) / g_rec.rateBps) : 0;
  strlcpy(g_rec.proto, protoName(g_rec.n2k, g_rec.j1939, g_rec.frames, g_rec.stdFrames), sizeof(g_rec.proto));
}
