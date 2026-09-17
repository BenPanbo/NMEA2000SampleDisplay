/* ============================================================================
 * N2kLogger.h  -  microSD logging: decoded CSV and raw candump
 *
 * Two logs, because they answer different questions and neither substitutes
 * for the other:
 *
 *   DATA LOG (.csv)  - one row per interval with the decoded, unit-normalised
 *     state. This is the log you open in a spreadsheet to see why the engine
 *     ran hot on Tuesday, or to plot a passage. Values are written in SI
 *     exactly as stored (see Units.h), NOT in display units: a log whose units
 *     depend on a display setting at the time of writing is a log you cannot
 *     compare against itself six months later.
 *
 *   RAW LOG (.log)   - candump format, every CAN frame. This is the log you
 *     send to a vendor when their gateway is misbehaving, and the one you
 *     replay to debug decoding without a boat. It re-reads in SavvyCAN,
 *     python-can and canplayer unchanged.
 *
 * NAN policy in the CSV: an empty field, not a zero and not "nan". Empty is
 * what every spreadsheet and pandas read as missing, whereas a zero silently
 * becomes a data point - a logged 0 knots of wind is indistinguishable from a
 * dead anemometer once the log leaves this device.
 *
 * SD wiring (Waveshare LCD-5 / 4.3B): SPI on GPIO11 MOSI / 12 SCK / 13 MISO,
 * and the card's chip-select is on the CH422G expander's EXIO4, not a GPIO.
 * The Arduino SD library cannot drive an expander pin as CS, so the .ino holds
 * EXIO4 low (the card is alone on this bus, so it can stay selected) and
 * SD.begin() gets a dummy CS. Inherited from the OBD build, where it was
 * verified on this exact board.
 *
 * Init is NON-FATAL throughout: no card must never stop the display from
 * displaying.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include "N2kState.h"
#include "esp_timer.h"

#define SD_PIN_MOSI  11
#define SD_PIN_SCK   12
#define SD_PIN_MISO  13
#define SD_CS_EXIO    4          // CH422G EXIO4 = SD_CS, held LOW by the .ino
#define SD_DUMMY_CS  (-1)

// One row per second. Fast enough to see an engine transient, slow enough that
// a day's logging is a few megabytes rather than a few hundred.
#ifndef N2K_LOG_INTERVAL_MS
#define N2K_LOG_INTERVAL_MS 1000
#endif
// Flush every N rows. The trade-off is honest: a lost power cycle costs up to
// this many seconds of log, but flushing every row triples the write load and
// wears the card. Ten seconds is cheap to lose.
#ifndef N2K_LOG_FLUSH_ROWS
#define N2K_LOG_FLUSH_ROWS 10
#endif

inline bool     g_sdReady    = false;
inline bool     g_dataLogOn  = false;
inline bool     g_rawLogOn   = false;
inline File     g_dataFile;
inline File     g_rawFile;
inline uint32_t g_dataRows   = 0;
inline uint32_t g_rawFrames  = 0;
inline char     g_dataName[32] = "";
inline char     g_rawName[32]  = "";

// ── card bring-up ───────────────────────────────────────────────────────────
inline bool loggerBegin() {
  SPI.setHwCs(false);                                    // CS is the expander, not SPI's
  SPI.begin(SD_PIN_SCK, SD_PIN_MISO, SD_PIN_MOSI, SD_DUMMY_CS);
  g_sdReady = SD.begin(SD_DUMMY_CS);
  if (g_sdReady && SD.cardType() == CARD_NONE) g_sdReady = false;
  Serial.printf("[log] microSD %s\n", g_sdReady ? "ready" : "not available");
  return g_sdReady;
}

// Pick the next free numbered filename. Sequence numbers rather than
// timestamps: the RTC may not be set on a boat that has been off for a month,
// and a log called 1970-01-01 is worse than one called 0007.
inline void loggerNextName(const char* dir, const char* ext, char* out, size_t n) {
  if (!SD.exists(dir)) SD.mkdir(dir);
  for (int i = 1; i < 10000; i++) {
    snprintf(out, n, "%s/%04d.%s", dir, i, ext);
    if (!SD.exists(out)) return;
  }
  snprintf(out, n, "%s/overflow.%s", dir, ext);
}

// ── decoded CSV ─────────────────────────────────────────────────────────────
// Header names carry their unit so the file is self-describing. Anyone who
// opens this in six months should not have to find this source file to know
// whether depth is in feet.
inline const char* LOG_CSV_HEADER =
  "ms,lat_deg,lon_deg,sog_ms,cog_rad,hdg_rad,"
  "depth_m,stw_ms,aws_ms,awa_rad,tws_ms,twa_rad,"
  "water_c,air_c,baro_pa,"
  "e0_rpm,e0_coolant_c,e0_oilpress_pa,e0_fuel_lph,e0_hours_s,"
  "e1_rpm,e1_coolant_c,e1_oilpress_pa,e1_fuel_lph,e1_hours_s,"
  "tank0_pct,tank1_pct,batt0_v,batt0_a\n";

inline bool loggerStartData() {
  if (!g_sdReady || g_dataLogOn) return g_dataLogOn;
  loggerNextName("/logs", "csv", g_dataName, sizeof(g_dataName));
  g_dataFile = SD.open(g_dataName, FILE_WRITE);
  if (!g_dataFile) { Serial.printf("[log] cannot create %s\n", g_dataName); return false; }
  g_dataFile.print(LOG_CSV_HEADER);
  g_dataRows = 0;
  g_dataLogOn = true;
  Serial.printf("[log] data log -> %s\n", g_dataName);
  return true;
}

inline void loggerStopData() {
  if (!g_dataLogOn) return;
  g_dataFile.flush(); g_dataFile.close();
  g_dataLogOn = false;
  Serial.printf("[log] data log closed: %s, %u rows\n", g_dataName, (unsigned)g_dataRows);
}

// NAN -> empty field. See the header comment on why this matters.
inline void logF(File& f, float v, int decimals) {
  if (!isnan(v)) f.print(v, decimals);
  f.print(',');
}
inline void logD(File& f, double v, int decimals) {
  if (!isnan(v)) f.print(v, decimals);
  f.print(',');
}

inline void loggerWriteRow(const N2kState& s, uint32_t now) {
  if (!g_dataLogOn) return;
  static uint32_t last = 0;
  if (g_dataRows && (uint32_t)(now - last) < N2K_LOG_INTERVAL_MS) return;
  last = now;

  File& f = g_dataFile;
  f.print(now); f.print(',');

  // 7 decimals on position: ~1 cm, matching the resolution the PGN carries.
  logD(f, s.nav.lat.get(now, TTL_FAST), 7);
  logD(f, s.nav.lon.get(now, TTL_FAST), 7);
  logF(f, s.nav.sogMs.get(now, TTL_FAST), 3);
  logF(f, s.nav.cogRad.get(now, TTL_FAST), 4);
  logF(f, s.nav.headingRad.get(now, TTL_FAST), 4);

  logF(f, envDepthCorrected(s.env, now), 2);
  logF(f, s.env.stwMs.get(now, TTL_NORMAL), 3);
  logF(f, s.env.awsMs.get(now, TTL_NORMAL), 3);
  logF(f, s.env.awaRad.get(now, TTL_NORMAL), 4);
  logF(f, s.env.twsMs.get(now, TTL_NORMAL), 3);
  logF(f, s.env.twaRad.get(now, TTL_NORMAL), 4);

  logF(f, s.env.waterTempC.get(now, TTL_SLOW), 2);
  logF(f, s.env.airTempC.get(now, TTL_SLOW), 2);
  logF(f, s.env.baroPa.get(now, TTL_SLOW), 0);

  for (int i = 0; i < 2; i++) {
    const EngineState& e = s.eng[i];
    logF(f, e.rpm.get(now, TTL_FAST), 0);
    logF(f, e.coolantTempC.get(now, TTL_NORMAL), 2);
    logF(f, e.oilPressPa.get(now, TTL_NORMAL), 0);
    logF(f, e.fuelRateLph.get(now, TTL_NORMAL), 3);
    logF(f, e.hoursS.get(now, TTL_SLOW), 0);
  }

  logF(f, s.tank[0].levelPct.get(now, TTL_SLOW), 1);
  logF(f, s.tank[1].levelPct.get(now, TTL_SLOW), 1);
  logF(f, s.batt[0].volts.get(now, TTL_SLOW), 3);

  // Last column: no trailing comma, then the newline.
  { float a = s.batt[0].amps.get(now, TTL_SLOW);
    if (!isnan(a)) f.print(a, 2);
    f.print('\n'); }

  if (++g_dataRows % N2K_LOG_FLUSH_ROWS == 0) f.flush();
}

// ── raw candump ─────────────────────────────────────────────────────────────
// Format: "(seconds.micros) can0 ID#DATA" - exactly what candump -l emits, so
// canplayer and SavvyCAN read it without conversion.
inline bool loggerStartRaw() {
  if (!g_sdReady || g_rawLogOn) return g_rawLogOn;
  loggerNextName("/raw", "log", g_rawName, sizeof(g_rawName));
  g_rawFile = SD.open(g_rawName, FILE_WRITE);
  if (!g_rawFile) { Serial.printf("[log] cannot create %s\n", g_rawName); return false; }
  g_rawFrames = 0;
  g_rawLogOn  = true;
  Serial.printf("[log] raw log -> %s\n", g_rawName);
  return true;
}

inline void loggerStopRaw() {
  if (!g_rawLogOn) return;
  g_rawFile.flush(); g_rawFile.close();
  g_rawLogOn = false;
  Serial.printf("[log] raw log closed: %s, %u frames\n", g_rawName, (unsigned)g_rawFrames);
}

// Installed as the N2kTwai frame observer, so it runs on the N2K task for every
// frame. Kept deliberately cheap: one formatted line, flushed in batches. A
// busy backbone is ~500 frames/s, and blocking here would stall the receive
// path and drop N2k messages - which is exactly the thing you are trying to
// diagnose when raw logging is on.
inline void loggerRawFrame(uint32_t id, uint8_t len, const uint8_t* data) {
  if (!g_rawLogOn) return;
  int64_t us = esp_timer_get_time();
  char line[80];
  int n = snprintf(line, sizeof(line), "(%lld.%06lld) can0 %08lX#",
                   (long long)(us / 1000000), (long long)(us % 1000000), (unsigned long)id);
  for (uint8_t i = 0; i < len && n < (int)sizeof(line) - 3; i++)
    n += snprintf(line + n, sizeof(line) - n, "%02X", data[i]);
  g_rawFile.println(line);
  if (++g_rawFrames % 200 == 0) g_rawFile.flush();
}

inline void loggerStatus(char* out, size_t n) {
  if (!g_sdReady) { snprintf(out, n, "no SD card"); return; }
  if (g_dataLogOn && g_rawLogOn)
    snprintf(out, n, "%s %u rows + %s %u frames", g_dataName, (unsigned)g_dataRows,
             g_rawName, (unsigned)g_rawFrames);
  else if (g_dataLogOn) snprintf(out, n, "%s  %u rows", g_dataName, (unsigned)g_dataRows);
  else if (g_rawLogOn)  snprintf(out, n, "%s  %u frames", g_rawName, (unsigned)g_rawFrames);
  else                  snprintf(out, n, "SD ready, not logging");
}
