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
<h2>Recording</h2>
<p><button id=recbtn onclick=recToggle()>Record</button> <span id=recmsg></span></p>
<h2>Recordings on the card</h2><table id=files></table>
<h2>In the repository <button onclick=cloudls()>refresh</button> <button onclick=probe()>test connection</button></h2>
<table id=cloudfiles><tr><td>press refresh to query the repository</td></tr></table>
<h2>Bus devices</h2><table id=devs></table>
<h2>Cloud repository</h2>
<form id=cfg>
<p><label>Base URL<br><input name=cloudUrl size=42 placeholder="https://.../recordings/api"></label></p>
<p><label>Token<br><input name=cloudToken type=password size=42 placeholder="(unchanged)"></label></p>
<p><label>Note on uploads<br><input name=cloudNote size=30 placeholder="boat name"></label>
<label> <input name=cloudDelete type=checkbox value=1> delete local copy after upload</label></p>
<button>Save</button> <span id=cfgmsg></span></form>
<h2>Firmware update</h2>
<form id=ota><input type=file name=fw accept=".bin" required>
<button>Install</button></form><pre id=otamsg></pre>
<script>
async function st(){try{const r=await(await fetch('/api/status')).json();stRec(r);
document.getElementById('st').textContent=
 r.fw+'  up '+Math.floor(r.uptimeS/3600)+'h'+Math.floor(r.uptimeS%3600/60)+'m\n'
 +'CAN '+r.can.state+' '+r.can.rxFps+' fps, '+r.can.loadPct+'% load\n'
 +'Rec '+(r.rec.active?r.rec.name+' ('+r.rec.frames+' frames, part '+r.rec.part+')':'off')
 +'  auto: '+r.auto.state+(r.auto.countdownS?' '+r.auto.countdownS+'s':'')+'\n'
 +'Cloud '+r.cloud.state+(r.cloud.file?' '+r.cloud.file:'')
 +(r.cloud.chunks?' '+r.cloud.chunk+'/'+r.cloud.chunks:'')
 +'  waiting to upload: '+r.cloud.pendingParts+'  uploaded this boot: '+r.cloud.uploads
 +(r.cloud.err?'\nCloud error: '+r.cloud.err:'')+'\n'
 +'Card '+(r.fs.freeMB>2048?(r.fs.freeMB/1024).toFixed(1)+' GB':r.fs.freeMB+' MB')+' free of '
 +(r.fs.totalMB>2048?(r.fs.totalMB/1024).toFixed(1)+' GB':r.fs.totalMB+' MB')+'   WiFi '+(r.net.sta?r.net.ip+' ('+r.net.rssi+' dBm)':'AP mode');
}catch(e){}}
async function files(){try{const r=await(await fetch('/api/files')).json();
const t=document.getElementById('files');
t.innerHTML='<tr><th>name</th><th>size</th><th>frames</th><th>status</th><th></th></tr>'+
r.files.map(f=>'<tr><td>'+f.name+'</td><td>'+(f.size>>10)+' KB</td><td>'+f.frames+
'</td><td>'+(f.recording?'recording':f.cloudId?'&#10003; uploaded':'pending')+
'</td><td><a href="/api/files/download?name='+encodeURIComponent(f.name)+'">get</a> '+
(f.recording?'':'<a href=# onclick="del(\''+f.name+'\');return false">del</a>')+'</td></tr>').join('');
}catch(e){}}
async function del(n){if(!confirm('Delete '+n+'?'))return;
await fetch('/api/files/delete?name='+encodeURIComponent(n),{method:'POST'});files();}
document.getElementById('ota').addEventListener('submit',async ev=>{ev.preventDefault();
const m=document.getElementById('otamsg');m.textContent='uploading...';
const fd=new FormData(ev.target);
try{const r=await(await fetch('/api/ota',{method:'POST',body:fd})).json();
m.textContent=r.ok?'installed - rebooting':'failed: '+r.error;
m.className=r.ok?'':'err';}catch(e){m.textContent='upload failed';m.className='err';}});
async function cfg(){try{const r=await(await fetch('/api/settings')).json();
const f=document.getElementById('cfg');
f.cloudUrl.value=r.cloudUrl;f.cloudNote.value=r.cloudNote;
f.cloudDelete.checked=r.cloudDelete;
f.cloudToken.placeholder=r.tokenSet?'(set - leave empty to keep)':'(not set)';
}catch(e){}}
document.getElementById('cfg').addEventListener('submit',async ev=>{ev.preventDefault();
const f=ev.target,m=document.getElementById('cfgmsg');
const b=new URLSearchParams();
b.set('cloudUrl',f.cloudUrl.value);b.set('cloudNote',f.cloudNote.value);
b.set('cloudDelete',f.cloudDelete.checked?'1':'0');
if(f.cloudToken.value)b.set('cloudToken',f.cloudToken.value);
const r=await(await fetch('/api/settings',{method:'POST',body:b})).json();
m.textContent=r.tokenSet?'saved':'saved (no token yet)';f.cloudToken.value='';cfg();});
let recActive=false;
async function recToggle(){const m=document.getElementById('recmsg');
m.textContent=recActive?'stopping (drains the writer)...':'starting...';
const r=await(await fetch(recActive?'/api/record/stop':'/api/record/start',{method:'POST'})).json();
m.textContent=r.error||'';st();files();}
function stRec(r){recActive=r.rec.active;
document.getElementById('recbtn').textContent=recActive?'Stop recording':'Record';}
async function devs(){try{const r=await(await fetch('/api/devices')).json();
const t=document.getElementById('devs');
t.innerHTML='<tr><th>SA</th><th>model</th><th>serial</th><th>sw</th><th>mfr</th></tr>'+
r.devices.map(d=>'<tr><td>'+d.sa+'</td><td>'+(d.model||'?')+'</td><td>'+(d.serial||'')+
'</td><td>'+(d.sw||'')+'</td><td>'+d.mfr+'</td></tr>').join('');
}catch(e){}}
async function cloudls(){const t=document.getElementById('cloudfiles');
t.innerHTML='<tr><td>querying...</td></tr>';
try{const q=await fetch('/api/cloud/list');const r=await q.json();
if(!q.ok){t.innerHTML='<tr><td class=err>'+(r.error||'failed')+'</td></tr>';return;}
const a=Array.isArray(r)?r:(r.recordings||[]);
t.innerHTML='<tr><th>name</th><th>size</th><th>frames</th><th>uploaded</th><th>device</th><th>notes</th></tr>'+
a.map(f=>'<tr><td>'+(f.name||f.id||'?')+'</td><td>'+(f.size?(f.size>>10)+' KB':'')+
'</td><td>'+(f.frames||'')+'</td><td>'+(f.created?f.created.slice(0,16).replace('T',' '):'')+
'</td><td>'+(f.deviceId||'')+'</td><td>'+(f.notes||'')+(f.engine?' / '+f.engine:'')+'</td></tr>').join('')
||'<tr><td>repository is empty</td></tr>';
}catch(e){t.innerHTML='<tr><td class=err>query failed</td></tr>';}}
async function probe(){const t=document.getElementById('cloudfiles');
t.innerHTML='<tr><td>probing...</td></tr>';
try{const r=await(await fetch('/api/cloud/probe')).json();
t.innerHTML='<tr><td><pre>'+JSON.stringify(r,null,1)+'</pre></td></tr>';}
catch(e){t.innerHTML='<tr><td class=err>probe failed</td></tr>';}}
st();files();cfg();devs();
setInterval(st,2000);setInterval(files,15000);setInterval(devs,15000);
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
