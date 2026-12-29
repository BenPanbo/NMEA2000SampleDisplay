/* ============================================================================
 * Cloud.h  -  the recordings repository: upload, live spooling, streamed replay
 *
 * The box's 9.9 MB of flash is not an archive, it is a buffer. With the
 * repository configured (Settings: base URL + bearer token):
 *
 *   UPLOAD    a finished local recording goes up in 64 KB chunks, each with a
 *             CRC-32 the server verifies, then "finish". The local copy can be
 *             deleted afterwards. Idempotent PUTs make retries safe.
 *   SPOOL     "record to cloud": the recorder writes 64 KB chunk files under
 *             /spool instead of one big file; this task ships each closed
 *             chunk and deletes it. The recording can run for as long as the
 *             uplink keeps up; if it is down the spool grows until the flash is
 *             nearly full, then recording stops rather than losing data.
 *             The session is noted in /spool/session.txt so a reboot resumes.
 *   REPLAY    a repository recording streams straight into the player through
 *             ranged GETs (X-Range: the host's proxy strips a plain Range
 *             header) with two 128 KB buffers filled ahead by a prefetch task.
 *
 * HTTPS on this chip costs ~40 KB of heap per connection, so exactly one
 * connection exists at a time (a mutex), and a request is skipped while the
 * largest free block is under 60 KB. TLS certificates are not verified (the
 * chip has no root store); the token is the only secret and it is per box.
 * Contract: recordings/API.md on the server.
 * ============================================================================ */
#pragma once
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <ArduinoJson.h>
#include "esp_rom_crc.h"
#include "GwConfig.h"
#include "GwSettings.h"
#include "Storage.h"
#include "LogFormat.h"

#define CLOUD_CHUNK_BYTES    (64 * 1024)      // the host's proxy rejects larger PUT bodies (403); API.md verified 64 KB
#define CLOUD_PREFETCH_BYTES (256 * 1024)     // per buffer
#define CLOUD_PREFETCH_BUFS  4                // 1 MB of lookahead in PSRAM
#define CLOUD_FIRST_BYTES    (48 * 1024)      // first fetch after load/seek: small, so playback starts fast
#define CLOUD_LIST_BYTES     (96 * 1024)
#define SPOOL_DIR            "/spool"

struct CloudStats {
  char     state[24] = "idle";     // idle / uploading / spooling / fetching / error
  char     file[48] = "";
  char     id[28] = "";
  uint32_t chunk = 0, chunks = 0;
  uint64_t sent = 0;
  char     err[96] = "";
  uint32_t uploads = 0, fails = 0;
  uint32_t spoolChunks = 0;        // chunk files waiting on the flash
  uint64_t spoolBytes = 0;
  uint32_t fetches = 0;
  uint64_t fetched = 0;
  uint32_t fetchMsLast = 0, fetchMsMax = 0;       // range request round trips
  uint32_t aheadBytes = 0;                        // buffered and not yet played
  int      lastWant = 0; uint32_t lastGot = 0;    // last binary response: promised vs received
  int      lastCode = 0;
  uint32_t lastMs = 0;
  char     block[8] = "";                         // firewall block id from the last 403
  uint32_t pending = 0;                           // trip parts not yet uploaded
  uint32_t nextTryMs = 0;                         // trip uploads hold off until then after a failure
};
inline CloudStats g_cloud;

// Live spool session (record-to-cloud), shared with the recorder.
struct SpoolSession {
  bool     active = false;         // recorder is writing chunks
  bool     finished = false;       // recorder done; uploader must finish
  char     id[28] = "";
  char     name[48] = "";
  char     proto[12] = "n2k";
  uint32_t writing = 0;            // chunk index the recorder currently writes
  uint32_t chunks = 0;             // total chunks once finished
  uint32_t frames = 0, durationMs = 0;
};
inline SpoolSession g_spool;
inline char g_recOpenName[48] = "";   // trip part the recorder has open: not to be uploaded or deleted

static SemaphoreHandle_t s_cloudMux = nullptr;
static uint8_t* s_chunkBuf = nullptr;                // CLOUD_CHUNK_BYTES, PSRAM
static uint8_t* s_listBuf = nullptr;                 // CLOUD_LIST_BYTES, PSRAM
static char     s_uq[8][48];                         // local files queued for upload
static int      s_uqN = 0;
static portMUX_TYPE s_uqMux = portMUX_INITIALIZER_UNLOCKED;

inline bool cloudConfigured() { return g_settings.cloudUrl[0] && g_settings.cloudToken[0]; }

static void cloudErr(const char* what, int code) {
  snprintf(g_cloud.err, sizeof(g_cloud.err), "%s (%d)", what, code);
  g_cloud.lastCode = code;
  Serial.printf("[cloud] %s\n", g_cloud.err);
}

// ── response body readers ───────────────────────────────────────────────────
// The TLS client reports zero available bytes at every record boundary until
// the next ~16 KB record has fully arrived, and reports "not connected" as soon
// as the server has sent everything and closed its side - while data is still
// waiting to be decrypted. So never treat either as end-of-body: read until
// the promised number of bytes is in, and give up only after a stretch of no
// progress at all.
#define CLOUD_STALL_MS 8000
static size_t streamReadN(NetworkClient* st, uint8_t* dst, size_t n) {
  size_t got = 0;
  uint32_t lastProgress = millis();
  while (got < n && millis() - lastProgress < CLOUD_STALL_MS) {
    int a = st->available();
    if (a > 0) {
      size_t ask = n - got;
      if ((size_t)a < ask) ask = a;
      if (ask > 4096) ask = 4096;
      int r = st->read(dst + got, ask);
      if (r > 0) { got += r; lastProgress = millis(); continue; }
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  return got;
}
static bool streamReadLine(NetworkClient* st, char* out, size_t max) {
  size_t k = 0;
  uint32_t lastProgress = millis();
  while (millis() - lastProgress < CLOUD_STALL_MS) {
    uint8_t c;
    if (st->available() > 0 && st->read(&c, 1) == 1) {
      lastProgress = millis();
      if (c == '\n') { out[k] = 0; return true; }
      if (c != '\r' && k < max - 1) out[k++] = (char)c;
      continue;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  out[k] = 0;
  return false;
}
// Transfer-Encoding: chunked  ("<hex>\r\n" data "\r\n" ... "0\r\n\r\n")
static size_t streamReadChunked(NetworkClient* st, uint8_t* dst, size_t max) {
  size_t got = 0;
  char line[24];
  while (got < max) {
    if (!streamReadLine(st, line, sizeof(line))) break;
    long len = strtol(line, nullptr, 16);
    if (len <= 0) break;
    size_t take = (size_t)len;
    if (take > max - got) take = max - got;
    size_t r = streamReadN(st, dst + got, take);
    got += r;
    if (r < take || take < (size_t)len) break;           // stalled, or caller's buffer is full
    streamReadLine(st, line, sizeof(line));               // CRLF after the chunk data
  }
  return got;
}

// ── one HTTPS request ───────────────────────────────────────────────────────
struct CloudReq {
  const char* method = "GET";
  String      path;                    // appended to the base URL
  const uint8_t* body = nullptr; size_t bodyLen = 0;
  const char* contentType = nullptr;
  const char* h1 = nullptr; const char* v1 = nullptr;
  const char* h2 = nullptr; const char* v2 = nullptr;
  uint8_t*    bin = nullptr; size_t binMax = 0;   // binary response goes here...
  int         binLen = 0;
  String      resp;                                // ...else text response here (kept small)
  int         code = 0;
  char        block[8] = "";
};

// The host's firewall answers 403 with a page naming the rule that fired.
static void cloudBlockId(const String& page, char* out, size_t n) {
  out[0] = 0;
  int i = page.indexOf("Block ID");
  for (int k = i; i >= 0 && k + 6 <= (int)page.length() && k < i + 300; k++) {
    const char* p = page.c_str() + k;
    if (isupper((unsigned char)p[0]) && isupper((unsigned char)p[1]) && isupper((unsigned char)p[2]) &&
        isdigit((unsigned char)p[3]) && isdigit((unsigned char)p[4]) && isdigit((unsigned char)p[5])) { snprintf(out, n, "%.6s", p); return; }
  }
}

static bool cloudDo(CloudReq& q) {
  if (!cloudConfigured()) { q.code = 0; cloudErr("repository not configured", 0); return false; }
  // This used to demand a 24 KB internal block, because on the donor box
  // mbedtls took its two ~17 KB record buffers from internal RAM. Here those
  // come from PSRAM (tlsCalloc in the .ino), so that test was refusing uploads
  // TLS could have made: on the boat, with the access point up and thirty
  // devices on the bus, the largest internal block was 21 KB and every upload
  // was "deferred" for ever. What is still worth protecting is the headroom
  // WiFi and lwIP need for their own small internal allocations.
  if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 16000 ||
      heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 6000) { q.code = 0; cloudErr("low memory, deferred", 0); return false; }
  xSemaphoreTake(s_cloudMux, portMAX_DELAY);
  bool ok = false;
  {
    NetworkClientSecure client;
    client.setInsecure();
    client.setHandshakeTimeout(20);
    HTTPClient http;
    http.setUserAgent(String(FW_NAME "/") + FW_VERSION);
    http.setConnectTimeout(10000);
    http.setTimeout(25000);
    http.setReuse(false);
    String url = String(g_settings.cloudUrl) + q.path;
    if (http.begin(client, url)) {
      http.addHeader("Authorization", String("Bearer ") + g_settings.cloudToken);
      if (q.contentType) http.addHeader("Content-Type", q.contentType);
      if (q.h1) http.addHeader(q.h1, q.v1);
      if (q.h2) http.addHeader(q.h2, q.v2);
      uint32_t t0 = millis();
      int code = http.sendRequest(q.method, (uint8_t*)q.body, q.bodyLen);
      q.code = code;
      g_cloud.lastMs = millis() - t0;
      if (code > 0) {
        ok = code < 400;
        if (q.bin) {
          NetworkClient* st = http.getStreamPtr();
          int want = http.getSize();                       // Content-Length, or -1 for chunked
          size_t got = st ? (want >= 0 ? streamReadN(st, q.bin, (size_t)want < q.binMax ? (size_t)want : q.binMax)
                                       : streamReadChunked(st, q.bin, q.binMax)) : 0;
          q.binLen = (int)got;
          g_cloud.lastWant = want; g_cloud.lastGot = got;
        } else {
          q.resp = http.getString();
          if (code == 403) { cloudBlockId(q.resp, q.block, sizeof(q.block)); strlcpy(g_cloud.block, q.block, sizeof(g_cloud.block)); }
          if (q.resp.length() > 2000) q.resp = q.resp.substring(0, 2000);
        }
      } else {
        q.resp = http.errorToString(code);
      }
      http.end();
    } else {
      q.code = 0;
      q.resp = "begin failed";
    }
    client.stop();
  }
  xSemaphoreGive(s_cloudMux);
  return ok;
}

// ── API calls ───────────────────────────────────────────────────────────────
static const char* cloudProtoName(const char* p) {          // our label -> repository proto
  if (!strncmp(p, "NMEA", 4)) return "n2k";
  if (!strncmp(p, "J1939", 5)) return "j1939";
  if (!strncmp(p, "SmartCraft", 10)) return "smartcraft";
  return "n2k";
}

inline int cloudList(uint8_t* out, size_t max) {           // raw JSON array, or -1
  CloudReq q; q.path = "/recordings"; q.bin = out; q.binMax = max - 1;
  if (!cloudDo(q)) { cloudErr("list", q.code); return -1; }
  out[q.binLen] = 0;
  return q.binLen;
}

inline bool cloudMeta(const char* id, size_t& size, uint32_t& frames, uint32_t& durationMs, char* proto, size_t protoN, char* name, size_t nameN) {
  CloudReq q; q.path = String("/recordings/") + id + "/meta";
  if (!cloudDo(q)) { cloudErr("meta", q.code); return false; }
  JsonDocument d;
  if (deserializeJson(d, q.resp)) { cloudErr("meta json", q.code); return false; }
  size = d["size"] | 0; frames = d["frames"] | 0; durationMs = d["durationMs"] | 0;
  strlcpy(proto, d["proto"] | "n2k", protoN);
  strlcpy(name, d["name"] | id, nameN);
  return size > 0;
}

inline int cloudFetch(const char* id, size_t offset, size_t len, uint8_t* out) {
  char xr[48], path[96];
  snprintf(xr, sizeof(xr), "bytes=%lu-%lu", (unsigned long)offset, (unsigned long)(offset + len - 1));
  snprintf(path, sizeof(path), "/recordings/%s?offset=%lu&length=%lu", id, (unsigned long)offset, (unsigned long)len);
  CloudReq q; q.path = path; q.h1 = "X-Range"; q.v1 = xr; q.bin = out; q.binMax = len;
  if (!cloudDo(q)) { cloudErr("fetch", q.code); return -1; }
  g_cloud.fetches++; g_cloud.fetched += q.binLen;
  g_cloud.fetchMsLast = g_cloud.lastMs;
  if (g_cloud.lastMs > g_cloud.fetchMsMax) g_cloud.fetchMsMax = g_cloud.lastMs;
  return q.binLen;
}

inline bool cloudCreate(const char* name, const char* proto, char* idOut, size_t idN) {
  JsonDocument d;
  d["name"] = name; d["proto"] = proto; d["deviceId"] = g_settings.hostname;
  // The note goes on recordings made here, not on files loaded onto the box and passed along.
  size_t pl = strlen(g_settings.recPrefix);
  bool ours = !strncmp(name, TRIP_PREFIX, strlen(TRIP_PREFIX)) || (!strncmp(name, g_settings.recPrefix, pl) && name[pl] == '_');
  if (ours && g_settings.cloudNote[0]) d["notes"] = g_settings.cloudNote;
  if (timeValid()) { char ts[32]; time_t t = time(nullptr); struct tm tmv; gmtime_r(&t, &tmv); strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &tmv); d["startedAt"] = ts; }
  String body; serializeJson(d, body);
  CloudReq q; q.method = "POST"; q.path = "/recordings"; q.body = (const uint8_t*)body.c_str(); q.bodyLen = body.length(); q.contentType = "application/json";
  if (!cloudDo(q)) { cloudErr("create", q.code); return false; }
  JsonDocument r;
  if (deserializeJson(r, q.resp) || !r["id"].is<const char*>()) { cloudErr("create json", q.code); return false; }
  strlcpy(idOut, r["id"], idN);
  return true;
}

// The host's Sucuri firewall has been seen refusing PUT outright (block
// MET043, "HTTP method not allowed"). If a PUT comes back 403, the same body is
// retried as a POST to the same URL with X-HTTP-Method-Override, and that
// method is kept for the rest of the run, so a server-side alias makes uploads
// work without touching the box.
static bool s_chunkPost = false;

inline bool cloudPutChunk(const char* id, uint32_t n, const uint8_t* buf, size_t len) {
  char crc[12], path[80];
  snprintf(crc, sizeof(crc), "%08lx", (unsigned long)esp_rom_crc32_le(0, buf, len));
  snprintf(path, sizeof(path), "/recordings/%s/chunks/%lu", id, (unsigned long)n);
  for (int attempt = 0; attempt < 3; attempt++) {
    CloudReq q; q.method = s_chunkPost ? "POST" : "PUT"; q.path = path; q.body = buf; q.bodyLen = len;
    q.contentType = "application/octet-stream"; q.h1 = "X-CRC32"; q.v1 = crc;
    if (s_chunkPost) { q.h2 = "X-HTTP-Method-Override"; q.v2 = "PUT"; }
    if (cloudDo(q)) { g_cloud.sent += len; g_cloud.err[0] = 0; return true; }
    // Fall back only for the method rule: content rules would block a POST too.
    if (q.code == 403 && !s_chunkPost && !strcmp(q.block, "MET043")) { s_chunkPost = true; cloudErr("PUT refused by proxy, trying POST", q.code); continue; }
    bool hopeless = q.code == 409 || q.code == 401 || q.code == 404 || q.code == 403;   // not going to get better
    cloudErr(!hopeless && attempt < 2 ? "chunk, retrying" : "chunk failed", q.code);
    if (q.block[0]) { size_t L = strlen(g_cloud.err); snprintf(g_cloud.err + L, sizeof(g_cloud.err) - L, " firewall %s", q.block); }
    if (hopeless) return false;
    vTaskDelay(pdMS_TO_TICKS(2000 * (attempt + 1)));
  }
  return false;
}

inline bool cloudFinish(const char* id, uint32_t frames, uint32_t durationMs, uint32_t chunks) {
  JsonDocument d;
  if (frames) d["frames"] = frames;
  if (durationMs) d["durationMs"] = durationMs;
  d["chunks"] = chunks;
  String body; serializeJson(d, body);
  char path[80]; snprintf(path, sizeof(path), "/recordings/%s/finish", id);
  CloudReq q; q.method = "POST"; q.path = path; q.body = (const uint8_t*)body.c_str(); q.bodyLen = body.length(); q.contentType = "application/json";
  if (!cloudDo(q)) { cloudErr("finish", q.code); return false; }
  return true;
}

// ── upload of a local file ──────────────────────────────────────────────────
inline bool cloudQueueUpload(const char* name) {
  portENTER_CRITICAL(&s_uqMux);
  bool ok = false;
  if (s_uqN < 8) {
    bool dup = false;
    for (int i = 0; i < s_uqN; i++) if (!strcmp(s_uq[i], name)) dup = true;
    if (!dup) { strlcpy(s_uq[s_uqN++], name, 48); }
    ok = true;
  }
  portEXIT_CRITICAL(&s_uqMux);
  return ok;
}

static bool cloudUploadFile(const char* name) {
  File f = SD.open(recPath(name), FILE_READ);
  if (!f) { cloudErr("open local file", 0); return false; }
  size_t size = f.size();
  LogMeta m;
  if (!metaRead(name, m)) logScan(recPath(name).c_str(), m);   // cut off by power loss: no sidecar yet
  strlcpy(g_cloud.state, "uploading", sizeof(g_cloud.state));
  strlcpy(g_cloud.file, name, sizeof(g_cloud.file));
  g_cloud.chunks = (size + CLOUD_CHUNK_BYTES - 1) / CLOUD_CHUNK_BYTES;
  g_cloud.chunk = 0;
  s_chunkPost = false;                                    // try the proper PUT again for each file
  // A session opened by an earlier, failed attempt is reused (chunk writes are
  // idempotent), so retries do not leave a trail of empty recordings behind.
  char id[28];
  strlcpy(id, m.uploadId, sizeof(id));
  if (!id[0]) {
    if (!cloudCreate(name, cloudProtoName(m.proto), id, sizeof(id))) { f.close(); return false; }
    strlcpy(m.uploadId, id, sizeof(m.uploadId));
    m.valid = true;
    metaWrite(name, m);
  }
  strlcpy(g_cloud.id, id, sizeof(g_cloud.id));
  bool ok = true;
  for (uint32_t n = 0; ok && n < g_cloud.chunks; n++) {
    f.seek((size_t)n * CLOUD_CHUNK_BYTES);
    size_t len = f.read(s_chunkBuf, CLOUD_CHUNK_BYTES);
    if (!len) { cloudErr("read local chunk", 0); ok = false; break; }
    g_cloud.chunk = n + 1;
    ok = cloudPutChunk(id, n, s_chunkBuf, len);
  }
  f.close();
  if (ok) ok = cloudFinish(id, m.frames, m.durationMs, g_cloud.chunks);
  if (!ok) {
    // Session gone, or already closed: start a fresh one next time rather than jam the queue.
    if (g_cloud.lastCode == 404 || g_cloud.lastCode == 409) { m.uploadId[0] = 0; metaWrite(name, m); }
    return false;
  }
  strlcpy(m.cloudId, id, sizeof(m.cloudId));
  m.uploadId[0] = 0;
  m.valid = true;
  metaWrite(name, m);
  g_cloud.uploads++;
  g_cloud.err[0] = 0;
  Serial.printf("[cloud] uploaded %s as %s (%lu chunks)\n", name, id, (unsigned long)g_cloud.chunks);
  if (g_settings.cloudDelete) { SD.remove(recPath(name)); metaDelete(name); Serial.printf("[cloud] local copy of %s removed\n", name); }
  return true;
}

// ── trip backlog ────────────────────────────────────────────────────────────
// Automatic recordings are uploaded from the flash, oldest first, whenever the
// network allows; the files themselves are the queue, so it survives reboots.
inline bool isTripFile(const char* n) { return !strncmp(n, TRIP_PREFIX, strlen(TRIP_PREFIX)); }

// Oldest trip part; uploaded = which kind to look for. Returns how many match.
inline uint32_t tripOldest(bool uploaded, char* out, size_t n) {
  out[0] = 0;
  uint32_t count = 0;
  File dir = SD.open(REC_DIR);
  File f;
  while (dir && (f = dir.openNextFile())) {
    String nm = f.name();
    f.close();
    if (!isLogName(nm.c_str()) || nm == g_recOpenName) continue;
    // Which files count depends on the question. Asked for UPLOADED files (to
    // delete when the card runs low), only trips qualify - a manual recording
    // someone made on purpose is never auto-deleted. Asked for files still to
    // upload, trips always qualify and, with "upload when finished" on, so
    // does everything else: on the donor box a manual recording got exactly
    // one upload attempt from a RAM queue, so one failure or a reboot
    // stranded it as "pending" forever. Found on this display within the hour.
    if (!isTripFile(nm.c_str()) && (uploaded || !g_settings.cloudAuto)) continue;
    LogMeta m; metaRead(nm.c_str(), m);
    if ((m.cloudId[0] != 0) != uploaded) continue;
    count++;
    if (!out[0] || strcmp(nm.c_str(), out) < 0) strlcpy(out, nm.c_str(), n);
  }
  if (dir) dir.close();
  return count;
}

// ── live spool (record-to-cloud) ────────────────────────────────────────────
inline String spoolChunkPath(uint32_t n) { char p[40]; snprintf(p, sizeof(p), SPOOL_DIR "/%06lu.chk", (unsigned long)n); return String(p); }

static void spoolSave() {
  File f = SD.open(SPOOL_DIR "/session.txt", FILE_WRITE);
  if (!f) return;
  f.printf("id=%s\nname=%s\nproto=%s\nfinished=%d\nchunks=%lu\nframes=%lu\nduration_ms=%lu\n",
           g_spool.id, g_spool.name, g_spool.proto, g_spool.finished ? 1 : 0,
           (unsigned long)g_spool.chunks, (unsigned long)g_spool.frames, (unsigned long)g_spool.durationMs);
  f.close();
}
static void spoolClear() {
  File dir = SD.open(SPOOL_DIR);
  File f;
  while (dir && (f = dir.openNextFile())) { String p = String(SPOOL_DIR) + "/" + f.name(); f.close(); SD.remove(p); }
  if (dir) dir.close();
  g_spool = SpoolSession();
}
static void spoolScan() {                                 // count what waits on the flash
  uint32_t n = 0; uint64_t b = 0;
  File dir = SD.open(SPOOL_DIR);
  File f;
  while (dir && (f = dir.openNextFile())) { if (strstr(f.name(), ".chk")) { n++; b += f.size(); } f.close(); }
  if (dir) dir.close();
  g_cloud.spoolChunks = n; g_cloud.spoolBytes = b;
}

// Recorder side. Creates the repository session first: no session, no cloud recording.
inline bool cloudSpoolBegin(const char* name, const char* proto) {
  if (g_spool.active || g_spool.finished) { cloudErr("spool busy (previous session still uploading)", 0); return false; }
  if (!SD.exists(SPOOL_DIR)) SD.mkdir(SPOOL_DIR);
  spoolClear();
  char id[28];
  if (!cloudCreate(name, cloudProtoName(proto), id, sizeof(id))) return false;
  strlcpy(g_spool.id, id, sizeof(g_spool.id));
  strlcpy(g_spool.name, name, sizeof(g_spool.name));
  strlcpy(g_spool.proto, cloudProtoName(proto), sizeof(g_spool.proto));
  g_spool.writing = 0; g_spool.chunks = 0; g_spool.finished = false; g_spool.active = true;
  spoolSave();
  strlcpy(g_cloud.state, "spooling", sizeof(g_cloud.state));
  strlcpy(g_cloud.file, name, sizeof(g_cloud.file));
  strlcpy(g_cloud.id, id, sizeof(g_cloud.id));
  g_cloud.chunk = 0; g_cloud.chunks = 0;
  return true;
}
inline void cloudSpoolChunkClosed(uint32_t n) { g_spool.writing = n + 1; }
inline void cloudSpoolFinish(uint32_t frames, uint32_t durationMs, const char* proto) {
  g_spool.frames = frames; g_spool.durationMs = durationMs; g_spool.chunks = g_spool.writing;
  strlcpy(g_spool.proto, cloudProtoName(proto), sizeof(g_spool.proto));
  g_spool.active = false; g_spool.finished = true;
  spoolSave();
}

static void spoolResume() {                               // after a reboot mid-session
  File f = SD.open(SPOOL_DIR "/session.txt", FILE_READ);
  if (!f) return;
  char line[96];
  SpoolSession s;
  while (f.available()) {
    size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1); line[n] = 0;
    if (!strncmp(line, "id=", 3)) strlcpy(s.id, line + 3, sizeof(s.id));
    else if (!strncmp(line, "name=", 5)) strlcpy(s.name, line + 5, sizeof(s.name));
    else if (!strncmp(line, "proto=", 6)) strlcpy(s.proto, line + 6, sizeof(s.proto));
    else if (!strncmp(line, "chunks=", 7)) s.chunks = strtoul(line + 7, nullptr, 10);
    else if (!strncmp(line, "frames=", 7)) s.frames = strtoul(line + 7, nullptr, 10);
    else if (!strncmp(line, "duration_ms=", 12)) s.durationMs = strtoul(line + 12, nullptr, 10);
  }
  f.close();
  if (!s.id[0]) { spoolClear(); return; }
  // Whatever chunk files survived are the recording; finish with what we have.
  uint32_t maxN = 0; bool any = false;
  File dir = SD.open(SPOOL_DIR);
  File c;
  while (dir && (c = dir.openNextFile())) { if (strstr(c.name(), ".chk")) { uint32_t n = strtoul(c.name(), nullptr, 10); if (n >= maxN) { maxN = n; any = true; } } c.close(); }
  if (dir) dir.close();
  g_spool = s;
  g_spool.active = false; g_spool.finished = true;
  g_spool.chunks = any ? maxN + 1 : s.chunks;
  g_spool.writing = g_spool.chunks;
  Serial.printf("[cloud] resuming spool session %s (%lu chunks)\n", s.id, (unsigned long)g_spool.chunks);
}

static void spoolService() {
  if (!g_spool.active && !g_spool.finished) return;
  spoolScan();
  // lowest closed chunk still on the flash
  uint32_t limit = g_spool.finished ? g_spool.chunks : g_spool.writing;
  for (uint32_t n = 0; n < limit; n++) {
    String p = spoolChunkPath(n);
    if (!SD.exists(p)) continue;
    File f = SD.open(p, FILE_READ);
    if (!f) continue;
    size_t len = f.read(s_chunkBuf, CLOUD_CHUNK_BYTES);
    f.close();
    strlcpy(g_cloud.state, "spooling", sizeof(g_cloud.state));
    g_cloud.chunk = n + 1; g_cloud.chunks = limit;
    if (len && cloudPutChunk(g_spool.id, n, s_chunkBuf, len)) SD.remove(p);
    return;                                              // one chunk per pass, so other work interleaves
  }
  if (g_spool.finished && g_cloud.spoolChunks == 0) {
    if (cloudFinish(g_spool.id, g_spool.frames, g_spool.durationMs, g_spool.chunks)) {
      Serial.printf("[cloud] spool session %s finished: %lu chunks\n", g_spool.id, (unsigned long)g_spool.chunks);
      g_cloud.uploads++;
      spoolClear();
      strlcpy(g_cloud.state, "idle", sizeof(g_cloud.state));
    }
  }
}

// ── the task ────────────────────────────────────────────────────────────────
static void cloudTask(void*) {
  uint32_t lastScan = 0, backoffS = 0;
  char trip[48] = "";
  for (;;) {
    if (g_fsReady && millis() - lastScan > 10000) { lastScan = millis(); g_cloud.pending = tripOldest(false, trip, sizeof(trip)); }
    if (!cloudConfigured() || WiFi.status() != WL_CONNECTED) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
    if (g_spool.active || g_spool.finished) { spoolService(); vTaskDelay(pdMS_TO_TICKS(g_spool.active ? 1500 : 300)); continue; }
    char name[48] = "";
    portENTER_CRITICAL(&s_uqMux);
    if (s_uqN) { strlcpy(name, s_uq[0], sizeof(name)); memmove(s_uq[0], s_uq[1], sizeof(s_uq[0]) * 7); s_uqN--; }
    portEXIT_CRITICAL(&s_uqMux);
    if (name[0]) {
      if (!cloudUploadFile(name)) { g_cloud.fails++; strlcpy(g_cloud.state, "error", sizeof(g_cloud.state)); }
      else strlcpy(g_cloud.state, "idle", sizeof(g_cloud.state));
      g_cloud.chunk = g_cloud.chunks = 0;
      continue;
    }
    bool playing = g_storageBusy & 2;                       // a streamed replay needs the one connection
    if (!playing && (!g_cloud.nextTryMs || (int32_t)(millis() - g_cloud.nextTryMs) >= 0) && tripOldest(false, trip, sizeof(trip))) {
      if (cloudUploadFile(trip)) { backoffS = 0; g_cloud.nextTryMs = 0; strlcpy(g_cloud.state, "idle", sizeof(g_cloud.state)); }
      else {
        g_cloud.fails++; strlcpy(g_cloud.state, "error", sizeof(g_cloud.state));
        backoffS = backoffS ? (backoffS * 2 > 3600 ? 3600 : backoffS * 2) : 300;    // 5 min, doubling to 1 h
        g_cloud.nextTryMs = millis() + backoffS * 1000;
        if (!g_cloud.nextTryMs) g_cloud.nextTryMs = 1;              // 0 means no wait
      }
      g_cloud.chunk = g_cloud.chunks = 0;
      lastScan = 0;
      continue;
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}

inline void cloudBegin() {
  s_cloudMux = xSemaphoreCreateMutex();
  s_chunkBuf = (uint8_t*)heap_caps_malloc(CLOUD_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_listBuf  = (uint8_t*)heap_caps_malloc(CLOUD_LIST_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_chunkBuf || !s_listBuf) { Serial.println("[cloud] no PSRAM for buffers - cloud disabled"); return; }
  if (g_fsReady) { if (!SD.exists(SPOOL_DIR)) SD.mkdir(SPOOL_DIR); spoolResume(); }
  xTaskCreatePinnedToCore(cloudTask, "cloud", 12288, nullptr, 1, nullptr, CORE_APP);
}

// ── streamed replay source ──────────────────────────────────────────────────
// A ring of CLOUD_PREFETCH_BUFS buffers, filled in order by a fetch task and
// consumed in order by the player. The repository answers a range request in
// ~5 s (a fresh TLS handshake each time), so the ring holds about a megabyte:
// minutes of playback, enough to ride out a slow or failed request. After a
// load or seek the first request is small so playback starts quickly.
// Every buffer is tagged with the seek generation it was filled for; a seek
// bumps the generation, so nothing filled for the old position is ever read.
class CloudSource : public ByteSource {
public:
  static const int N = CLOUD_PREFETCH_BUFS;
  CloudSource(const char* id, size_t size) : size_(size) {
    strlcpy(id_, id, sizeof(id_));
    for (int i = 0; i < N; i++) buf_[i] = (uint8_t*)heap_caps_malloc(CLOUD_PREFETCH_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    g_cloud.aheadBytes = 0;
    xTaskCreatePinnedToCore(fetchTaskEntry, "cloudFetch", 10240, this, 1, &task_, CORE_APP);
  }
  ~CloudSource() override {
    stop_ = true;
    while (task_) vTaskDelay(pdMS_TO_TICKS(10));            // the task deletes itself and clears task_
    for (int i = 0; i < N; i++) free(buf_[i]);
    g_cloud.aheadBytes = 0;
  }
  bool seek(size_t pos) override {
    resetTo_ = pos;
    gen_++;                                                 // invalidates every buffer and any fetch in flight
    reset_ = true;
    cur_ = -1; curPos_ = 0; expect_ = 0;
    return true;
  }
  int read(uint8_t* out, size_t n) override {
    if (cur_ < 0 || curPos_ >= len_[cur_]) {
      if (cur_ >= 0) { state_[cur_] = 0; cur_ = -1; }
      int nxt = expect_;
      bool ready = isReady(nxt);
      if (!ready) {
        if (done_ && !reset_ && allFree()) { waiting_ = false; return 0; }   // true end of recording
        waiting_ = true;
        for (int i = 0; i < 20 && !ready; i++) { vTaskDelay(pdMS_TO_TICKS(10)); ready = isReady(nxt); }
        if (!ready) return 0;                               // caller sees waiting() and retries
      }
      waiting_ = false;
      cur_ = nxt; curPos_ = 0; expect_ = (nxt + 1) % N;
    }
    size_t k = len_[cur_] - curPos_;
    if (k > n) k = n;
    memcpy(out, buf_[cur_] + curPos_, k);
    curPos_ += k;
    return (int)k;
  }
  size_t size() override { return size_; }
  bool waiting() override { return waiting_; }
  const char* name() override { return id_; }

private:
  char     id_[28];
  size_t   size_;
  uint8_t* buf_[N] = {};
  size_t   len_[N] = {};
  volatile int      state_[N] = {};                         // 0 free, 1 filling, 2 ready
  volatile uint32_t bufGen_[N] = {};
  int      cur_ = -1; size_t curPos_ = 0; int expect_ = 0;
  volatile bool stop_ = false, reset_ = false, done_ = false, waiting_ = false;
  volatile uint32_t gen_ = 0;
  size_t   next_ = 0, resetTo_ = 0;
  TaskHandle_t task_ = nullptr;

  bool isReady(int i) const { return state_[i] == 2 && bufGen_[i] == gen_ && !reset_; }
  bool allFree() const { for (int i = 0; i < N; i++) if (state_[i]) return false; return true; }
  void updateAhead() {
    uint32_t a = 0;
    for (int i = 0; i < N; i++) if (state_[i] == 2 && bufGen_[i] == gen_) a += len_[i];
    if (cur_ >= 0 && curPos_ < len_[cur_]) a -= (uint32_t)(curPos_ < len_[cur_] ? curPos_ : len_[cur_]);
    g_cloud.aheadBytes = a;
  }

  static void fetchTaskEntry(void* p) { ((CloudSource*)p)->fetchLoop(); }
  void fetchLoop() {
    int fill = 0;                                           // next buffer to fill; ring order
    bool firstAfterReset = true;
    while (!stop_) {
      if (reset_) { for (int i = 0; i < N; i++) state_[i] = 0; next_ = resetTo_; done_ = false; fill = 0; firstAfterReset = true; reset_ = false; }
      bool didWork = false;
      int i = fill;
      if (state_[i] == 0 && next_ < size_ && !reset_) {
        size_t want = firstAfterReset ? CLOUD_FIRST_BYTES : CLOUD_PREFETCH_BYTES;
        size_t len = size_ - next_;
        if (len > want) len = want;
        len -= len % 16;
        if (!len) { done_ = true; }
        else {
          uint32_t g = gen_;
          size_t at = next_;
          state_[i] = 1;
          int n = cloudFetch(id_, at, len, buf_[i]);
          if (g != gen_ || reset_) { state_[i] = 0; }      // a seek happened meanwhile: data is for the old position
          else if (n > 0) {
            len_[i] = n; bufGen_[i] = g; next_ = at + n; state_[i] = 2; fill = (i + 1) % N; didWork = true;
            firstAfterReset = false;
            if (next_ >= size_) done_ = true;
          }
          else { state_[i] = 0; vTaskDelay(pdMS_TO_TICKS(2000)); }
        }
      }
      if (next_ >= size_) done_ = true;
      updateAhead();
      vTaskDelay(pdMS_TO_TICKS(didWork ? 5 : 30));
    }
    task_ = nullptr;
    vTaskDelete(nullptr);
  }
};
