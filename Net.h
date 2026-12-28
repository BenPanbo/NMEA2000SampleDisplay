/* ============================================================================
 * Net.h  -  WiFi bring-up: station with access-point fallback, mDNS, NTP
 *
 * Boot: if station credentials exist, try them. If they have not connected
 * after 20 s (or there are none, or "AP always" is set) the access point
 * comes up alongside, and stays up until reboot - nobody wants the network
 * they are configuring the box through to vanish underneath them. The
 * station keeps retrying in the background either way.
 * ============================================================================ */
#pragma once
#include <WiFi.h>
#include <ESPmDNS.h>
#include "ping/ping_sock.h"
#include "GwConfig.h"
#include "GwSettings.h"
#include "RtcShim.h"

static void netWatchStart();
static void netWatchStop();
static void netWatchTick();

inline bool     g_apUp = false;
inline bool     g_mdnsUp = false;
inline uint32_t s_staAttemptMs = 0;
inline bool     s_wasConnected = false;

static void netStartAp() {
  if (g_apUp) return;
  WiFi.mode(g_settings.staSsid[0] ? WIFI_AP_STA : WIFI_AP);
  const char* pw = strlen(g_settings.apPass) >= 8 ? g_settings.apPass : nullptr;   // <8 chars = open AP (WPA2 minimum)
  g_apUp = WiFi.softAP(g_settings.apSsid, pw);
  Serial.printf("[net] AP '%s' %s at %s\n", g_settings.apSsid, g_apUp ? "up" : "FAILED",
                WiFi.softAPIP().toString().c_str());
}

static void netStartMdns() {
  if (g_mdnsUp) return;
  if (MDNS.begin(g_settings.hostname)) {
    MDNS.addService("http", "tcp", 80);
    MDNS.addService("canraw", "tcp", g_settings.linkPort);
    if (g_settings.nmeaPort) MDNS.addService("nmea-0183", "tcp", g_settings.nmeaPort);
    g_mdnsUp = true;
    Serial.printf("[net] mDNS: http://%s.local/\n", g_settings.hostname);
  }
}

inline void netBegin() {
  WiFi.persistent(false);
  WiFi.setHostname(g_settings.hostname);
  WiFi.setSleep(false);                     // latency matters more than the milliwatts on a DIN rail
  if (g_settings.staSsid[0]) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(g_settings.staSsid, g_settings.staPass);
    s_staAttemptMs = millis();
    Serial.printf("[net] connecting to '%s'\n", g_settings.staSsid);
  }
  if (!g_settings.staSsid[0] || g_settings.apAlways) netStartAp();
  if (g_apUp) netStartMdns();
}

// Re-apply after the user changed WiFi settings: reconnect STA, refresh AP.
inline void netApply() {
  if (g_apUp) {
    WiFi.softAPdisconnect(true);
    g_apUp = false;
  }
  if (g_mdnsUp) { MDNS.end(); g_mdnsUp = false; }
  WiFi.setHostname(g_settings.hostname);
  if (g_settings.staSsid[0]) {
    WiFi.disconnect(false);
    WiFi.mode(WIFI_STA);
    WiFi.begin(g_settings.staSsid, g_settings.staPass);
    s_staAttemptMs = millis();
  } else {
    WiFi.disconnect(true);
  }
  s_wasConnected = false;
  if (!g_settings.staSsid[0] || g_settings.apAlways) netStartAp();
  if (g_apUp) netStartMdns();
}

// 1 Hz from loop().
inline void netTick() {
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected && !s_wasConnected) {
    Serial.printf("[net] STA connected: %s (RSSI %d)\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    netStartMdns();
    ntpBegin();
    netWatchStart();
  }
  if (!connected && s_wasConnected) { Serial.println("[net] STA lost"); netWatchStop(); }
  s_wasConnected = connected;
  netWatchTick();

  if (g_settings.staSsid[0] && !connected && !g_apUp && millis() - s_staAttemptMs > 20000) {
    Serial.println("[net] STA not connected after 20 s - starting AP as well");
    netStartAp();
    netStartMdns();
  }
  if (g_settings.staSsid[0] && !connected && millis() - s_staAttemptMs > 30000) {
    WiFi.begin(g_settings.staSsid, g_settings.staPass);      // periodic retry
    s_staAttemptMs = millis();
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
    Serial.println("[net] gateway silent 20 s and no traffic - reconnecting WiFi");
    g_netReconnects++;
    netWatchStop();
    WiFi.disconnect(false);
    WiFi.begin(g_settings.staSsid, g_settings.staPass);
    s_staAttemptMs = now;
    s_netStage = 1; s_netStageMs = now;
    s_pingOkMs = now;
  } else if (now - s_netStageMs > 45000) {
    // CANLogger-Playback restarts the whole box here, and on a headless DIN
    // rail that is the right call. This firmware is the chartplotter at the
    // helm: nothing about a dead marina hotspot justifies blanking the chart
    // underway. Tear WiFi down and let the normal retry ladder rebuild it.
    Serial.println("[net] still dead after reconnect - cycling WiFi, NOT restarting");
    strlcpy(g_softResetNote, "network stack dead - wifi cycled", sizeof(g_softResetNote));
    g_netReconnects++;
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    delay(50);
    WiFi.mode(g_apUp ? WIFI_AP_STA : WIFI_STA);
    WiFi.begin(g_settings.staSsid, g_settings.staPass);
    s_staAttemptMs = now;
    s_netStage = 0;
    s_pingEverOk = false;             // re-prove the gateway answers before watching again
    netWatchStop();
  }
}

inline IPAddress netBroadcastIp() {
  if (WiFi.status() == WL_CONNECTED) return WiFi.broadcastIP();
  return WiFi.softAPBroadcastIP();
}
