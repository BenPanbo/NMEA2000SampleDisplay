/* ============================================================================
 * Units.h  -  internal SI storage + display-unit conversion
 *
 * ONE RULE, and every other file depends on it: everything in N2kState is
 * stored in the unit the NMEA 2000 wire format uses, i.e. SI, with exactly one
 * exception - temperatures, which the N2k library hands over in KELVIN and we
 * normalise to CELSIUS on ingest (N2kHandlers.h) because nothing downstream
 * ever wants Kelvin.
 *
 *   distance  metres      speed  m/s      angle  radians
 *   pressure  pascals     temp   Celsius  volume litres
 *
 * Conversion happens exactly once, at the moment a number is turned into text
 * for the screen. That keeps the alarm thresholds, the CPA math, the chart
 * projection and the CSV log all speaking one language, and it means flipping
 * the user's unit preference can never corrupt stored state.
 *
 * The unit preference itself is a small enum per QUANTITY (not one global
 * "metric/imperial" switch) because real boats mix: a US skipper wants depth in
 * feet, speed in knots, distance in nautical miles, temperature in Fahrenheit
 * and fuel in US gallons - that combination is neither metric nor imperial.
 *
 * Arduino-free on purpose: host-testable (test/host_test.cpp).
 * ============================================================================ */
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>

// ── unit choices ────────────────────────────────────────────────────────────
enum DepthUnit  : uint8_t { DEPTH_FT = 0, DEPTH_M,  DEPTH_FA };            // feet / metres / fathoms
enum SpeedUnit  : uint8_t { SPEED_KN = 0, SPEED_MPH, SPEED_KMH, SPEED_MS };
enum DistUnit   : uint8_t { DIST_NM = 0,  DIST_SM,  DIST_KM };             // nautical / statute / km
enum TempUnit   : uint8_t { TEMP_F  = 0,  TEMP_C };
enum PressUnit  : uint8_t { PRESS_PSI = 0, PRESS_BAR, PRESS_KPA };
enum VolUnit    : uint8_t { VOL_GAL = 0,  VOL_L,    VOL_IMPGAL };
enum BaroUnit   : uint8_t { BARO_INHG = 0, BARO_MB };

struct UnitPrefs {
  DepthUnit depth = DEPTH_FT;
  SpeedUnit speed = SPEED_KN;
  DistUnit  dist  = DIST_NM;
  TempUnit  temp  = TEMP_F;
  PressUnit press = PRESS_PSI;
  VolUnit   vol   = VOL_GAL;
  BaroUnit  baro  = BARO_INHG;
};

// ── raw factors (exact where the definition is exact) ───────────────────────
static const double U_M_PER_FT     = 0.3048;             // exact by definition
static const double U_M_PER_FATHOM = 1.8288;             // 6 ft, exact
static const double U_M_PER_NM     = 1852.0;             // exact by definition
static const double U_M_PER_SM     = 1609.344;           // exact
static const double U_PA_PER_PSI   = 6894.757293168;
static const double U_PA_PER_BAR   = 100000.0;
static const double U_PA_PER_INHG  = 3386.389;           // at 0 degC
static const double U_L_PER_USGAL  = 3.785411784;        // exact
static const double U_L_PER_IMPGAL = 4.54609;            // exact
static const double U_RAD2DEG      = 57.29577951308232;
static const double U_DEG2RAD      = 0.017453292519943295;

// ── converters: SI in, display-unit out. NAN passes through untouched. ──────
inline float uDepth(float m,  DepthUnit u) {
  if (isnan(m)) return NAN;
  switch (u) { case DEPTH_M: return m;
               case DEPTH_FA: return (float)(m / U_M_PER_FATHOM);
               default:       return (float)(m / U_M_PER_FT); }
}
inline const char* uDepthLbl(DepthUnit u) {
  return u == DEPTH_M ? "m" : u == DEPTH_FA ? "fa" : "ft";
}

inline float uSpeed(float ms, SpeedUnit u) {
  if (isnan(ms)) return NAN;
  switch (u) { case SPEED_MS:  return ms;
               case SPEED_KMH: return (float)(ms * 3.6);
               case SPEED_MPH: return (float)(ms * 3600.0 / U_M_PER_SM);
               default:        return (float)(ms * 3600.0 / U_M_PER_NM); }
}
inline const char* uSpeedLbl(SpeedUnit u) {
  return u == SPEED_MS ? "m/s" : u == SPEED_KMH ? "km/h" : u == SPEED_MPH ? "mph" : "kn";
}

inline float uDist(float m, DistUnit u) {
  if (isnan(m)) return NAN;
  switch (u) { case DIST_KM: return (float)(m / 1000.0);
               case DIST_SM: return (float)(m / U_M_PER_SM);
               default:      return (float)(m / U_M_PER_NM); }
}
inline const char* uDistLbl(DistUnit u) {
  return u == DIST_KM ? "km" : u == DIST_SM ? "sm" : "nm";
}

inline float uTemp(float c, TempUnit u) {
  if (isnan(c)) return NAN;
  return u == TEMP_C ? c : (float)(c * 9.0 / 5.0 + 32.0);
}
inline const char* uTempLbl(TempUnit u) { return u == TEMP_C ? "\xC2\xB0""C" : "\xC2\xB0""F"; }

inline float uPress(float pa, PressUnit u) {
  if (isnan(pa)) return NAN;
  switch (u) { case PRESS_KPA: return (float)(pa / 1000.0);
               case PRESS_BAR: return (float)(pa / U_PA_PER_BAR);
               default:        return (float)(pa / U_PA_PER_PSI); }
}
inline const char* uPressLbl(PressUnit u) {
  return u == PRESS_KPA ? "kPa" : u == PRESS_BAR ? "bar" : "psi";
}

inline float uVol(float l, VolUnit u) {
  if (isnan(l)) return NAN;
  switch (u) { case VOL_L:      return l;
               case VOL_IMPGAL: return (float)(l / U_L_PER_IMPGAL);
               default:         return (float)(l / U_L_PER_USGAL); }
}
inline const char* uVolLbl(VolUnit u) {
  return u == VOL_L ? "L" : u == VOL_IMPGAL ? "impgal" : "gal";
}

// Barometric pressure gets its own unit because nobody reads a barometer in psi.
inline float uBaro(float pa, BaroUnit u) {
  if (isnan(pa)) return NAN;
  return u == BARO_MB ? (float)(pa / 100.0) : (float)(pa / U_PA_PER_INHG);
}
inline const char* uBaroLbl(BaroUnit u) { return u == BARO_MB ? "mb" : "inHg"; }

// Fuel burn: litres/hour in, gallons-per-hour (or L/h) out - follows VolUnit.
inline float uFlow(float lph, VolUnit u) { return uVol(lph, u); }

// Economy: metres-per-litre in, the user's distance-per-volume out (nm/gal for
// most US boats). Distance and volume preferences combine rather than getting
// a third knob - nobody wants miles per litre.
inline float uEcon(float mpl, DistUnit d, VolUnit v) {
  if (isnan(mpl)) return NAN;
  float perL = uDist(mpl, d);                     // dist-units per litre
  switch (v) { case VOL_L:      return perL;
               case VOL_IMPGAL: return perL * (float)U_L_PER_IMPGAL;
               default:         return perL * (float)U_L_PER_USGAL; }
}

// Distance log format: two decimals while they fit, one once the integer part
// reaches three digits. The cutoff is 99.995, not 100, because %.2f ROUNDS -
// 99.996 would otherwise print as "100.00", exactly the five-significant-digit
// string the switch exists to avoid.
inline const char* uDistFmt(float v) {
  if (isnan(v)) return "%.2f";
  return (fabsf(v) < 99.995f) ? "%.2f" : "%.1f";
}

// ── inverse converters: display-unit in, SI out ─────────────────────────────
// Needed the moment a user can TYPE or step a value rather than only read one.
// Thresholds are stored in SI (see the header comment), so anything the user
// edits has to come back through here - otherwise switching from feet to metres
// would silently reinterpret a 8 ft shallow alarm as 8 m and stop protecting
// the boat.
inline float uDepthToSi(float v, DepthUnit u) {
  if (isnan(v)) return NAN;
  switch (u) { case DEPTH_M:  return v;
               case DEPTH_FA: return (float)(v * U_M_PER_FATHOM);
               default:       return (float)(v * U_M_PER_FT); }
}
inline float uSpeedToSi(float v, SpeedUnit u) {
  if (isnan(v)) return NAN;
  switch (u) { case SPEED_MS:  return v;
               case SPEED_KMH: return (float)(v / 3.6);
               case SPEED_MPH: return (float)(v * U_M_PER_SM / 3600.0);
               default:        return (float)(v * U_M_PER_NM / 3600.0); }
}
inline float uDistToSi(float v, DistUnit u) {
  if (isnan(v)) return NAN;
  switch (u) { case DIST_KM: return (float)(v * 1000.0);
               case DIST_SM: return (float)(v * U_M_PER_SM);
               default:      return (float)(v * U_M_PER_NM); }
}
inline float uTempToSi(float v, TempUnit u) {
  if (isnan(v)) return NAN;
  return u == TEMP_C ? v : (float)((v - 32.0) * 5.0 / 9.0);
}
inline float uPressToSi(float v, PressUnit u) {
  if (isnan(v)) return NAN;
  switch (u) { case PRESS_KPA: return (float)(v * 1000.0);
               case PRESS_BAR: return (float)(v * U_PA_PER_BAR);
               default:        return (float)(v * U_PA_PER_PSI); }
}

// Horizontal distances measured in boat-lengths rather than sea-miles - anchor
// scope, for instance. Follows the depth preference, except that fathoms map to
// feet: nobody pays out an anchor rode in fathoms on a display, even if they
// sound depth that way.
inline float uLen(float m, DepthUnit u)   { return u == DEPTH_M ? m : (float)(m / U_M_PER_FT); }
inline float uLenToSi(float v, DepthUnit u) { return u == DEPTH_M ? v : (float)(v * U_M_PER_FT); }
inline const char* uLenLbl(DepthUnit u)   { return u == DEPTH_M ? "m" : "ft"; }

// ── angle helpers ───────────────────────────────────────────────────────────
inline float uDeg(float rad) { return isnan(rad) ? NAN : (float)(rad * U_RAD2DEG); }

// Normalise to [0, 2pi). Used everywhere a bearing is derived rather than read
// straight off the bus - atan2 returns (-pi, pi] and compass roses do not.
inline float uNorm2Pi(float rad) {
  if (isnan(rad)) return NAN;
  const float twoPi = 6.283185307179586f;
  rad = fmodf(rad, twoPi);
  if (rad < 0) rad += twoPi;
  return rad;
}

// Normalise to (-pi, pi]. Wind angles and rudder are signed port/starboard.
inline float uNormPi(float rad) {
  if (isnan(rad)) return NAN;
  const float pi = 3.14159265358979f, twoPi = 6.283185307179586f;
  rad = fmodf(rad + pi, twoPi);
  if (rad < 0) rad += twoPi;
  return rad - pi;
}

// Compass point for a bearing in radians: "NNE", "SW", ... 16-point rose.
inline const char* uCompassPoint(float rad) {
  if (isnan(rad)) return "--";
  static const char* pts[16] = { "N","NNE","NE","ENE","E","ESE","SE","SSE",
                                 "S","SSW","SW","WSW","W","WNW","NW","NNW" };
  int i = (int)(uNorm2Pi(rad) * U_RAD2DEG / 22.5f + 0.5f) & 15;
  return pts[i];
}

// ── position formatting ─────────────────────────────────────────────────────
// Degrees + decimal minutes (DDD MM.mmm') - the format on every chart border and
// in every logbook. Plain degrees would be defensible; DMM is what a navigator
// can cross-check against a paper plot without doing arithmetic.
inline void uFmtLat(double lat, char* out, size_t n) {
  if (isnan(lat)) { snprintf(out, n, "--"); return; }
  char h = lat < 0 ? 'S' : 'N';
  double a = fabs(lat);
  int    d = (int)a;
  double m = (a - d) * 60.0;
  snprintf(out, n, "%02d\xC2\xB0 %06.3f' %c", d, m, h);
}
inline void uFmtLon(double lon, char* out, size_t n) {
  if (isnan(lon)) { snprintf(out, n, "--"); return; }
  char h = lon < 0 ? 'W' : 'E';
  double a = fabs(lon);
  int    d = (int)a;
  double m = (a - d) * 60.0;
  snprintf(out, n, "%03d\xC2\xB0 %06.3f' %c", d, m, h);
}

// h:mm from seconds - engine hours, TTG, TCPA.
inline void uFmtHM(float seconds, char* out, size_t n) {
  if (isnan(seconds) || seconds < 0) { snprintf(out, n, "--"); return; }
  long s = (long)seconds;
  snprintf(out, n, "%ld:%02ld", s / 3600, (s % 3600) / 60);
}
