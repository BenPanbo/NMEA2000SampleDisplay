/* ============================================================================
 * Net.h  -  WiFi bring-up: station with access-point fallback, mDNS, NTP
 *
 * Boot: if station credentials exist, try them. If they have not connected
 * after 20 s (or there are none, or "AP always" is set) the access point
 * comes up alongside, and stays up until reboot - nobody wants the network
 * they are configuring the box through to vanish underneath them.
 *
 * THIS FILE IS THE ONLY CALLER OF THE WIFI DRIVER, and every call is made from
 * the loop() task. That is a rule with a history:
 *
 *   The Arduino core auto-reconnects by default, and "network not found" is on
 *   its list of reasons to try again at once. Carry the unit from the house to
 *   the boat and the station therefore sits in "connecting" for ever. In that
 *   state the driver refuses a new configuration outright -
 *       E wifi:sta is connecting, cannot set config
 *   - so WiFi.begin(newSsid, newPass) returns WL_CONNECT_FAILED without the
 *   radio ever hearing the new name. The touch screen typed the boat's network
 *   in, waited, and reported nothing, because nothing had been asked.
 *
 *   The same loop kept the radio scanning 100% of the time whenever no known
 *   network was in range, which at sea is always.
 *
 * So: auto-reconnect is OFF, every attempt goes through netStaStart() (which
 * leaves "connecting" first and checks that the driver accepted the request),
 * retries back off from 15 s to 2 min, and the touch screen asks for things
 * (netJoinRequest, netScanRequest) instead of driving the radio itself from
 * the LVGL thread.
 * ============================================================================ */
#pragma once
#include <WiFi.h>
#include <ESPmDNS.h>
#include <atomic>
#include "ping/ping_sock.h"
#include "GwConfig.h"
#include "GwSettings.h"
#include "RtcShim.h"

// Log through stdout, not Serial. Serial is UART0 only - the "UART" socket.
// stdout also reaches the native "USB" socket, which is the one that gets
// plugged in on the boat, and a log nobody can read diagnoses nothing.
#define NETLOG(...) printf(__VA_ARGS__)

static void netWatchStart();
static void netWatchStop();
static void netWatchTick();

inline bool     g_apUp = false;
inline bool     g_mdnsUp = false;
inline uint32_t s_staAttemptMs = 0;       // when the last attempt was started
inline uint32_t s_staRetryMs   = 0;       // how long to leave it before the next
inline uint32_t s_staDownMs    = 0;       // since when the station has had no link
inline bool     s_wasConnected = false;
inline uint32_t s_staUpMs      = 0;       // since when the station has had a link

#define NET_RETRY_MIN_MS   15000UL
#define NET_RETRY_MAX_MS  120000UL
#define NET_JOIN_LIMIT_MS  30000UL        // a touch-screen join gives up after this
#define NET_JOIN_STALL_MS  12000UL        // an attempt silent this long is restarted

// Why the last attempt ended, straight from the driver. Written on the WiFi
// event task, read everywhere else.
inline std::atomic<uint8_t>  g_netReason{0};
inline std::atomic<uint32_t> g_netAuthFails{0};
inline std::atomic<uint32_t> g_netEndMs{0};        // when the last attempt ended

static bool netReasonIsAuth(uint8_t r) {
  return r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT || r == WIFI_REASON_HANDSHAKE_TIMEOUT ||
         r == WIFI_REASON_AUTH_FAIL || r == WIFI_REASON_MIC_FAILURE;
}

// Plain words for the status line. ASCII only - it is drawn in Montserrat.
// nullptr = no plain words for this one; the caller shows the number.
static const char* netReasonText(uint8_t r) {
  switch (r) {
    case 0:                                  return "no answer";
    case WIFI_REASON_NO_AP_FOUND:            return "network not found";
    case 210: case 211:                      return "security type not accepted";
    case 212:                                return "signal too weak";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_MIC_FAILURE:            return "wrong password?";
    case WIFI_REASON_AUTH_EXPIRE:            return "router did not answer";
    case WIFI_REASON_ASSOC_TOOMANY:          return "router is full";
    case WIFI_REASON_BEACON_TIMEOUT:         return "signal lost";
    default:                                 return nullptr;
  }
}

static void netOnWifiEvent(arduino_event_t* e) {
  if (e->event_id != ARDUINO_EVENT_WIFI_STA_DISCONNECTED) return;
  uint8_t r = e->event_info.wifi_sta_disconnected.reason;
  if (r == WIFI_REASON_ASSOC_LEAVE) return;          // our own disconnect - not news
  g_netReason = r;
  g_netEndMs = millis();
  if (netReasonIsAuth(r)) g_netAuthFails++;
  NETLOG("[net] attempt ended: reason %u (%s)\n", (unsigned)r,
                WiFi.disconnectReasonName((wifi_err_reason_t)r));
}

static void netStartAp() {
  if (g_apUp) return;
  WiFi.mode(g_settings.staSsid[0] ? WIFI_AP_STA : WIFI_AP);
  const char* pw = strlen(g_settings.apPass) >= 8 ? g_settings.apPass : nullptr;   // <8 chars = open AP (WPA2 minimum)
  g_apUp = WiFi.softAP(g_settings.apSsid, pw);
  NETLOG("[net] AP '%s' %s at %s\n", g_settings.apSsid, g_apUp ? "up" : "FAILED",
                WiFi.softAPIP().toString().c_str());
}

static void netStartMdns() {
  if (g_mdnsUp) return;
  if (MDNS.begin(g_settings.hostname)) {
    MDNS.addService("http", "tcp", 80);
    MDNS.addService("canraw", "tcp", g_settings.linkPort);
    if (g_settings.nmeaPort) MDNS.addService("nmea-0183", "tcp", g_settings.nmeaPort);
    g_mdnsUp = true;
    NETLOG("[net] mDNS: http://%s.local/\n", g_settings.hostname);
  }
}

// Power the radio right down and bring it back as it was. The last resort for
// a driver that will not take a request, and the only cure for a wedged scan.
// The access point's name does not survive this, so it is set up again.
static void netRadioCycle() {
  bool ap = g_apUp;
  WiFi.mode(WIFI_OFF);
  delay(150);
  g_apUp = false;
  WiFi.mode(WIFI_STA);
  delay(200);
  if (ap) netStartAp();
}

// Start (or restart) a station attempt with the credentials in g_settings,
// from whatever state the radio is in. Returns false only if the driver would
// not take the request even after a full radio cycle.
static bool netStaStart() {
  if (!g_settings.staSsid[0]) return false;
  wifi_mode_t want = g_apUp ? WIFI_AP_STA : WIFI_STA;
  if (WiFi.getMode() != want) WiFi.mode(want);
  bool ok = false;
  for (int i = 0; i < 4 && !ok; i++) {
    if (i == 3) netRadioCycle();
    WiFi.STA.disconnect();            // leave "connecting", or the new config is refused
    delay(30);
    ok = WiFi.STA.connect(g_settings.staSsid, g_settings.staPass);
    if (!ok) delay(120);
  }
  s_staAttemptMs = millis();
  if (!ok) NETLOG("[net] the radio would not take a connect request\n");
  return ok;
}

inline void netBegin() {
  WiFi.persistent(false);
  WiFi.setHostname(g_settings.hostname);
  WiFi.setSleep(false);                     // latency matters more than the milliwatts on a DIN rail
  WiFi.setAutoReconnect(false);             // see the header: we own every attempt
  WiFi.onEvent(netOnWifiEvent);
  s_staDownMs = millis();
  if (g_settings.staSsid[0]) {
    WiFi.mode(WIFI_STA);
    netStaStart();
    s_staRetryMs = NET_RETRY_MIN_MS;
    NETLOG("[net] connecting to '%s'\n", g_settings.staSsid);
  }
  if (!g_settings.staSsid[0] || g_settings.apAlways) netStartAp();
  if (g_apUp) netStartMdns();
}

// Re-apply after the WiFi settings changed: reconnect STA, refresh AP.
inline void netApply() {
  if (g_apUp) {
    WiFi.softAPdisconnect(true);
    g_apUp = false;
  }
  if (g_mdnsUp) { MDNS.end(); g_mdnsUp = false; }
  WiFi.setHostname(g_settings.hostname);
  if (g_settings.staSsid[0]) {
    netStaStart();
    s_staRetryMs = NET_RETRY_MIN_MS;
  } else {
    WiFi.STA.disconnect();
  }
  s_wasConnected = false;
  s_staDownMs = millis();
  if (!g_settings.staSsid[0] || g_settings.apAlways) netStartAp();
  if (g_apUp) netStartMdns();
}

// ── requests from the touch screen ──────────────────────────────────────────
// The Settings screen runs on the LVGL task. It leaves a request here and
// reads the answer back; loop() does the work in netPoll(). Nothing on the
// LVGL thread waits for the radio any more - the old Connect button held the
// whole display still for twelve seconds.
enum : uint8_t { NJ_NONE, NJ_REQUESTED, NJ_TRYING, NJ_OK, NJ_FAILED };
inline std::atomic<uint8_t> g_netJoin{NJ_NONE};
static char     s_joinSsid[33] = "", s_joinPass[65] = "";   // being tried; saved only if it works
static char     s_prevSsid[33] = "", s_prevPass[65] = "";   // what to go back to if it does not
static uint32_t s_joinStartMs = 0, s_joinTryMs = 0, s_joinAuthBase = 0;
static uint8_t  s_joinTries = 0, s_joinFailReason = 0;

inline void netJoinRequest(const char* ssid, const char* pass) {       // any thread
  uint8_t j = g_netJoin.load();
  if (j == NJ_REQUESTED || j == NJ_TRYING || !ssid || !ssid[0]) return;
  strlcpy(s_joinSsid, ssid, sizeof(s_joinSsid));
  strlcpy(s_joinPass, pass ? pass : "", sizeof(s_joinPass));
  s_joinTries = 0;
  g_netJoin = NJ_REQUESTED;
}

inline std::atomic<uint8_t>  g_netScanState{0};     // 0 idle, 1 requested, 2 running
inline std::atomic<uint32_t> g_netScanGen{0};       // bumps when a new list is ready
static String            s_scanList;
static SemaphoreHandle_t s_scanMux = nullptr;

inline void netScanRequest() { uint8_t idle = 0; g_netScanState.compare_exchange_strong(idle, 1); }

// The newest list, newline-separated and ready for lv_dropdown_set_options().
inline String netScanList() {
  String out;
  if (s_scanMux && xSemaphoreTake(s_scanMux, pdMS_TO_TICKS(200)) == pdTRUE) {
    out = s_scanList;
    xSemaphoreGive(s_scanMux);
  }
  return out;
}

// Deduped, strongest first (scanNetworks sorts by signal on the ESP32).
// A scan cannot start while the station is in the middle of an attempt, so an
// unconnected station is stopped first; the caller restarts it afterwards.
// The first scan after a cold boot can also leave the Arduino wrapper stuck
// reporting "scan running" for ever - only a full radio cycle clears that.
static String netScanRun() {
  bool connected = WiFi.status() == WL_CONNECTED;
  wifi_mode_t m = WiFi.getMode();
  if (m != WIFI_STA && m != WIFI_AP_STA) {
    WiFi.mode(g_apUp ? WIFI_AP_STA : WIFI_STA);
    delay(200);
  }
  if (!connected) { WiFi.STA.disconnect(); delay(50); }

  int n = WiFi.scanNetworks();
  if (n == WIFI_SCAN_FAILED || n == WIFI_SCAN_RUNNING) {
    NETLOG("[net] scan wedged (code=%d) - cycling the radio and retrying\n", n);
    WiFi.scanDelete();
    netRadioCycle();
    n = WiFi.scanNetworks();
  }
  String out;
  if (n < 0) {
    NETLOG("[net] scan failed, code=%d\n", n);
  } else {
    NETLOG("[net] scan found %d network(s)\n", n);
    for (int i = 0; i < n; i++) {
      String s = WiFi.SSID(i);
      if (!s.length()) continue;
      if (("\n" + out + "\n").indexOf("\n" + s + "\n") >= 0) continue;
      if (out.length()) out += '\n';
      out += s;
    }
  }
  WiFi.scanDelete();
  return out;
}

static void netJoinFail(uint8_t reason) {
  s_joinFailReason = reason;
  NETLOG("[net] could not join '%s' (reason %u) - going back to '%s'\n",
                s_joinSsid, (unsigned)reason, s_prevSsid);
  strlcpy(g_settings.staSsid, s_prevSsid, sizeof(g_settings.staSsid));
  strlcpy(g_settings.staPass, s_prevPass, sizeof(g_settings.staPass));
  g_netJoin = NJ_FAILED;
  WiFi.STA.disconnect();
  s_staAttemptMs = millis();
  s_staRetryMs = 2000;                 // pick the old network back up shortly
}

// Every pass of loop(). Cheap unless the touch screen has asked for something.
inline void netPoll() {
  uint32_t now = millis();
  uint8_t j = g_netJoin.load();

  if (j == NJ_REQUESTED) {
    strlcpy(s_prevSsid, g_settings.staSsid, sizeof(s_prevSsid));
    strlcpy(s_prevPass, g_settings.staPass, sizeof(s_prevPass));
    strlcpy(g_settings.staSsid, s_joinSsid, sizeof(g_settings.staSsid));
    strlcpy(g_settings.staPass, s_joinPass, sizeof(g_settings.staPass));
    g_netReason = 0;
    s_joinAuthBase = g_netAuthFails.load();
    s_joinStartMs = s_joinTryMs = now;
    s_joinTries = 1;
    g_netJoin = NJ_TRYING;
    NETLOG("[net] joining '%s'\n", s_joinSsid);
    if (!netStaStart()) netJoinFail(0);
    return;
  }

  if (j == NJ_TRYING) {
    // The 1.5 s floor is there because "connected" can still be the OLD
    // network for a moment after the switch was asked for.
    if (now - s_joinStartMs > 1500 && WiFi.status() == WL_CONNECTED && WiFi.SSID() == s_joinSsid) {
      settingsSave();                                   // writes the pair to "net"
      s_staRetryMs = NET_RETRY_MIN_MS;
      g_netJoin = NJ_OK;
      NETLOG("[net] joined '%s' and saved it\n", s_joinSsid);
    } else if (g_netAuthFails.load() - s_joinAuthBase >= 2) {
      netJoinFail(g_netReason.load());                  // twice refused on the handshake: it is the password
    } else if (now - s_joinStartMs > NET_JOIN_LIMIT_MS) {
      netJoinFail(g_netReason.load());
    } else if (!WiFi.STA.connected()) {
      // Go again once the driver says the attempt is OVER (and a second has
      // passed), never on a timer alone: a timer shorter than a failing
      // handshake restarts every attempt before it can report why it failed.
      // The 500 ms floor ignores whatever our own disconnect stirred up. An
      // attempt that says nothing at all for 12 s is restarted regardless.
      uint32_t endMs = g_netEndMs.load();
      bool ended   = (int32_t)(endMs - s_joinTryMs) > 500 && now - endMs > 1000;
      bool stalled = now - s_joinTryMs > NET_JOIN_STALL_MS;
      if (ended || stalled) {
        s_joinTryMs = now;
        s_joinTries++;
        netStaStart();
      }
    }
    return;
  }

  if (g_netScanState.load() == 1) {
    g_netScanState = 2;
    String l = netScanRun();
    if (!s_scanMux) s_scanMux = xSemaphoreCreateMutex();
    if (s_scanMux && xSemaphoreTake(s_scanMux, portMAX_DELAY) == pdTRUE) {
      s_scanList = l;
      xSemaphoreGive(s_scanMux);
    }
    g_netScanGen++;
    g_netScanState = 0;
    if (WiFi.status() != WL_CONNECTED) { s_staAttemptMs = millis(); s_staRetryMs = 3000; }   // resume the station we stopped
  }
}

// One line for the Settings screen. Returns 0 grey, 1 green, 2 red, 3 amber.
inline int netStatusText(char* out, size_t n) {
  uint8_t j = g_netJoin.load();
  if (j == NJ_REQUESTED || j == NJ_TRYING) {
    if (s_joinTries > 1) {
      // Say why the earlier tries ended while still trying - it is the one
      // piece of evidence the person at the screen can read out.
      uint8_t r = g_netReason.load();
      const char* why = netReasonText(r);
      if (why) snprintf(out, n, "Joining %.32s ... try %u (%s)", s_joinSsid, (unsigned)s_joinTries, why);
      else     snprintf(out, n, "Joining %.32s ... try %u (error %u)", s_joinSsid, (unsigned)s_joinTries, (unsigned)r);
    } else snprintf(out, n, "Joining %.32s ...", s_joinSsid);
    return 3;
  }
  if (WiFi.status() == WL_CONNECTED) {
    snprintf(out, n, "Connected: %.32s   IP %s   %d dBm",
             WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
    return 1;
  }
  if (j == NJ_FAILED) {
    const char* why = netReasonText(s_joinFailReason);
    if (why) snprintf(out, n, "Could not join %.32s: %s", s_joinSsid, why);
    else     snprintf(out, n, "Could not join %.32s (error %u)", s_joinSsid, (unsigned)s_joinFailReason);
    return 2;
  }
  if (g_settings.staSsid[0]) {
    const char* why = netReasonText(g_netReason.load());
    snprintf(out, n, "Not connected - looking for %.32s (%s)", g_settings.staSsid, why ? why : "no link");
    return 0;
  }
  snprintf(out, n, "Not connected - Scan, pick a network, Connect");
  return 0;
}

// 1 Hz from loop().
inline void netTick() {
  uint32_t now = millis();
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected && !s_wasConnected) {
    NETLOG("[net] STA connected: %s (RSSI %d)\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    netStartMdns();
    ntpBegin();
    netWatchStart();
    s_staRetryMs = NET_RETRY_MIN_MS;
    s_staUpMs = now;
  }
  if (!connected && s_wasConnected) {
    NETLOG("[net] STA lost\n");
    netWatchStop();
    s_staDownMs = now;
    // Nobody reconnects for us any more, so go again at once - unless the link
    // went down because an attempt was just started (the watchdog, a join), in
    // which case restarting it would only interrupt it.
    s_staRetryMs = now - s_staAttemptMs > 5000 ? 0 : NET_RETRY_MIN_MS;
  }
  s_wasConnected = connected;
  netWatchTick();

  uint8_t j = g_netJoin.load();
  bool joining = j == NJ_REQUESTED || j == NJ_TRYING;
  // The access point is the way in when there is no other. Once the station
  // has held a link for a minute and nobody is on the AP, it goes away again:
  // it costs internal RAM this board is short of (TLS uploads were being
  // refused for lack of it), and it is a second network with a default
  // password in front of the firmware-update page. It comes back by the rule
  // below if the link is lost.
  if (g_apUp && connected && !g_settings.apAlways && now - s_staUpMs > 60000 &&
      WiFi.softAPgetStationNum() == 0) {
    WiFi.softAPdisconnect(true);
    g_apUp = false;
    NETLOG("[net] station is up - access point closed\n");
  }
  if (g_settings.staSsid[0] && !connected && !g_apUp && now - s_staDownMs > 20000) {
    NETLOG("[net] STA not connected after 20 s - starting AP as well\n");
    netStartAp();
    netStartMdns();
  }
  // Each attempt is a couple of seconds of scanning. Out of range of every
  // known network - which is the normal state under way - that settles at one
  // look every two minutes instead of the radio never resting.
  if (g_settings.staSsid[0] && !connected && !joining && g_netScanState.load() == 0 &&
      now - s_staAttemptMs >= s_staRetryMs) {
    netStaStart();
    s_staRetryMs = s_staRetryMs < NET_RETRY_MIN_MS ? NET_RETRY_MIN_MS
                 : (s_staRetryMs * 2 > NET_RETRY_MAX_MS ? NET_RETRY_MAX_MS : s_staRetryMs * 2);
  }
}

// ── network watchdog ────────────────────────────────────────────────────────
// Seen in the field: the box stops answering everything on the network while
// every task keeps running and neither CPU watchdog fires - the WiFi/TCP stack
// alone is dead. Ping the gateway every 5 s. If it has answered at least once
// since boot (so we know it answers pings at all) and then goes silent for
// 60 s with no other traffic seen either, reconnect WiFi; if that does not
// bring it back within another 60 s, restart with a note that survives the
// reboot and shows on the Device card.
static esp_ping_handle_t s_ping = nullptr;
static volatile uint32_t s_pingOk = 0, s_pingFail = 0, s_pingOkMs = 0;
static bool     s_pingEverOk = false;
static uint8_t  s_netStage = 0;
static uint32_t s_netStageMs = 0;
inline uint32_t g_netReconnects = 0;

static void pingOkCb(esp_ping_handle_t, void*)   { s_pingOk++; s_pingOkMs = millis(); s_pingEverOk = true; }
static void pingFailCb(esp_ping_handle_t, void*) { s_pingFail++; }

static void netWatchStart() {
  if (s_ping) return;
  IPAddress gw = WiFi.gatewayIP();
  if ((uint32_t)gw == 0) return;
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  cfg.target_addr.type = IPADDR_TYPE_V4;
  cfg.target_addr.u_addr.ip4.addr = (uint32_t)gw;
  cfg.count = ESP_PING_COUNT_INFINITE;
  cfg.interval_ms = 3000;
  cfg.timeout_ms = 1500;
  cfg.task_stack_size = 3072;
  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_success = pingOkCb;
  cbs.on_ping_timeout = pingFailCb;
  if (esp_ping_new_session(&cfg, &cbs, &s_ping) == ESP_OK) esp_ping_start(s_ping);
  else s_ping = nullptr;
  s_pingOkMs = millis();
  s_netStage = 0;
}
static void netWatchStop() {
  if (!s_ping) return;
  esp_ping_stop(s_ping);
  esp_ping_delete_session(s_ping);
  s_ping = nullptr;
}
static void netWatchTick() {
  if (!s_ping || !s_pingEverOk || WiFi.status() != WL_CONNECTED) return;
  uint32_t now = millis();
  uint32_t quiet = now - s_pingOkMs;
  uint32_t idle  = now - g_netActivityMs;
  // Seen live: the association dies silently (status still "connected"), pings
  // and all sockets stop, and a reconnect brings it straight back. 20 s of
  // silence with no traffic is already far beyond any normal gap.
  if (quiet < 20000 || idle < 20000) { s_netStage = 0; return; }
  if (s_netStage == 0) {
    NETLOG("[net] gateway silent 20 s and no traffic - reconnecting WiFi\n");
    g_netReconnects++;
    netWatchStop();
    netStaStart();
    s_netStage = 1; s_netStageMs = now;
    s_pingOkMs = now;
  } else if (now - s_netStageMs > 45000) {
    // CANLogger-Playback restarts the whole box here, and on a headless DIN
    // rail that is the right call. This firmware is the chartplotter at the
    // helm: nothing about a dead marina hotspot justifies blanking the chart
    // underway. Tear WiFi down and let the normal retry ladder rebuild it.
    NETLOG("[net] still dead after reconnect - cycling WiFi, NOT restarting\n");
    strlcpy(g_softResetNote, "network stack dead - wifi cycled", sizeof(g_softResetNote));
    g_netReconnects++;
    netRadioCycle();
    netStaStart();
    s_netStage = 0;
    s_pingEverOk = false;             // re-prove the gateway answers before watching again
    netWatchStop();
  }
}

inline IPAddress netBroadcastIp() {
  if (WiFi.status() == WL_CONNECTED) return WiFi.broadcastIP();
  return WiFi.softAPBroadcastIP();
}
