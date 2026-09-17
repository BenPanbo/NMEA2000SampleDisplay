/* ============================================================================
 * AisTargets.h  -  AIS target table with CPA / TCPA
 *
 * Position reports (129038 Class A, 129039/129040 Class B) and static reports
 * (129794 Class A, 129809/129810 Class B) arrive as separate PGNs for the same
 * vessel, keyed by MMSI. This table merges them: position updates keep a target
 * alive, static updates fill in the name and dimensions that make it readable.
 *
 * CPA / TCPA
 * ----------
 * Closest Point of Approach and Time to CPA are the whole point of AIS on a
 * small-boat display. Both come from one idea: in a frame moving with own ship,
 * the target travels in a straight line, so the closest approach is the
 * perpendicular from the origin to that line.
 *
 *   r = target position - own position        (relative position, metres)
 *   v = target velocity - own velocity        (relative velocity, m/s)
 *   TCPA = -(r . v) / (v . v)                 (time to perpendicular foot)
 *   CPA  = |r + v * TCPA|
 *
 * Two cases deserve care rather than a formula:
 *   - v.v near zero: the target is holding station relative to us. There is no
 *     finite TCPA; range simply stays what it is. Report TCPA = NAN, CPA = range.
 *   - TCPA < 0: the perpendicular foot is in the PAST - we are already opening.
 *     Report the negative TCPA and the CURRENT range as CPA, because the
 *     mathematical CPA behind us is not a thing anyone should be steering by.
 *
 * Both computations assume constant course and speed, which is the standard
 * assumption and is wrong exactly when it matters most (a manoeuvring vessel).
 * That is a property of CPA everywhere, not of this implementation; the display
 * shows the numbers as advisory, never as an all-clear.
 *
 * Arduino-free on purpose: host-testable (test/host_test.cpp).
 * ============================================================================ */
#pragma once
#include "ChartGeo.h"
#include "N2kState.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define AIS_MAX_TARGETS 48
static const uint32_t AIS_TTL_MS = 360000;    // 6 min: ITU drop rule for a lost target

struct AisTarget {
  bool     used = false;
  uint32_t mmsi = 0;
  bool     classB = false;

  double   lat = NAN, lon = NAN;
  float    sogMs = NAN, cogRad = NAN, headingRad = NAN;
  uint8_t  navStatus = 0xFF;
  uint32_t posMs = 0;           // millis() of last position report

  char     name[21] = { 0 };    // 20 chars + NUL, per AIS
  char     callsign[8] = { 0 };
  float    lengthM = NAN, beamM = NAN;
  uint8_t  vesselType = 0xFF;
  uint32_t staticMs = 0;

  // derived each tick by aisComputeCpa(); NAN until own position is known
  float    rangeM = NAN, bearingRad = NAN, cpaM = NAN, tcpaS = NAN;
};

struct AisTable {
  AisTarget t[AIS_MAX_TARGETS];
  uint16_t  count = 0;          // live targets after the last prune
};

// ── slot management ─────────────────────────────────────────────────────────
// Find an existing target, else claim a free slot, else evict the STALEST one.
// Eviction matters: in a busy harbour a 48-slot table overflows, and dropping
// the oldest report is strictly better than dropping the newest (which is what
// "table full, ignore" would do - and the newest target is the one closing).
inline AisTarget* aisSlot(AisTable& tab, uint32_t mmsi, uint32_t now) {
  for (int i = 0; i < AIS_MAX_TARGETS; i++)
    if (tab.t[i].used && tab.t[i].mmsi == mmsi) return &tab.t[i];
  for (int i = 0; i < AIS_MAX_TARGETS; i++)
    if (!tab.t[i].used) {
      tab.t[i] = AisTarget();                 // reset every field, not just mmsi
      tab.t[i].used = true; tab.t[i].mmsi = mmsi;
      return &tab.t[i];
    }
  int oldest = 0;
  for (int i = 1; i < AIS_MAX_TARGETS; i++)
    if ((uint32_t)(now - tab.t[i].posMs) > (uint32_t)(now - tab.t[oldest].posMs)) oldest = i;
  tab.t[oldest] = AisTarget();
  tab.t[oldest].used = true; tab.t[oldest].mmsi = mmsi;
  return &tab.t[oldest];
}

// Drop targets whose last position report has aged out.
inline void aisPrune(AisTable& tab, uint32_t now) {
  uint16_t n = 0;
  for (int i = 0; i < AIS_MAX_TARGETS; i++) {
    if (!tab.t[i].used) continue;
    if ((uint32_t)(now - tab.t[i].posMs) > AIS_TTL_MS) { tab.t[i].used = false; continue; }
    n++;
  }
  tab.count = n;
}

// ── CPA / TCPA for one target ───────────────────────────────────────────────
// ownCog/ownSog in radians-true and m/s. Writes range/bearing/cpa/tcpa into the
// target. Everything becomes NAN when an input is missing - a CPA computed from
// a guessed course is worse than no CPA at all.
inline void aisComputeCpa(AisTarget& t, double ownLat, double ownLon,
                          float ownCogRad, float ownSogMs) {
  t.rangeM = t.bearingRad = t.cpaM = t.tcpaS = NAN;
  if (!t.used || isnan(t.lat) || isnan(t.lon) || isnan(ownLat) || isnan(ownLon)) return;

  double e, n;
  geoToLocalM(ownLat, ownLon, t.lat, t.lon, e, n);
  t.rangeM     = (float)sqrt(e * e + n * n);
  t.bearingRad = (float)geoBearingRad(ownLat, ownLon, t.lat, t.lon);

  if (isnan(t.sogMs) || isnan(t.cogRad) || isnan(ownCogRad) || isnan(ownSogMs)) return;

  // Velocities in the local east/north frame. Course is clockwise from north,
  // so east = sin(course), north = cos(course) - not the usual cos/sin pairing.
  double tvx = t.sogMs * sin(t.cogRad),   tvy = t.sogMs * cos(t.cogRad);
  double ovx = ownSogMs * sin(ownCogRad), ovy = ownSogMs * cos(ownCogRad);
  double vx = tvx - ovx, vy = tvy - ovy;
  double vv = vx * vx + vy * vy;

  if (vv < 1e-6) {                    // no relative motion: range is frozen
    t.cpaM  = t.rangeM;
    t.tcpaS = NAN;
    return;
  }
  double tcpa = -(e * vx + n * vy) / vv;
  t.tcpaS = (float)tcpa;
  if (tcpa <= 0) {                    // CPA already happened; we are opening
    t.cpaM = t.rangeM;
    return;
  }
  double cx = e + vx * tcpa, cy = n + vy * tcpa;
  t.cpaM = (float)sqrt(cx * cx + cy * cy);
}

// Refresh CPA for the whole table against the current own-ship solution.
inline void aisComputeAll(AisTable& tab, const N2kState& s, uint32_t now) {
  double oLat = s.nav.lat.get(now, TTL_FAST);
  double oLon = s.nav.lon.get(now, TTL_FAST);
  float  oCog = s.nav.cogRad.get(now, TTL_FAST);
  float  oSog = s.nav.sogMs.get(now, TTL_FAST);
  for (int i = 0; i < AIS_MAX_TARGETS; i++)
    if (tab.t[i].used) aisComputeCpa(tab.t[i], oLat, oLon, oCog, oSog);
}

// Is this target a threat under the user's guard settings? Both tests must hold:
// close enough AND soon enough, and it must actually be closing (tcpa > 0).
// Range alone would alarm on every moored boat in the anchorage.
inline bool aisIsDangerous(const AisTarget& t, float cpaLimitM, float tcpaLimitS) {
  return t.used && !isnan(t.cpaM) && !isnan(t.tcpaS) &&
         t.tcpaS > 0 && t.tcpaS < tcpaLimitS && t.cpaM < cpaLimitM;
}

// The single most threatening target, or nullptr. "Most threatening" is soonest
// TCPA among those that qualify - the one you have least time to resolve.
inline const AisTarget* aisWorst(const AisTable& tab, float cpaLimitM, float tcpaLimitS) {
  const AisTarget* worst = nullptr;
  for (int i = 0; i < AIS_MAX_TARGETS; i++) {
    const AisTarget& t = tab.t[i];
    if (!aisIsDangerous(t, cpaLimitM, tcpaLimitS)) continue;
    if (!worst || t.tcpaS < worst->tcpaS) worst = &t;
  }
  return worst;
}

// A label for the target: name if the static report has arrived, else the MMSI.
inline void aisLabel(const AisTarget& t, char* out, size_t n) {
  if (t.name[0]) snprintf(out, n, "%s", t.name);
  else           snprintf(out, n, "%lu", (unsigned long)t.mmsi);
}
