/* ============================================================================
 * Config.h  -  NVS-backed WiFi config
 *
 * WiFi credentials in NVS (edited from the touchscreen Settings screen) plus
 * the scan/connect helpers Settings.h builds on.
 *
 * WiFi is NOT part of the boat data path - every value on this display comes
 * off the NMEA 2000 backbone. Its only job is letting NTP set the RTC, so the
 * clock in the status strip is right. The device is fully functional with no
 * network configured, which is the normal state offshore.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>

/* ── which Waveshare panel this build targets ────────────────────────────────
 *
 * Two boards, one firmware. The display side needs NO switch at all: the 5"
 * and 7" panels are the same 800x480 glass electrically - identical RGB pins,
 * timings, GT911 touch and CH422G expander (the panel library's two board
 * files differ only in their name string). What differs is where CAN lives:
 *
 *   LCD-5   dedicated transceiver on GPIO15 (TX) / GPIO16 (RX)
 *   LCD-7   transceiver shares GPIO20 (TX) / GPIO19 (RX) with native USB,
 *           behind a mux the CH422G drives: EXIO5 HIGH routes CAN, LOW routes
 *           USB. Verified against Waveshare's own TWAI demo, which raises
 *           USB_SEL before installing the driver - the wiki's prose is
 *           ambiguous enough that the demo is the reference.
 *
 * Build for the 7" by uncommenting the define below (or passing
 * -DN2K_BOARD_LCD7), and selecting the matching board in the IDE:
 * "Waveshare ESP32-S3-Touch-LCD-7". Two things follow from the shared pins:
 * while this firmware runs on the 7", the USB-C port is power-only (its data
 * lines belong to the bus), and flashing still works because the mux reverts
 * to USB at reset. Serial debug is on UART0 either way.
 *
 * Powering the 7": Type-C 5 V ONLY - there is no wide-voltage input on this
 * board, and boat 12 V applied directly will destroy it. Use a 12V-to-5V
 * USB-C buck rated for 2 A or more.
 */
// #define N2K_BOARD_LCD7

#ifdef N2K_BOARD_LCD7
  #define N2K_TWAI_TX_PIN  GPIO_NUM_20
  #define N2K_TWAI_RX_PIN  GPIO_NUM_19
  #define N2K_CAN_SEL_EXIO 5             // CH422G EXIO5: HIGH = CAN, LOW = USB
#endif

struct DeviceConfig {
  String wifiSsid;
  String wifiPass;
};

inline DeviceConfig cfg;   // single global config instance

// ── NVS persistence ─────────────────────────────────────────────────────────
inline void configLoad() {
  Preferences p; p.begin("net", /*readOnly=*/true);
  cfg.wifiSsid = p.getString("ssid", "");
  cfg.wifiPass = p.getString("pass", "");
  p.end();
}

inline void configSave() {
  Preferences p; p.begin("net", /*readOnly=*/false);
  p.putString("ssid", cfg.wifiSsid);
  p.putString("pass", cfg.wifiPass);
  p.end();
}

inline bool wifiApply(const String& ssid, const String& pass, uint32_t timeoutMs = 12000) {
  if (!ssid.length()) return false;
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) delay(200);
  return WiFi.status() == WL_CONNECTED;
}

// Newline-separated SSIDs, ready for lv_dropdown_set_options(). Deduped, sorted
// by signal (scanNetworks returns strongest-first by default on ESP32).
//
// IMPORTANT #1: scanNetworks() silently returns empty (no error, nothing to
// catch) if the radio isn't already in STA/AP_STA mode. wifiApply() sets that
// mode, but it only runs at boot if a WiFi SSID is already saved in NVS. On a
// fresh unit (or right after an EraseFlash wipe) there's no saved SSID yet, so
// Scan was silently finding nothing - mode was never set. We force STA mode
// here so Scan works standalone regardless of whether WiFi has ever been
// configured.
//
// IMPORTANT #2: on a cold boot, the VERY FIRST scan attempt can land while the
// radio is still finishing its STA bring-up. When that happens the underlying
// esp_wifi_scan_start() fails, but the Arduino WiFiScan wrapper's internal
// "_scanStarted" flag gets set anyway and never clears - every subsequent
// scanNetworks() call then returns WIFI_SCAN_RUNNING (-2) FOREVER, even though
// no scan is actually running. There's no public API to reset that flag
// directly; the only reliable fix is a full WIFI_OFF -> WIFI_STA cycle, which
// re-inits the driver state from scratch. So: if the first attempt comes back
// SCAN_FAILED/SCAN_RUNNING, do that reset once and retry.
inline String wifiScanList() {
  if (WiFi.getMode() != WIFI_STA && WiFi.getMode() != WIFI_AP_STA) {
    WiFi.mode(WIFI_STA);
    delay(200);   // let the radio fully come up before the first-ever scan
  }

  int n = WiFi.scanNetworks();
  if (n == WIFI_SCAN_FAILED || n == WIFI_SCAN_RUNNING) {
    Serial.printf("[wifi] scan wedged (code=%d) - resetting radio and retrying\n", n);
    WiFi.scanDelete();
    WiFi.mode(WIFI_OFF);
    delay(150);
    WiFi.mode(WIFI_STA);
    delay(200);
    n = WiFi.scanNetworks();
  }

  if (n < 0) {
    Serial.printf("[wifi] scan failed, code=%d\n", n);   // -1 = SCAN_FAILED, -2 = SCAN_RUNNING
    return "";
  }
  Serial.printf("[wifi] scan found %d network(s)\n", n);

  String out;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    if (("\n" + out + "\n").indexOf("\n" + s + "\n") >= 0) continue;  // dedupe
    if (out.length()) out += '\n';
    out += s;
  }
  WiFi.scanDelete();
  return out;
}

// ── Boot convenience: connect with stored creds (non-blocking beyond timeout) ─
inline void configBootConnect() {
  configLoad();
  if (cfg.wifiSsid.length()) wifiApply(cfg.wifiSsid, cfg.wifiPass);
}
