/* ============================================================================
 * Storage.h  -  LittleFS on the internal flash, file naming, metadata cache
 *
 * Layout on the volume:
 *   /rec/<name>.CAN|.log     recordings and uploaded logs
 *   /meta/<name>.meta        "frames=..\nduration_ms=..\nproto=..\n" sidecar
 *
 * Metadata is computed once per file by a background task (a full read of a
 * 9.9 MB file takes seconds) and re-used by the file list and the player's
 * "time remaining". Our own recorder writes the sidecar at stop, so only
 * uploaded files ever need the scan. Scans pause while recording or playing:
 * both of those want the flash to themselves.
 * ============================================================================ */
#pragma once
#include <SD.h>
#include <atomic>
#include "GwConfig.h"
#include "RtcShim.h"
#include "LogFormat.h"
#include "N2kLogger.h"      // g_sdReady: the display owns the card mount

inline bool             g_fsReady = false;
inline std::atomic<uint8_t> g_storageBusy{0};   // bit0 recording, bit1 playing
inline char             g_metaScanning[48] = "";

// The display mounts the card (N2kLogger.h / the .ino); this only claims the
// directories. Storage follows the card: recordings live beside the charts
// and tracks, gigabytes deep, instead of inside a 9.9 MB flash partition.
inline bool storageBegin() {
  g_fsReady = g_sdReady;
  if (g_fsReady) {
    if (!SD.exists(REC_DIR))  SD.mkdir(REC_DIR);
    if (!SD.exists(META_DIR)) SD.mkdir(META_DIR);
    Serial.printf("[fs] recordings on SD: %llu MB total, %llu MB used\n",
                  (unsigned long long)(SD.totalBytes() >> 20),
                  (unsigned long long)(SD.usedBytes() >> 20));
  } else {
    Serial.println("[fs] no SD card - recording and upload disabled");
  }
  return g_fsReady;
}

// 64-bit, and it matters. These returned size_t on the donor box, whose whole
// filesystem is 9.9 MB. size_t is 32 bits on the ESP32, so pointed at an SD
// card every figure silently wrapped at 4 GiB: the web page reported a
// 1136 MB card (nobody makes one - the skipper caught it), and far worse, the
// recorder's "card full" tests below ran on the wrapped numbers. It worked by
// luck. Past the next 4 GiB boundary it would have refused to record, or
// deleted uploaded trip parts to free space on a nearly empty card.
inline uint64_t fsTotal() { return g_fsReady ? SD.totalBytes() : 0; }
inline uint64_t fsUsed()  { return g_fsReady ? SD.usedBytes() : 0; }
inline uint64_t fsFree()  { uint64_t t = fsTotal(), u = fsUsed(); return t > u ? t - u : 0; }
static_assert(sizeof(decltype(fsFree())) == 8, "card sizes must be 64-bit - see the note above");

// Free space, or false if the card would not say. The SD library reports a
// FAILED query as a card of zero bytes, and fsFree() above turns that into
// "0 bytes free". Anything that ACTS on free space - stopping a recording,
// deleting old trips to make room - must use this one, or a single hiccup on
// the SPI bus reads as a full card.
inline bool fsFreeKnown(uint64_t& freeB) {
  if (!g_fsReady) return false;
  uint64_t t = SD.totalBytes();
  if (!t) return false;
  uint64_t u = SD.usedBytes();
  freeB = t > u ? t - u : 0;
  return true;
}

// A name we will accept from the network: one path component, sane length,
// one of the extensions we can read.
inline bool safeName(const char* n) {
  size_t len = strlen(n);
  if (!len || len > 40) return false;
  if (strchr(n, '/') || strchr(n, '\\') || strstr(n, "..") || n[0] == '.') return false;
  for (const char* p = n; *p; p++)
    if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '_' || *p == '-' || *p == ' ' || *p == '(' || *p == ')'))
      return false;
  return isLogName(n);
}

inline String recPath(const char* name)  { return String(REC_DIR) + "/" + name; }
inline String metaPath(const char* name) { return String(META_DIR) + "/" + name + ".meta"; }

inline bool metaRead(const char* name, LogMeta& m) {
  m = LogMeta();
  File f = SD.open(metaPath(name), FILE_READ);
  if (!f) return false;
  char line[64];
  while (f.available()) {
    size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1);
    line[n] = 0;
    if (!strncmp(line, "frames=", 7))           m.frames = strtoul(line + 7, nullptr, 10);
    else if (!strncmp(line, "duration_ms=", 12)) m.durationMs = strtoul(line + 12, nullptr, 10);
    else if (!strncmp(line, "proto=", 6))       strlcpy(m.proto, line + 6, sizeof(m.proto));
    else if (!strncmp(line, "cloud_id=", 9))    strlcpy(m.cloudId, line + 9, sizeof(m.cloudId));
    else if (!strncmp(line, "upload_id=", 10))  strlcpy(m.uploadId, line + 10, sizeof(m.uploadId));
  }
  f.close();
  m.valid = true;
  return true;
}

inline bool metaWrite(const char* name, const LogMeta& m) {
  File f = SD.open(metaPath(name), FILE_WRITE);
  if (!f) return false;
  f.printf("frames=%lu\nduration_ms=%lu\nproto=%s\n", (unsigned long)m.frames, (unsigned long)m.durationMs, m.proto);
  if (m.cloudId[0]) f.printf("cloud_id=%s\n", m.cloudId);
  else if (m.uploadId[0]) f.printf("upload_id=%s\n", m.uploadId);
  f.close();
  return true;
}

inline void metaDelete(const char* name) {
  String p = metaPath(name);
  if (SD.exists(p)) SD.remove(p);
}

inline bool storageDelete(const char* name) {
  String p = recPath(name);
  bool ok = SD.exists(p) ? SD.remove(p) : false;
  metaDelete(name);
  return ok;
}

// Next unused recording name. Timestamped when the clock is trustworthy,
// numbered otherwise: a file called 19700101 is worse than one called 0007.
inline void storageNextName(char* out, size_t n, const char* prefix) {
  if (timeValid()) {
    char ts[24];
    timeStamp(ts, sizeof(ts), "%Y%m%d_%H%M%S");
    snprintf(out, n, "%s_%s.CAN", prefix, ts);
    if (!SD.exists(recPath(out))) return;
  }
  for (int i = 1; i < 10000; i++) {
    snprintf(out, n, "%s_%04d.CAN", prefix, i);
    if (!SD.exists(recPath(out))) return;
  }
  snprintf(out, n, "%s_overflow.CAN", prefix);
}

// ── background metadata scanner ─────────────────────────────────────────────
static void metaTask(void*) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(2000));
    if (!g_fsReady || g_storageBusy) continue;
    String todo;
    File dir = SD.open(REC_DIR);
    if (!dir) continue;
    File f;
    while ((f = dir.openNextFile())) {
      String nm = f.name();
      bool isDir = f.isDirectory();
      f.close();
      if (isDir || !isLogName(nm.c_str())) continue;
      if (SD.exists(metaPath(nm.c_str()))) continue;
      todo = nm;
      break;
    }
    dir.close();
    if (!todo.length()) continue;
    strlcpy(g_metaScanning, todo.c_str(), sizeof(g_metaScanning));
    LogMeta m;
    if (!logScan(recPath(todo.c_str()).c_str(), m)) { m.valid = true; m.frames = 0; }
    if (!g_storageBusy) metaWrite(todo.c_str(), m);     // a scan that raced a recording start is discarded
    g_metaScanning[0] = 0;
  }
}

inline void storageStartMetaTask() {
  gwTaskPsram(metaTask, "meta", 6144, nullptr, 1, nullptr, CORE_APP);
}
