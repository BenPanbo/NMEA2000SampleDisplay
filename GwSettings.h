/* ============================================================================
 * GwSettings.h  -  gateway settings (NVS via Preferences)
 *
 * Ported from CANLogger-Playback. Same "clpb" namespace, so a box and a
 * display share a settings dialect. WiFi credentials are the exception: the
 * display's touch Settings screen already stores them in the "net" namespace,
 * and two copies of a boat's WiFi password WILL disagree eventually - so
 * load/save pass them through to "net" and the touch screen stays the other
 * editor of the same truth.
 * ============================================================================ */
#pragma once
#include <Preferences.h>
#include "GwConfig.h"

struct Settings {
  uint32_t kbps      = 250;        // 125 / 250 / 500 / 1000. N2K and most J1939 = 250
  uint8_t  canMode   = 0;          // 0 normal, 1 listen-only (never ACKs, no TX), 2 no-ACK (TX without needing an ACK)
  bool     apAlways  = false;      // keep the AP up even when STA is connected
  uint16_t linkPort  = LINK_DEFAULT_PORT;
  uint16_t udpPort   = 0;          // 0 = no UDP broadcast of the raw link
  uint16_t nmeaPort  = NMEA_DEFAULT_PORT;   // NMEA 0183 TCP server; 0 = off
  char hostname[32]  = "n2kdisplay";
  char staSsid[33]   = "";
  char staPass[65]   = "";
  char apSsid[33]    = "N2KDisplay";
  char apPass[65]    = "n2kdisplay";
  char tz[48]        = "UTC0";     // POSIX TZ string, e.g. "EST5EDT,M3.2.0,M11.1.0"
  char recPrefix[16] = "rec";
  char ignoreSa[80]  = "";         // comma-separated source addresses never decoded (still listed as devices)
  int16_t posSa      = -1;         // pin position/COG/SOG to this source address; -1 = automatic
  int16_t hdgSa      = -1;         // pin heading to this source address; -1 = automatic
  char cloudUrl[100] = "";         // recordings repository base URL (https://.../recordings/api)
  char cloudToken[64] = "";        // bearer token for this box
  char cloudNote[64] = "";         // repository note on recordings made by this box, e.g. "Test boat"
  bool cloudAuto     = true;       // upload each local recording when it finishes
  bool cloudDelete   = false;      // delete the local copy after a successful upload
  bool cloudRecord   = false;      // record straight to the repository (spooled through flash)
  bool autoRec       = true;       // record automatically while the boat is underway
  uint16_t autoKn10  = 20;         // underway at or above this speed (tenths of a knot); stops below half of it
  uint16_t autoStartS = 30;        // ...held this long before recording starts
  uint16_t autoStopMin = 3;        // stopped this long before the recording closes and uploads
  bool autoEngine    = false;      // a running engine also counts as underway
  bool autoOverwrite = false;      // flash full: drop the oldest trip part that has not been uploaded
  bool retime        = true;       // replay: rewrite GPS / system time fields to the current time
  uint16_t cogMin10  = 15;         // NMEA 0183: below this speed (tenths of a knot) send heading as COG; 0 = off
  uint16_t nmeaMask  = 0x3FF;      // NMEA 0183 sentences sent; bits in Nmea0183.h (for bisecting app problems)
};
inline Settings g_settings;

inline void settingsLoad() {
  Settings& s = g_settings;
  // The WiFi credentials come from the display's "net" namespace and must
  // load UNCONDITIONALLY. The first build of the merge read them after the
  // clpb early-return below - so on the very first boot, when clpb did not
  // exist yet, the display came up AP-only with the boat's WiFi sitting
  // right there in NVS. Found at the helm, not on the bench.
  { Preferences n;
    if (n.begin("net", true)) {
      n.getString("ssid", s.staSsid, sizeof(s.staSsid));
      n.getString("pass", s.staPass, sizeof(s.staPass));
      n.end();
    } }
  Preferences p;
  if (!p.begin("clpb", true)) return;          // namespace absent on first boot: keep the defaults
  s.kbps     = p.getUInt("kbps", s.kbps);
  s.canMode  = p.getUChar("canMode", p.getBool("silent", false) ? 1 : 0);
  if (s.canMode > 2) s.canMode = 0;
  s.apAlways = p.getBool("apAlways", s.apAlways);
  s.linkPort = p.getUShort("linkPort", s.linkPort);
  s.udpPort  = p.getUShort("udpPort", s.udpPort);
  s.nmeaPort = p.getUShort("nmeaPort", s.nmeaPort);
  p.getString("hostname", s.hostname, sizeof(s.hostname));
  p.getString("apSsid",   s.apSsid,   sizeof(s.apSsid));
  p.getString("apPass",   s.apPass,   sizeof(s.apPass));
  p.getString("tz",       s.tz,       sizeof(s.tz));
  p.getString("recPrefix",s.recPrefix,sizeof(s.recPrefix));
  p.getString("ignoreSa", s.ignoreSa, sizeof(s.ignoreSa));
  s.posSa = p.getShort("posSa", s.posSa);
  s.hdgSa = p.getShort("hdgSa", s.hdgSa);
  p.getString("cloudUrl", s.cloudUrl, sizeof(s.cloudUrl));
  p.getString("cloudNote", s.cloudNote, sizeof(s.cloudNote));
  p.getString("cloudToken", s.cloudToken, sizeof(s.cloudToken));
  s.cloudAuto = p.getBool("cloudAuto", s.cloudAuto);
  s.cloudDelete = p.getBool("cloudDelete", s.cloudDelete);
  s.cloudRecord = p.getBool("cloudRecord", s.cloudRecord);
  s.retime = p.getBool("retime", s.retime);
  s.autoRec = p.getBool("autoRec", s.autoRec);
  s.autoKn10 = p.getUShort("autoKn10", s.autoKn10);
  s.autoStartS = p.getUShort("autoStartS", s.autoStartS);
  s.autoStopMin = p.getUShort("autoStopMin", s.autoStopMin);
  s.autoEngine = p.getBool("autoEngine", s.autoEngine);
  s.autoOverwrite = p.getBool("autoOverwr", s.autoOverwrite);
  s.nmeaMask = p.getUShort("nmeaMask", s.nmeaMask);
  s.cogMin10 = p.getUShort("cogMin10", s.cogMin10);
  p.end();
  if (!s.hostname[0]) strlcpy(s.hostname, "n2kdisplay", sizeof(s.hostname));
  if (!s.apSsid[0])   strlcpy(s.apSsid, "N2KDisplay", sizeof(s.apSsid));
  if (!s.recPrefix[0]) strlcpy(s.recPrefix, "rec", sizeof(s.recPrefix));
  if (!s.linkPort) s.linkPort = LINK_DEFAULT_PORT;
}

inline void settingsSave() {
  Preferences p;
  if (!p.begin("clpb", false)) return;
  const Settings& s = g_settings;
  p.putUInt("kbps", s.kbps);
  p.putUChar("canMode", s.canMode);
  p.putBool("apAlways", s.apAlways);
  p.putUShort("linkPort", s.linkPort);
  p.putUShort("udpPort", s.udpPort);
  p.putUShort("nmeaPort", s.nmeaPort);
  p.putString("hostname", s.hostname);
  // staSsid/staPass deliberately NOT written here - "net" is their home.
  p.putString("apSsid",   s.apSsid);
  p.putString("apPass",   s.apPass);
  p.putString("tz",       s.tz);
  p.putString("recPrefix",s.recPrefix);
  p.putString("ignoreSa", s.ignoreSa);
  p.putShort("posSa", s.posSa);
  p.putShort("hdgSa", s.hdgSa);
  p.putString("cloudUrl", s.cloudUrl);
  p.putString("cloudNote", s.cloudNote);
  p.putString("cloudToken", s.cloudToken);
  p.putBool("cloudAuto", s.cloudAuto);
  p.putBool("cloudDelete", s.cloudDelete);
  p.putBool("cloudRecord", s.cloudRecord);
  p.putBool("retime", s.retime);
  p.putBool("autoRec", s.autoRec);
  p.putUShort("autoKn10", s.autoKn10);
  p.putUShort("autoStartS", s.autoStartS);
  p.putUShort("autoStopMin", s.autoStopMin);
  p.putBool("autoEngine", s.autoEngine);
  p.putBool("autoOverwr", s.autoOverwrite);
  p.putUShort("nmeaMask", s.nmeaMask);
  p.putUShort("cogMin10", s.cogMin10);
  p.end();
  { Preferences n;
    if (n.begin("net", false)) {
      n.putString("ssid", g_settings.staSsid);
      n.putString("pass", g_settings.staPass);
      n.end();
    } }
}
