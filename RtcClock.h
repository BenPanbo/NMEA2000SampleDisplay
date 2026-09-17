/* ============================================================================
 * RtcClock.h  -  onboard PCF85063 RTC + NTP
 *
 * A boat display needs a clock it can trust with no network: the status strip
 * shows it, and the logs are read against it. NMEA 2000 DOES carry date and
 * time in PGN 129029, but only when a GNSS receiver is powered and has a fix -
 * which is exactly not the case at the dock with the electronics half off. So
 * the battery-backed PCF85063 stays the primary source.
 *
 * Strategy: read the board's PCF85063 (I2C 0x51 on GPIO8/9) into the ESP32
 * system clock at boot (so time works offline), and whenever WiFi is up, pull
 * NTP and push it back to the PCF85063 so it survives power cycles.
 *
 * Everything is kept in LOCAL time (via RTC_TZ) - we only ever format epochs back
 * to a date, so as long as read/write/format are consistent the date is right.
 *
 * NON-FATAL: if the PCF85063 isn't reachable (shared-I2C quirk), g_rtcHw stays
 * false and we rely on NTP-set system time.
 *
 * >>> Set RTC_TZ to your timezone (POSIX TZ string, with DST rule).
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include "driver/i2c.h"        // legacy IDF I2C - the panel already owns this bus

// The panel library installs the LEGACY I2C driver on port 0 (GPIO8/9). We must
// share it, NOT open Arduino Wire (which installs the new driver -> boot-loop
// "CONFLICT! driver_ng ... old driver"). So we talk to the RTC via the legacy API.
#define PCF85063_ADDR  0x51
#define RTC_I2C_PORT   I2C_NUM_0
#define RTC_TZ         "EST5EDT,M3.2.0,M11.1.0"   // >>> SET THIS to the boat's home TZ

inline bool g_rtcHw = false;

inline uint8_t rtc_b2d(uint8_t b) { return (uint8_t)((b >> 4) * 10 + (b & 0x0F)); }
inline uint8_t rtc_d2b(uint8_t d) { return (uint8_t)(((d / 10) << 4) | (d % 10)); }

inline bool pcfRead(struct tm& t) {
  uint8_t reg = 0x04, b[7];
  if (i2c_master_write_read_device(RTC_I2C_PORT, PCF85063_ADDR, &reg, 1, b, 7,
                                   pdMS_TO_TICKS(100)) != ESP_OK) return false;
  if (b[0] & 0x80) return false;                      // oscillator-stop => time invalid
  t.tm_sec  = rtc_b2d(b[0] & 0x7F);  t.tm_min  = rtc_b2d(b[1] & 0x7F);
  t.tm_hour = rtc_b2d(b[2] & 0x3F);  t.tm_mday = rtc_b2d(b[3] & 0x3F);
  t.tm_mon  = rtc_b2d(b[5] & 0x1F) - 1;  t.tm_year = rtc_b2d(b[6]) + 100;  t.tm_isdst = -1;
  return t.tm_mon >= 0 && t.tm_mon < 12 && t.tm_mday >= 1 && t.tm_mday <= 31;
}

inline void pcfWrite(const struct tm& t) {
  uint8_t b[8] = { 0x04,
    rtc_d2b(t.tm_sec), rtc_d2b(t.tm_min), rtc_d2b(t.tm_hour),
    rtc_d2b(t.tm_mday), rtc_d2b((uint8_t)((t.tm_wday + 7) % 7)),
    rtc_d2b(t.tm_mon + 1), rtc_d2b((uint8_t)(t.tm_year % 100)) };
  i2c_master_write_to_device(RTC_I2C_PORT, PCF85063_ADDR, b, 8, pdMS_TO_TICKS(100));
}

// Call once after the display/board is up (panel's I2C driver must already be up).
// Loads RTC -> system clock (offline-safe). No driver install here.
inline void rtcBegin() {
  setenv("TZ", RTC_TZ, 1); tzset();
  struct tm t = {};
  if (pcfRead(t)) {
    g_rtcHw = true;
    time_t e = mktime(&t);                            // t is local; TZ set above
    struct timeval tv = { e, 0 };
    settimeofday(&tv, nullptr);
    Serial.println("[rtc] PCF85063 time loaded");
  } else {
    uint8_t reg = 0x04, tmp;
    g_rtcHw = (i2c_master_write_read_device(RTC_I2C_PORT, PCF85063_ADDR, &reg, 1, &tmp, 1,
                                            pdMS_TO_TICKS(100)) == ESP_OK);
    Serial.printf("[rtc] PCF85063 %s\n", g_rtcHw ? "present (unset)" : "not found");
  }
}

// When WiFi is connected: sync NTP into the system clock and push to the PCF85063.
inline void rtcSyncNtp() {
  if (WiFi.status() != WL_CONNECTED) return;
  configTzTime(RTC_TZ, "pool.ntp.org", "time.nist.gov");
  struct tm t;
  if (!getLocalTime(&t, 4000)) return;               // wait up to 4s for sync
  if (g_rtcHw) pcfWrite(t);                           // t is local time
  Serial.println("[rtc] NTP synced");
}

inline bool     rtcHasTime() { return time(nullptr) > 1600000000; }
inline uint32_t rtcNow()     { time_t e = time(nullptr); return (e > 1600000000) ? (uint32_t)e : 0; }

// Format an epoch (local) as a short date; "--" if unknown.
inline void rtcDateStr(uint32_t epoch, char* buf, int n) {
  if (epoch < 1600000000u) { snprintf(buf, n, "--"); return; }
  time_t e = (time_t)epoch;
  struct tm lt; localtime_r(&e, &lt);
  strftime(buf, n, "%m/%d/%y", &lt);
}

// Date + time (for frequently-reset trips like Today / This Tank). "--" if unknown.
inline void rtcDateTimeStr(uint32_t epoch, char* buf, int n) {
  if (epoch < 1600000000u) { snprintf(buf, n, "--"); return; }
  time_t e = (time_t)epoch;
  struct tm lt; localtime_r(&e, &lt);
  strftime(buf, n, "%m/%d %H:%M", &lt);
}
