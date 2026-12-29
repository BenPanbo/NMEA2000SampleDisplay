/* ============================================================================
 * WebSrv.h  -  the display's web face: status, recordings, firmware updates
 *
 * A deliberately slim subset of CANLogger-Playback's WebUI.h, keeping its API
 * shapes (/api/status, /api/files, ...) so the full web page can move over in
 * a later pass without clients changing. What earned a place in this pass is
 * what a permanently-installed display needs from across the cabin:
 *
 *   - status JSON: CAN, recorder, auto-trip, cloud, card, network
 *   - the recordings list, download and delete
 *   - record start/stop by hand (the automatic detector does the real work)
 *   - OTA firmware upload - the reason this file exists at all. Export the
 *     .bin (Sketch > Export Compiled Binary), browse to /, upload. The unit
 *     refuses while recording: a flash write mid-trip is how parts get lost.
 *   - reboot
 *
 * No replay routes yet, on purpose: the player is not ported, and this unit
 * lives on the live backbone where replay needs an interlock before it needs
 * an endpoint.
 * ============================================================================ */
#pragma once
#include <WebServer.h>
#include <Update.h>
#include "esp_ota_ops.h"
#include <ArduinoJson.h>
#include "GwConfig.h"
#include "GwSettings.h"
#include "WebPage.h"
#include "RtcShim.h"
#include "CanBus.h"
#include "Storage.h"
#include "Recorder.h"
#include "Cloud.h"
#include "Net.h"
#include "AutoLog.h"
#include <N2kDeviceList.h>

// Set by the .ino once the device list exists (it is created on the n2k task
// after Open()). Reading it from here crosses tasks; the fields served are
// the product-information strings, which are written once when a device
// answers 126996 and stable after - the same precedent the naming screen has
// relied on all along.
inline tN2kDeviceList* g_webDevList = nullptr;

inline WebServer server(80);

static bool     s_rebootPending = false;
static uint32_t s_rebootAt = 0;
static String   s_otaErr;
static bool     s_otaOk = false;

static void sendJson(JsonDocument& d, int code = 200) {
  String body;
  serializeJson(d, body);
  server.send(code, "application/json", body);
  g_netActivityMs = millis();
}
static void sendOk() { JsonDocument d; d["ok"] = true; sendJson(d); }
static void sendErr(int code, const char* msg) { JsonDocument d; d["error"] = msg; sendJson(d, code); }

// ── status ──────────────────────────────────────────────────────────────────
static void handleStatus() {
  JsonDocument d;
  d["fw"] = FW_NAME " " FW_VERSION;
  d["ota"] = esp_ota_get_next_update_partition(NULL) != NULL;   // false = flashed with a no-OTA partition table
  d["uptimeS"] = millis() / 1000;

  JsonObject can = d["can"].to<JsonObject>();
  can["state"] = canStateName(g_can.state);
  can["kbps"] = g_can.kbps;
  can["rxFps"] = g_can.rxFps;
  can["loadPct"] = g_can.loadPct;
  can["busOff"] = g_can.busOffCount;

  JsonObject rec = d["rec"].to<JsonObject>();
  rec["active"] = g_rec.active;
  rec["name"] = g_rec.name;
  rec["frames"] = g_rec.frames;
  rec["bytes"] = g_rec.bytes;
  rec["drops"] = g_rec.drops;
  rec["part"] = g_rec.part;
  rec["error"] = g_rec.lastError;
  rec["trip"] = g_rec.autoTrip;
  if (g_rec.active) {
    uint32_t el = (uint32_t)((esp_timer_get_time() - g_rec.startUs) / 1000000);
    rec["elapsedS"] = el;
    rec["avgFps"] = el ? (float)g_rec.frames / el : 0;       // over the whole recording
    rec["fps"] = g_rec.fps;                                  // the last second
    rec["bps"] = (uint32_t)g_rec.rateBps;                    // bytes/s to the card, smoothed
    rec["sources"] = g_rec.srcCount;
    rec["pgns"] = g_rec.pgnCount;
    rec["proto"] = g_rec.proto;
    rec["cardLastsS"] = g_rec.remainingS;
    if (g_rec.autoTrip && g_rec.segEndEpoch && timeValid()) {
      int32_t left = (int32_t)(g_rec.segEndEpoch - (uint32_t)time(nullptr));
      rec["nextPartS"] = left > 0 ? left : 0;
    }
  }
  if (g_rec.endName[0]) {                                    // how the previous one ended - survives the next start
    JsonObject le = rec["lastEnd"].to<JsonObject>();
    le["name"] = g_rec.endName;
    le["why"] = g_rec.endWhy;
    le["error"] = g_rec.endError;
    le["frames"] = g_rec.endFrames;
    le["agoS"] = millis() / 1000 - g_rec.endUptimeS;
  }

  JsonObject au = d["auto"].to<JsonObject>();
  au["state"] = g_auto.state;
  au["restarts"] = g_auto.restarts;
  au["countdownS"] = g_auto.countdownS;

  JsonObject cl = d["cloud"].to<JsonObject>();
  cl["state"] = g_cloud.state;
  cl["file"] = g_cloud.file;
  cl["chunk"] = g_cloud.chunk;
  cl["chunks"] = g_cloud.chunks;
  cl["pendingParts"] = g_cloud.pending;
  cl["uploads"] = g_cloud.uploads;
  cl["fails"] = g_cloud.fails;
  cl["err"] = g_cloud.err;

  JsonObject fs = d["fs"].to<JsonObject>();
  fs["ready"] = g_fsReady;
  { uint64_t t = fsTotal(), u = fsUsed();     // one pair of card queries, not three
    fs["totalMB"] = (uint32_t)(t >> 20);
    fs["usedMB"]  = (uint32_t)(u >> 20);
    fs["freeMB"]  = (uint32_t)((t > u ? t - u : 0) >> 20); }

  JsonObject net = d["net"].to<JsonObject>();
  net["sta"] = WiFi.status() == WL_CONNECTED;
  net["ip"] = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
  net["ap"] = g_apUp;
  // Internal RAM is the scarce thing on this board; keep it where it can be
  // read without a serial cable.
  JsonObject mem = d["mem"].to<JsonObject>();
  mem["free"]    = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  mem["block"]   = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  mem["minFree"] = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  mem["psram"]   = (uint32_t)ESP.getFreePsram();
  net["rssi"] = WiFi.RSSI();
  net["hostname"] = g_settings.hostname;
  sendJson(d);
}

// ── recordings ──────────────────────────────────────────────────────────────
static void handleFiles() {
  JsonDocument d;
  JsonArray arr = d["files"].to<JsonArray>();
  d["scanning"] = g_metaScanning;
  if (g_fsReady) {
    File dir = SD.open(REC_DIR);
    File f;
    while (dir && (f = dir.openNextFile())) {
      String nm = f.name();
      size_t sz = f.size();
      bool isDir = f.isDirectory();
      f.close();
      if (isDir || !isLogName(nm.c_str())) continue;
      LogMeta m;
      metaRead(nm.c_str(), m);
      JsonObject o = arr.add<JsonObject>();
      o["name"] = nm;
      o["size"] = (uint32_t)sz;
      o["frames"] = m.frames;
      o["durationMs"] = m.durationMs;
      o["proto"] = m.proto;
      o["recording"] = g_rec.active && nm == g_rec.name;
      if (m.cloudId[0]) o["cloudId"] = m.cloudId;
    }
    if (dir) dir.close();
  }
  sendJson(d);
}

static void handleDownload() {
  if (!server.hasArg("name")) return sendErr(400, "name?");
  String nm = server.arg("name");
  if (!safeName(nm.c_str())) return sendErr(400, "bad name");
  File f = SD.open(recPath(nm.c_str()), FILE_READ);
  if (!f) return sendErr(404, "no such file");
  server.sendHeader("Content-Disposition", String("attachment; filename=\"") + nm + "\"");
  server.streamFile(f, "application/octet-stream");
  f.close();
  g_netActivityMs = millis();
}

static void handleDelete() {
  if (!server.hasArg("name")) return sendErr(400, "name?");
  String nm = server.arg("name");
  if (!safeName(nm.c_str())) return sendErr(400, "bad name");
  if (g_rec.active && nm == g_rec.name) return sendErr(409, "recording");
  storageDelete(nm.c_str());
  sendOk();
}

// ── the bus device list ─────────────────────────────────────────────────────
static void handleDevices() {
  JsonDocument d;
  JsonArray arr = d["devices"].to<JsonArray>();
  if (g_webDevList) {
    for (int sa = 0; sa < 254; sa++) {
      const tNMEA2000::tDevice* dev = g_webDevList->FindDeviceBySource(sa);
      if (!dev) continue;
      JsonObject o = arr.add<JsonObject>();
      o["sa"] = sa;
      o["model"] = dev->GetModelID();
      o["serial"] = dev->GetModelSerialCode();
      o["sw"] = dev->GetSwCode();
      o["mfr"] = dev->GetManufacturerCode();
      o["mfrInfo"] = dev->GetManufacturerInformation();
      o["product"] = dev->GetProductCode();
      o["function"] = dev->GetDeviceFunction();
      o["class"] = dev->GetDeviceClass();
    }
  }
  sendJson(d);
}

// ── what the repository holds ───────────────────────────────────────────────
// Proxies the server's own list through the one HTTPS connection. Fetched on
// demand (a button), not polled: every call is a TLS round trip and ~40 KB of
// heap while it runs.
static void handleCloudList() {
  if (!cloudConfigured()) { sendErr(409, "repository not configured"); return; }
  int n = cloudList(s_listBuf, CLOUD_LIST_BYTES);   // Cloud.h's PSRAM buffer
  if (n < 0) { sendErr(502, g_cloud.err); return; }
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", (const char*)s_listBuf);
  g_netActivityMs = millis();
}

// Diagnostics: one GET against the repository, reporting exactly what the
// device saw - HTTP code (negative = never connected), round-trip time, and
// the heap situation at that moment. Ported from CANLogger because "why can
// this box not reach the server" is unanswerable from a one-line error, and
// on THIS unit the leading suspect is internal RAM: the TLS handshake wants
// ~45 KB in large pieces, and a display's internal heap is far busier than a
// DIN-rail box's.
static void handleCloudProbe() {
  CloudReq q; q.path = "/recordings";
  uint32_t blockBefore = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  bool ok = cloudDo(q);
  JsonDocument d;
  d["ok"] = ok;
  d["code"] = q.code;
  d["ms"] = g_cloud.lastMs;
  d["err"] = g_cloud.err;
  d["resp"] = q.resp.substring(0, 300);
  d["heap"] = ESP.getFreeHeap();
  d["blockBefore"] = blockBefore;
  d["blockAfter"] = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  d["rssi"] = WiFi.RSSI();
  sendJson(d);
}

// ── settings: the cloud repository ──────────────────────────────────────────
// The token is write-only: the GET reports whether one is set, never its
// value. A boat's web page gets read over marina WiFi by whoever is curious,
// and a bearer token in a GET response is a bearer token in their browser
// cache. Saving with the token field empty keeps the stored one.
static void handleSettingsGet() {
  JsonDocument d;
  d["cloudUrl"] = g_settings.cloudUrl;
  d["cloudNote"] = g_settings.cloudNote;
  d["tokenSet"] = g_settings.cloudToken[0] != 0;
  d["cloudDelete"] = g_settings.cloudDelete;
  d["autoRec"] = g_settings.autoRec;
  d["autoKn10"] = g_settings.autoKn10;
  d["autoStopMin"] = g_settings.autoStopMin;
  sendJson(d);
}
static void handleSettingsPost() {
  if (server.hasArg("cloudUrl"))
    strlcpy(g_settings.cloudUrl, server.arg("cloudUrl").c_str(), sizeof(g_settings.cloudUrl));
  if (server.hasArg("cloudNote"))
    strlcpy(g_settings.cloudNote, server.arg("cloudNote").c_str(), sizeof(g_settings.cloudNote));
  if (server.hasArg("cloudToken") && server.arg("cloudToken").length())
    strlcpy(g_settings.cloudToken, server.arg("cloudToken").c_str(), sizeof(g_settings.cloudToken));
  if (server.hasArg("cloudDelete"))
    g_settings.cloudDelete = server.arg("cloudDelete") == "1";
  settingsSave();
  handleSettingsGet();               // echo the result so the page can redraw
}

// ── manual record ───────────────────────────────────────────────────────────
static void handleRecStart() {
  if (recStart()) sendOk();
  else sendErr(409, g_rec.lastError);
}
static void handleRecStop() {
  g_rec.userStop = true;               // a person asked: the underway detector stays off until the boat stops
  recStop("stopped from the web page");
  sendOk();
}

// ── OTA ─────────────────────────────────────────────────────────────────────
// Ported verbatim from CANLogger-Playback (minus the player it had to stop).
static void handleOtaData() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    s_otaOk = false; s_otaErr = "";
    if (g_rec.active) { s_otaErr = "stop recording first"; return; }
    // No second app slot means the unit was flashed over USB with a no-OTA
    // partition scheme. Say so, and what to do - "Partition Could Not be
    // Found" sent nobody anywhere.
    if (!esp_ota_get_next_update_partition(NULL))
      s_otaErr = "this unit has no second firmware slot - upload once over USB (the sketch's partitions.csv restores it), then updates over WiFi work again";
    else if (!Update.begin(UPDATE_SIZE_UNKNOWN)) s_otaErr = Update.errorString();
    else Serial.printf("[ota] start: %s\n", up.filename.c_str());
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (s_otaErr.isEmpty() && Update.write(up.buf, up.currentSize) != up.currentSize)
      s_otaErr = Update.errorString();
  } else if (up.status == UPLOAD_FILE_END) {
    if (s_otaErr.isEmpty()) {
      if (Update.end(true)) { s_otaOk = true; Serial.printf("[ota] done: %u bytes\n", (unsigned)up.totalSize); }
      else s_otaErr = Update.errorString();
    }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    s_otaErr = "aborted";
  }
}
static void handleOtaDone() {
  JsonDocument d;
  d["ok"] = s_otaOk;
  if (!s_otaOk) d["error"] = s_otaErr.length() ? s_otaErr : "update failed";
  sendJson(d, s_otaOk ? 200 : 500);
  if (s_otaOk) { s_rebootPending = true; s_rebootAt = millis() + 500; }
}

// ── the page ────────────────────────────────────────────────────────────────
// Lives in WebPage.h (INDEX_MIN), so the markup can be read and previewed on
// its own.

// ── wiring ──────────────────────────────────────────────────────────────────
inline void webBegin() {
  server.on("/", HTTP_GET, []() {
    server.sendHeader("Cache-Control", "no-cache");
    server.send_P(200, "text/html", INDEX_MIN);
    g_netActivityMs = millis();
  });
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/files", HTTP_GET, handleFiles);
  server.on("/api/files/download", HTTP_GET, handleDownload);
  server.on("/api/files/delete", HTTP_POST, handleDelete);
  server.on("/api/devices", HTTP_GET, handleDevices);
  server.on("/api/cloud/list", HTTP_GET, handleCloudList);
  server.on("/api/cloud/probe", HTTP_GET, handleCloudProbe);
  server.on("/api/settings", HTTP_GET, handleSettingsGet);
  server.on("/api/settings", HTTP_POST, handleSettingsPost);
  server.on("/api/record/start", HTTP_POST, handleRecStart);
  server.on("/api/record/stop", HTTP_POST, handleRecStop);
  server.on("/api/ota", HTTP_POST, handleOtaDone, handleOtaData);
  server.on("/api/reboot", HTTP_POST, []() { sendOk(); s_rebootPending = true; s_rebootAt = millis() + 300; });
  server.onNotFound([]() { sendErr(404, "no such route"); });
  server.begin();
  Serial.println("[web] http server up on port 80");
}

inline void webHandle() {
  server.handleClient();
  if (s_rebootPending && (int32_t)(millis() - s_rebootAt) >= 0) {
    Serial.println("[web] rebooting");
    delay(100);
    ESP.restart();
  }
}
