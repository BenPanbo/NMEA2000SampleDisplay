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
#include <ArduinoJson.h>
#include "GwConfig.h"
#include "GwSettings.h"
#include "RtcShim.h"
#include "CanBus.h"
#include "Storage.h"
#include "Recorder.h"
#include "Cloud.h"
#include "Net.h"
#include "AutoLog.h"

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

  JsonObject au = d["auto"].to<JsonObject>();
  au["state"] = g_auto.state;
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
  fs["totalMB"] = (uint32_t)(fsTotal() >> 20);
  fs["usedMB"]  = (uint32_t)(fsUsed() >> 20);

  JsonObject net = d["net"].to<JsonObject>();
  net["sta"] = WiFi.status() == WL_CONNECTED;
  net["ip"] = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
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

// ── manual record ───────────────────────────────────────────────────────────
static void handleRecStart() {
  if (recStart()) sendOk();
  else sendErr(409, g_rec.lastError);
}
static void handleRecStop() {
  recStop();
  sendOk();
}

// ── OTA ─────────────────────────────────────────────────────────────────────
// Ported verbatim from CANLogger-Playback (minus the player it had to stop).
static void handleOtaData() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    s_otaOk = false; s_otaErr = "";
    if (g_rec.active) { s_otaErr = "stop recording first"; return; }
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) s_otaErr = Update.errorString();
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
// A plain interim page: live status, the file list, an OTA form. The full
// CANLogger web app replaces this when the player comes over.
static const char INDEX_MIN[] PROGMEM = R"html(<!DOCTYPE html>
<html><head><meta name=viewport content="width=device-width,initial-scale=1">
<title>N2K Display</title><style>
body{font-family:system-ui;margin:1.2em;background:#111;color:#ddd;max-width:720px}
h1{font-size:1.2em} h2{font-size:1em;color:#8ac;margin-top:1.4em}
table{border-collapse:collapse;width:100%} td,th{padding:4px 8px;text-align:left;border-bottom:1px solid #333}
a{color:#8ac} pre{white-space:pre-wrap;color:#9c9} .err{color:#e88}
input,button{font-size:1em;padding:6px}
</style></head><body>
<h1>NMEA 2000 Display</h1>
<pre id=st>loading...</pre>
<h2>Recordings</h2><table id=files></table>
<h2>Firmware update</h2>
<form id=ota><input type=file name=fw accept=".bin" required>
<button>Install</button></form><pre id=otamsg></pre>
<script>
async function st(){try{const r=await(await fetch('/api/status')).json();
document.getElementById('st').textContent=
 r.fw+'  up '+Math.floor(r.uptimeS/3600)+'h'+Math.floor(r.uptimeS%3600/60)+'m\n'
 +'CAN '+r.can.state+' '+r.can.rxFps+' fps, '+r.can.loadPct+'% load\n'
 +'Rec '+(r.rec.active?r.rec.name+' ('+r.rec.frames+' frames, part '+r.rec.part+')':'off')
 +'  auto: '+r.auto.state+(r.auto.countdownS?' '+r.auto.countdownS+'s':'')+'\n'
 +'Cloud '+r.cloud.state+(r.cloud.file?' '+r.cloud.file:'')
 +(r.cloud.chunks?' '+r.cloud.chunk+'/'+r.cloud.chunks:'')
 +'  pending parts: '+r.cloud.pendingParts+'  uploaded: '+r.cloud.uploads
 +(r.cloud.err?'\nCloud error: '+r.cloud.err:'')+'\n'
 +'Card '+r.fs.usedMB+'/'+r.fs.totalMB+' MB   WiFi '+(r.net.sta?r.net.ip+' ('+r.net.rssi+' dBm)':'AP mode');
}catch(e){}}
async function files(){try{const r=await(await fetch('/api/files')).json();
const t=document.getElementById('files');
t.innerHTML='<tr><th>name</th><th>size</th><th>frames</th><th></th></tr>'+
r.files.map(f=>'<tr><td>'+f.name+(f.cloudId?' &#9729;':'')+'</td><td>'+(f.size>>10)+' KB</td><td>'+f.frames+
'</td><td><a href="/api/files/download?name='+encodeURIComponent(f.name)+'">get</a> '+
(f.recording?'(recording)':'<a href=# onclick="del(\''+f.name+'\');return false">del</a>')+'</td></tr>').join('');
}catch(e){}}
async function del(n){if(!confirm('Delete '+n+'?'))return;
await fetch('/api/files/delete?name='+encodeURIComponent(n),{method:'POST'});files();}
document.getElementById('ota').addEventListener('submit',async ev=>{ev.preventDefault();
const m=document.getElementById('otamsg');m.textContent='uploading...';
const fd=new FormData(ev.target);
try{const r=await(await fetch('/api/ota',{method:'POST',body:fd})).json();
m.textContent=r.ok?'installed - rebooting':'failed: '+r.error;
m.className=r.ok?'':'err';}catch(e){m.textContent='upload failed';m.className='err';}});
st();files();setInterval(st,2000);setInterval(files,15000);
</script></body></html>)html";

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
