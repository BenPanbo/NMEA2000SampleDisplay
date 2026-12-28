/* ============================================================================
 * host_test.cpp  —  unit tests for the Arduino-free cores
 *
 * The LVGL screens and the TWAI transport can only be verified on hardware, but
 * the parts that are actually easy to get subtly wrong — staleness, unit
 * conversion, Mercator projection, CPA geometry, alarm debounce — are plain C++
 * and test on a laptop in a second.
 *
 *   c++ -std=c++17 -Wall -Wextra -I.. host_test.cpp -o /tmp/host_test && /tmp/host_test
 *
 * Exit 0 = all passed.
 * ============================================================================ */
#include "../Units.h"
#include "../N2kState.h"
#include "../ChartGeo.h"
#include "../AisTargets.h"
#include "../Alarms.h"
#include "../TripStats.h"
#include "../ChartFormat.h"
#include "../DeviceNames.h"

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <utility>

static int g_fail = 0, g_run = 0;

static void ok(bool cond, const char* what) {
  g_run++;
  if (!cond) { g_fail++; printf("  FAIL: %s\n", what); }
}
static void eq(long got, long want, const char* what) {
  g_run++;
  if (got != want) { g_fail++; printf("  FAIL: %s (got %ld, want %ld)\n", what, got, want); }
}

static void near(double got, double want, double tol, const char* what) {
  g_run++;
  if (!(std::fabs(got - want) <= tol)) {
    g_fail++;
    printf("  FAIL: %s (got %.6f, want %.6f, tol %g)\n", what, got, want, tol);
  }
}
// Bearings need wraparound-aware comparison: 359.99999 deg and 0.0 deg are the
// same direction, and a plain subtraction calls them 360 apart.
static void nearAngle(double gotDeg, double wantDeg, double tol, const char* what) {
  g_run++;
  double d = std::fmod(gotDeg - wantDeg + 540.0, 360.0) - 180.0;
  if (!(std::fabs(d) <= tol)) {
    g_fail++;
    printf("  FAIL: %s (got %.6f deg, want %.6f deg, tol %g)\n", what, gotDeg, wantDeg, tol);
  }
}
static void isNan(double got, const char* what) {
  g_run++;
  if (!std::isnan(got)) { g_fail++; printf("  FAIL: %s (got %.6f, want NAN)\n", what, got); }
}

// ── Units ───────────────────────────────────────────────────────────────────
static void test_units() {
  printf("units\n");
  near(uDepth(10.0f, DEPTH_FT), 32.8084, 1e-3, "10 m -> ft");
  near(uDepth(10.0f, DEPTH_M),  10.0,    1e-6, "10 m -> m");
  near(uDepth(10.0f, DEPTH_FA), 5.46807, 1e-4, "10 m -> fathoms");
  isNan(uDepth(NAN, DEPTH_FT), "NAN depth passes through");

  near(uSpeed(1.0f, SPEED_KN), 1.943844, 1e-5, "1 m/s -> kn");
  near(uSpeed(1.0f, SPEED_MPH), 2.236936, 1e-5, "1 m/s -> mph");
  near(uSpeed(1.0f, SPEED_KMH), 3.6, 1e-6, "1 m/s -> km/h");

  near(uDist(1852.0f, DIST_NM), 1.0, 1e-6, "1852 m -> 1 nm");
  near(uTemp(100.0f, TEMP_F), 212.0, 1e-4, "100 C -> 212 F");
  near(uTemp(-40.0f, TEMP_F), -40.0, 1e-4, "-40 C -> -40 F");
  near(uPress(101325.0f, PRESS_PSI), 14.6959, 1e-3, "1 atm -> psi");
  near(uVol(3.785411784f, VOL_GAL), 1.0, 1e-6, "3.785 L -> 1 US gal");
  near(uBaro(101325.0f, BARO_MB), 1013.25, 1e-2, "1 atm -> mb");
  near(uBaro(101325.0f, BARO_INHG), 29.9213, 1e-3, "1 atm -> inHg");

  // angle normalisation
  near(uNorm2Pi(-0.5f), 5.783185, 1e-4, "-0.5 rad -> [0,2pi)");
  near(uNorm2Pi(7.0f),  0.716815, 1e-4, "7 rad -> [0,2pi)");
  near(uNormPi(4.0f),  -2.283185, 1e-4, "4 rad -> (-pi,pi]");
  ok(std::string(uCompassPoint(0.0f)) == "N", "0 rad = N");
  ok(std::string(uCompassPoint(3.14159f/2)) == "E", "pi/2 = E");
  ok(std::string(uCompassPoint(3.14159f)) == "S", "pi = S");
  // 350 deg must wrap to N, not overflow the 16-entry table
  ok(std::string(uCompassPoint(350.0f * (float)U_DEG2RAD)) == "N", "350 deg wraps to N");

  char buf[32];
  uFmtLat(41.5125, buf, sizeof buf);
  ok(std::string(buf).find("41") == 0 && std::string(buf).find("30.750") != std::string::npos,
     "41.5125 -> 41 30.750' N");
  uFmtLon(-71.3083333, buf, sizeof buf);
  ok(std::string(buf).find("071") == 0 && std::string(buf).back() == 'W', "negative lon -> W");
  uFmtHM(3725, buf, sizeof buf);
  ok(std::string(buf) == "1:02", "3725 s -> 1:02");
}

// ── N2kVal staleness ────────────────────────────────────────────────────────
static void test_staleness() {
  printf("staleness\n");
  N2kVal v;
  isNan(v.get(1000, TTL_FAST), "never-set value is NAN");
  ok(!v.fresh(1000, TTL_FAST), "never-set is not fresh");

  v.set(12.5f, 10000);
  near(v.get(10000, TTL_FAST), 12.5, 1e-6, "fresh value reads back");
  near(v.get(10000 + TTL_FAST, TTL_FAST), 12.5, 1e-6, "exactly at TTL still fresh");
  isNan(v.get(10000 + TTL_FAST + 1, TTL_FAST), "one ms past TTL goes NAN");

  // The 49.7-day millis() rollover must not resurrect or kill a value. Set
  // 256 ms before the wrap, read 256 ms after it: 512 ms of real elapsed time
  // that a signed or naive comparison would read as ~49 days.
  N2kVal w;
  w.set(7.0f, 0xFFFFFF00);
  near(w.get(0x00000100, TTL_FAST), 7.0, 1e-6, "value survives millis() wrap");
  isNan(w.get(0x00000100 + TTL_FAST, TTL_FAST), "still expires correctly after wrap");

  // set(x, 0) must not store the "never seen" sentinel
  N2kVal z; z.set(3.0f, 0);
  ok(z.ms != 0, "set at millis()==0 does not look unset");
}

// ── derived state helpers ───────────────────────────────────────────────────
static void test_derived() {
  printf("derived\n");
  uint32_t now = 50000;

  EnvState e;
  e.depthM.set(10.0f, now);
  e.depthOffsetM.set(0.5f, now);
  near(envDepthCorrected(e, now), 10.5, 1e-6, "depth + positive offset = below surface");
  e.depthOffsetM.set(-1.2f, now);
  near(envDepthCorrected(e, now), 8.8, 1e-6, "negative offset = below keel");

  // A stale depth must not be rescued by a fresh offset.
  EnvState e2;
  e2.depthM.set(10.0f, now - TTL_NORMAL - 1);
  e2.depthOffsetM.set(0.5f, now);
  isNan(envDepthCorrected(e2, now), "stale depth stays NAN even with fresh offset");

  // Magnetic heading needs variation to become true.
  NavState n;
  n.headingRad.set(1.0f, now);
  n.headingIsTrue = false;
  isNan(navTrueHeading(n, now), "magnetic heading without variation is NAN");
  n.variationRad.set(-0.26f, now);   // ~15 W
  near(navTrueHeading(n, now), 0.74, 1e-5, "magnetic + variation = true");
  n.headingIsTrue = true;
  near(navTrueHeading(n, now), 1.0, 1e-6, "true heading passes through");

  // VMG derived from SOG and the COG/BTW angle when WCV is absent.
  NavState v;
  v.sogMs.set(5.0f, now);
  v.cogRad.set(0.0f, now);
  v.btwRad.set(0.0f, now);
  v.dtwM.set(1000.0f, now);
  near(navVmg(v, now), 5.0, 1e-5, "VMG straight at the mark = SOG");
  near(navTtgS(v, now), 200.0, 1e-3, "TTG = 1000 m / 5 m/s");
  v.btwRad.set(1.5707963f, now);                       // mark abeam
  near(navVmg(v, now), 0.0, 1e-4, "VMG with mark abeam = 0");
  isNan(navTtgS(v, now), "no TTG when not closing");
  v.btwRad.set(3.14159265f, now);                      // sailing away
  near(navVmg(v, now), -5.0, 1e-4, "VMG receding is negative");
  isNan(navTtgS(v, now), "no TTG when receding");
  // A sender-provided WCV wins over the derived value.
  v.wcvMs.set(3.3f, now);
  near(navVmg(v, now), 3.3, 1e-6, "sender WCV overrides derived VMG");

  // Fuel totals across engines; silence must not read as zero burn.
  N2kState s;
  isNan(engTotalFuelLph(s, now), "no engines reporting -> NAN, not 0");
  s.eng[0].fuelRateLph.set(10.0f, now);
  s.eng[1].fuelRateLph.set(12.0f, now);
  near(engTotalFuelLph(s, now), 22.0, 1e-5, "two engines sum");
  s.eng[1].fuelRateLph.set(12.0f, now - TTL_NORMAL - 1);
  near(engTotalFuelLph(s, now), 10.0, 1e-5, "stale engine drops out of the sum");

  s.nav.sogMs.set(5.0f, now);
  near(engEfficiencyMpl(s, now), 5.0f / (10.0f / 3600.0f), 1e-2, "efficiency = SOG / L-per-s");
  s.nav.sogMs.set(0.2f, now);
  isNan(engEfficiencyMpl(s, now), "no efficiency figure while drifting");

  // Slot allocation keys on (source, instance).
  TankState t[N2K_MAX_TANKS];
  int a = tankSlot(t, 20, 3); t[a].seen = true;
  int b = tankSlot(t, 20, 7); t[b].seen = true;
  ok(a != b, "different instances get different slots");
  ok(tankSlot(t, 20, 3) == a, "same source+instance returns the same slot");
  for (int i = 0; i < N2K_MAX_TANKS; i++) { t[i].seen = true; t[i].source = 20; t[i].instance = (uint8_t)i; }
  ok(tankSlot(t, 20, 99) == -1, "full table refuses a new instance");

  // THE COLLISION CASE. Two devices both defaulted to DC instance 0 is common
  // and must produce TWO entries, not one bank whose voltage flips between them.
  { BatteryState bat[N2K_MAX_BATTERIES];
    int s46 = battSlot(bat, 46, 0); bat[s46].seen = true;
    int s47 = battSlot(bat, 47, 0); bat[s47].seen = true;
    ok(s46 != s47, "same instance from two sources -> two separate batteries");
    ok(battSlot(bat, 46, 0) == s46, "each source keeps its own slot");
    ok(battSlot(bat, 47, 0) == s47, "and does not steal the other's");
    ok(bat[s46].source == 46 && bat[s47].source == 47, "slots record their source");
    // One device reporting several banks must still separate them.
    int s46b = battSlot(bat, 46, 1);
    ok(s46b != s46, "one source with two instances -> two batteries"); }
}

// ── projection ──────────────────────────────────────────────────────────────
static void test_geo() {
  printf("geo\n");
  // Mercator round trip
  for (double lat : { -60.0, -12.3, 0.0, 41.5, 71.0 })
    near(geoInvMercY(geoMercY(lat)), lat, 1e-9, "mercator round trip");

  // Poles must clamp, never produce inf.
  ok(std::isfinite(geoMercY(90.0)) && std::isfinite(geoMercY(-90.0)), "poles clamp finite");

  ChartView v;
  v.centerLat = 41.5; v.centerLon = -71.3; v.w = 800; v.h = 400;
  chartSetRangeNm(v, 2.0);
  near(chartRangeNm(v), 2.0, 1e-6, "range set/get round trip");

  // Centre projects to the middle of the viewport.
  float sx, sy;
  geoToScreen(v, v.centerLat, v.centerLon, sx, sy);
  near(sx, 400.0, 1e-3, "centre lands at x = w/2");
  near(sy, 200.0, 1e-3, "centre lands at y = h/2");

  // North is UP: a point further north must have a SMALLER screen y.
  geoToScreen(v, v.centerLat + 0.005, v.centerLon, sx, sy);
  ok(sy < 200.0, "north is up on screen");
  geoToScreen(v, v.centerLat, v.centerLon + 0.005, sx, sy);
  ok(sx > 400.0, "east is right on screen");

  // Screen round trip, including off-centre points.
  for (auto p : { std::pair<float,float>{100, 50}, {700, 380}, {400, 200} }) {
    double la, lo; float rx, ry;
    screenToGeo(v, p.first, p.second, la, lo);
    geoToScreen(v, la, lo, rx, ry);
    near(rx, p.first,  1e-2, "screen->geo->screen x");
    near(ry, p.second, 1e-2, "screen->geo->screen y");
  }

  // Same round trip with course-up rotation applied.
  v.rotationRad = -0.9f;
  { double la, lo; float rx, ry;
    screenToGeo(v, 620, 120, la, lo);
    geoToScreen(v, la, lo, rx, ry);
    near(rx, 620, 1e-2, "rotated round trip x");
    near(ry, 120, 1e-2, "rotated round trip y"); }
  v.rotationRad = 0;

  // Requested range really is the ground distance across the viewport.
  { chartSetRangeNm(v, 4.0);
    double l1, o1, l2, o2;
    screenToGeo(v, 0,           (float)v.h / 2, l1, o1);
    screenToGeo(v, (float)v.w,  (float)v.h / 2, l2, o2);
    near(geoDistanceM(l1, o1, l2, o2) / 1852.0, 4.0, 0.02, "viewport width really is 4 nm"); }

  // Dateline: a target 0.2 deg away across 180 must not fly off-screen.
  { ChartView d; d.centerLat = 0; d.centerLon = 179.9; d.w = 800; d.h = 400;
    chartSetRangeNm(d, 30.0);
    float dx, dy;
    geoToScreen(d, 0.0, -179.9, dx, dy);
    ok(dx > 400.0 && dx < 800.0, "dateline wrap keeps a near target on screen"); }

  // Distance and bearing against known values.
  near(geoDistanceM(0, 0, 0, 1) / 1852.0, 60.0, 0.15, "1 deg of longitude at equator ~ 60 nm");
  near(geoDistanceM(41.5, -71.3, 41.5, -71.3), 0.0, 1e-9, "zero distance to self");
  near(geoBearingRad(0, 0, 1, 0) * GEO_R2D,  0.0, 1e-6, "due north = 0 deg");
  near(geoBearingRad(0, 0, 0, 1) * GEO_R2D, 90.0, 1e-6, "due east = 90 deg");
  near(geoBearingRad(0, 0, -1, 0) * GEO_R2D, 180.0, 1e-6, "due south = 180 deg");
  near(geoBearingRad(0, 0, 0, -1) * GEO_R2D, 270.0, 1e-6, "due west = 270 deg (not -90)");

  // Project-then-measure must return the distance we asked for.
  { double la, lo;
    geoProject(41.5, -71.3, 45.0 * GEO_D2R, 5000.0, la, lo);
    near(geoDistanceM(41.5, -71.3, la, lo), 5000.0, 1.0, "projected 5 km measures 5 km");
    near(geoBearingRad(41.5, -71.3, la, lo) * GEO_R2D, 45.0, 0.05, "projected bearing holds"); }

  // Local tangent frame: east/north signs and magnitude.
  { double e, n;
    geoToLocalM(41.5, -71.3, 41.5, -71.29, e, n);
    ok(e > 0 && std::fabs(n) < 1.0, "east offset is positive, north ~ 0");
    geoToLocalM(41.5, -71.3, 41.51, -71.3, e, n);
    ok(n > 0 && std::fabs(e) < 1.0, "north offset is positive, east ~ 0"); }
}

// ── AIS CPA ─────────────────────────────────────────────────────────────────
static void test_ais() {
  printf("ais cpa\n");
  const double oLat = 41.5, oLon = -71.3;

  // Head-on: target 1 nm due north closing at 10 m/s while we make 5 m/s north.
  // Relative closing speed 15 m/s over 1852 m -> TCPA ~123.5 s, CPA ~0.
  { AisTarget t; t.used = true;
    geoProject(oLat, oLon, 0.0, 1852.0, t.lat, t.lon);
    t.sogMs = 10.0f; t.cogRad = (float)M_PI;      // heading south, at us
    aisComputeCpa(t, oLat, oLon, 0.0f, 5.0f);     // us heading north
    near(t.rangeM, 1852.0, 2.0, "range = 1 nm");
    nearAngle(t.bearingRad * GEO_R2D, 0.0, 0.1, "bearing due north");
    near(t.tcpaS, 1852.0 / 15.0, 1.0, "head-on TCPA");
    near(t.cpaM, 0.0, 5.0, "head-on CPA ~ 0"); }

  // Crossing with a real miss distance: target 1 nm north, running due east at
  // 10 m/s; we are stopped. Closest approach is the 1852 m abeam distance, and
  // TCPA is 0 because it is already at its perpendicular foot.
  { AisTarget t; t.used = true;
    geoProject(oLat, oLon, 0.0, 1852.0, t.lat, t.lon);
    t.sogMs = 10.0f; t.cogRad = (float)(M_PI / 2);
    aisComputeCpa(t, oLat, oLon, 0.0f, 0.0f);
    near(t.tcpaS, 0.0, 1.0, "abeam crossing: TCPA ~ 0");
    near(t.cpaM, 1852.0, 5.0, "abeam crossing: CPA = current range"); }

  // Opening: target already passed and receding. TCPA must be negative and CPA
  // must report the CURRENT range, not the meaningless past minimum.
  { AisTarget t; t.used = true;
    geoProject(oLat, oLon, 0.0, 1852.0, t.lat, t.lon);
    t.sogMs = 10.0f; t.cogRad = 0.0f;             // running away north
    aisComputeCpa(t, oLat, oLon, 0.0f, 0.0f);
    ok(t.tcpaS < 0, "receding target has negative TCPA");
    near(t.cpaM, t.rangeM, 1.0, "receding CPA = current range"); }

  // No relative motion: same course and speed. TCPA is undefined, not zero.
  { AisTarget t; t.used = true;
    geoProject(oLat, oLon, 0.0, 1852.0, t.lat, t.lon);
    t.sogMs = 5.0f; t.cogRad = 0.0f;
    aisComputeCpa(t, oLat, oLon, 0.0f, 5.0f);
    isNan(t.tcpaS, "station-keeping target has no TCPA");
    near(t.cpaM, t.rangeM, 1.0, "station-keeping CPA = range"); }

  // Missing own course must not produce a fabricated CPA.
  { AisTarget t; t.used = true;
    geoProject(oLat, oLon, 0.0, 1852.0, t.lat, t.lon);
    t.sogMs = 10.0f; t.cogRad = (float)M_PI;
    aisComputeCpa(t, oLat, oLon, NAN, NAN);
    ok(!std::isnan(t.rangeM), "range still available without own course");
    isNan(t.cpaM,  "no CPA without own course");
    isNan(t.tcpaS, "no TCPA without own course"); }

  // Guard logic: close but receding is not dangerous; close and closing is.
  { AisTarget t; t.used = true;
    t.cpaM = 100.0f; t.tcpaS = -30.0f;
    ok(!aisIsDangerous(t, 926.0f, 600.0f), "receding target is not a threat");
    t.tcpaS = 120.0f;
    ok(aisIsDangerous(t, 926.0f, 600.0f), "closing inside both limits is a threat");
    t.cpaM = 2000.0f;
    ok(!aisIsDangerous(t, 926.0f, 600.0f), "wide CPA is not a threat");
    t.cpaM = 100.0f; t.tcpaS = 5000.0f;
    ok(!aisIsDangerous(t, 926.0f, 600.0f), "distant-in-time is not a threat"); }

  // Table: reuse by MMSI, prune by age, evict the stalest when full.
  { AisTable tab;
    AisTarget* a = aisSlot(tab, 366123456, 1000); a->posMs = 1000;
    AisTarget* b = aisSlot(tab, 366999999, 1000); b->posMs = 1000;
    ok(a != b, "distinct MMSI -> distinct slots");
    ok(aisSlot(tab, 366123456, 2000) == a, "same MMSI returns the same slot");

    aisPrune(tab, 1000 + AIS_TTL_MS);
    ok(tab.count == 2, "targets survive right up to the TTL");
    aisPrune(tab, 1000 + AIS_TTL_MS + 1);
    ok(tab.count == 0, "targets drop one ms past the TTL");

    AisTable full;
    for (int i = 0; i < AIS_MAX_TARGETS; i++) {
      AisTarget* p = aisSlot(full, 100000 + i, 5000);
      p->posMs = 5000 + i;                 // slot 0 is the stalest
    }
    AisTarget* nu = aisSlot(full, 999999, 6000);
    ok(nu == &full.t[0], "full table evicts the stalest target");
    ok(nu->mmsi == 999999 && nu->name[0] == 0, "evicted slot is fully reset"); }

  // aisWorst picks the soonest TCPA, not merely the closest.
  { AisTable tab;
    AisTarget* a = aisSlot(tab, 1, 1000); a->cpaM = 50.0f;  a->tcpaS = 400.0f;
    AisTarget* b = aisSlot(tab, 2, 1000); b->cpaM = 500.0f; b->tcpaS = 60.0f;
    (void)a;
    ok(aisWorst(tab, 926.0f, 600.0f) == b, "worst threat is the soonest, not the nearest"); }
}

// ── alarms ──────────────────────────────────────────────────────────────────
static void test_alarms() {
  printf("alarms\n");
  AlarmSet a; alarmsInitDefaults(a);
  a.cfg[ALM_SHALLOW] = { true, 2.5f, 3000, 0.5f };

  // A single-sample spike inside the debounce window must NOT fire — this is
  // the sounder-loses-bottom case that makes naive depth alarms unusable.
  alarmStepLow(a, ALM_SHALLOW, 0.9f, 10000);
  ok(!a.rt[ALM_SHALLOW].active && a.rt[ALM_SHALLOW].pending, "spike is pending, not active");
  alarmStepLow(a, ALM_SHALLOW, 8.0f, 10500);
  ok(!a.rt[ALM_SHALLOW].active && !a.rt[ALM_SHALLOW].pending, "recovered spike is discarded");

  // A sustained condition fires once the debounce elapses.
  alarmStepLow(a, ALM_SHALLOW, 2.0f, 20000);
  alarmStepLow(a, ALM_SHALLOW, 2.0f, 22999);
  ok(!a.rt[ALM_SHALLOW].active, "not yet active one ms before the debounce");
  alarmStepLow(a, ALM_SHALLOW, 2.0f, 23000);
  ok(a.rt[ALM_SHALLOW].active && !a.rt[ALM_SHALLOW].acked, "fires at the debounce, unacked");

  // Hysteresis: recovering to exactly the threshold must not clear it.
  alarmStepLow(a, ALM_SHALLOW, 2.5f, 24000);
  ok(a.rt[ALM_SHALLOW].active, "no clear at exactly the threshold");
  alarmStepLow(a, ALM_SHALLOW, 2.8f, 24500);
  ok(a.rt[ALM_SHALLOW].active, "no clear inside the hysteresis band");

  // Ack silences this occurrence but leaves it active.
  alarmsAckAll(a);
  ok(a.rt[ALM_SHALLOW].active && a.rt[ALM_SHALLOW].acked, "ack keeps it active");
  ok(!alarmsAnyUnacked(a), "nothing unacked after ack");

  // Clearing past the hysteresis re-arms: the NEXT event must alarm again.
  alarmStepLow(a, ALM_SHALLOW, 3.1f, 25000);
  ok(!a.rt[ALM_SHALLOW].active && !a.rt[ALM_SHALLOW].acked, "clears past hysteresis and re-arms");
  alarmStepLow(a, ALM_SHALLOW, 1.0f, 30000);
  alarmStepLow(a, ALM_SHALLOW, 1.0f, 33000);
  ok(a.rt[ALM_SHALLOW].active && !a.rt[ALM_SHALLOW].acked, "re-fires unacked after re-arming");

  // NAN holds state: a dropout must neither raise nor clear.
  bool before = a.rt[ALM_SHALLOW].active;
  alarmStepLow(a, ALM_SHALLOW, NAN, 34000);
  ok(a.rt[ALM_SHALLOW].active == before, "NAN holds the alarm state");

  // A disabled alarm is fully inert.
  a.cfg[ALM_SHALLOW].enabled = false;
  alarmStepLow(a, ALM_SHALLOW, 0.5f, 40000);
  ok(!a.rt[ALM_SHALLOW].active, "disabled alarm never fires");

  // High-side alarm (engine overheat) mirrors the low-side behaviour.
  { AlarmSet h; alarmsInitDefaults(h);
    h.cfg[ALM_ENG_TEMP] = { true, 99.0f, 1000, 3.0f };
    alarmStepHigh(h, ALM_ENG_TEMP, 105.0f, 1000);
    alarmStepHigh(h, ALM_ENG_TEMP, 105.0f, 2000);
    ok(h.rt[ALM_ENG_TEMP].active, "overheat fires above threshold");
    alarmStepHigh(h, ALM_ENG_TEMP, 97.0f, 3000);
    ok(h.rt[ALM_ENG_TEMP].active, "no clear inside hysteresis");
    alarmStepHigh(h, ALM_ENG_TEMP, 95.0f, 4000);
    ok(!h.rt[ALM_ENG_TEMP].active, "clears below threshold minus hysteresis"); }

  // Oil pressure must be ignored on a stopped engine (legitimately zero).
  { AlarmSet o; alarmsInitDefaults(o);
    AisTable ais; N2kState s;
    uint32_t now = 100000;
    s.eng[0].seen = true;
    s.eng[0].rpm.set(0.0f, now);
    s.eng[0].oilPressPa.set(0.0f, now);
    alarmsEvaluate(o, s, ais, now);
    alarmsEvaluate(o, s, ais, now + 10000);
    ok(!o.rt[ALM_OIL_PRESS].active, "stopped engine does not alarm on oil pressure");

    // Now run it, with fresh broadcasts every tick as a real bus would deliver
    // (RPM is a 10 Hz PGN, so it must stay inside TTL_FAST for the "is it
    // turning?" test to hold across the whole debounce window).
    for (uint32_t t = now + 10000; t <= now + 20000; t += 500) {
      s.eng[0].rpm.set(1800.0f, t);
      s.eng[0].oilPressPa.set(50000.0f, t);           // ~7 psi, running: real fault
      alarmsEvaluate(o, s, ais, t);
    }
    ok(o.rt[ALM_OIL_PRESS].active, "running engine alarms on low oil pressure");

    // Shutting down must silence it rather than latch a false fault.
    for (uint32_t t = now + 20500; t <= now + 30000; t += 500) {
      s.eng[0].rpm.set(0.0f, t);
      s.eng[0].oilPressPa.set(0.0f, t);
      alarmsEvaluate(o, s, ais, t);
    }
    ok(!o.rt[ALM_OIL_PRESS].active, "shutting down clears the oil alarm"); }

  // Anchor watch: no alarm without a fix, alarm when dragged beyond the circle.
  { AlarmSet an; alarmsInitDefaults(an);
    an.cfg[ALM_ANCHOR] = { true, 50.0f, 0, 10.0f };
    AisTable ais; N2kState s;
    uint32_t now = 200000;
    an.anchorSet = true; an.anchorLat = 41.5; an.anchorLon = -71.3;

    alarmsEvaluate(an, s, ais, now);              // no position at all
    ok(!an.rt[ALM_ANCHOR].active, "no anchor alarm without a fix");

    double la, lo;
    geoProject(41.5, -71.3, 0.0, 20.0, la, lo);   // 20 m out: inside the circle
    s.nav.lat.set(la, now); s.nav.lon.set(lo, now);
    alarmsEvaluate(an, s, ais, now);
    ok(!an.rt[ALM_ANCHOR].active, "riding inside the swing circle is quiet");

    geoProject(41.5, -71.3, 0.0, 120.0, la, lo);  // dragged well clear
    s.nav.lat.set(la, now); s.nav.lon.set(lo, now);
    alarmsEvaluate(an, s, ais, now);
    ok(an.rt[ALM_ANCHOR].active, "dragging past the circle alarms"); }

  // Priority: shallow water outranks a low battery.
  { AlarmSet p; alarmsInitDefaults(p);
    p.rt[ALM_LOW_VOLT].active = true;
    p.rt[ALM_SHALLOW].active  = true;
    ok(alarmsTop(p) == ALM_SHALLOW, "shallow water is the top alarm");
    p.rt[ALM_SHALLOW].active = false;
    ok(alarmsTop(p) == ALM_LOW_VOLT, "low battery surfaces once shallow clears");
    p.rt[ALM_LOW_VOLT].active = false;
    ok(alarmsTop(p) == -1, "no alarms -> -1"); }
}

// ── trip detection and day stats ────────────────────────────────────────────
static void test_trips() {
  printf("trips\n");
  TripCfg c;                       // defaults: 20 s to start, 10 min to end
  TripStats t; DayStats d;
  const uint32_t DK = tripDateKey(2026, 8, 17);

  // Feed samples at 250 ms, like the real UI tick.
  auto run = [&](uint32_t fromMs, uint32_t toMs, float sog, float rpm, float lph,
                 TripEvent* got = nullptr) {
    for (uint32_t ms = fromMs; ms <= toMs; ms += 250) {
      TripEvent e = tripUpdate(t, d, c, sog, rpm, lph, ms, 1755400000u, DK);
      if (e != TE_NONE && got) *got = e;
    }
  };

  // A brief surge alongside must NOT open a trip.
  TripEvent ev = TE_NONE;
  run(1000, 10000, 1.5f, NAN, NAN, &ev);          // moving, but only 9 s
  ok(t.state == TRIP_IDLE, "9 s of motion does not start a trip");
  ok(ev == TE_NONE, "no start event from a surge");

  // Motion must be CONTINUOUS: a gap resets the hold timer.
  run(10250, 15000, 0.0f, NAN, NAN);
  ok(t.movingSinceMs == 0, "stopping resets the start-hold timer");

  // Sustained motion opens the trip.
  ev = TE_NONE;
  run(20000, 45000, 3.0f, 1800.0f, 20.0f, &ev);
  ok(ev == TE_STARTED, "sustained motion starts a trip");
  ok(t.state == TRIP_UNDERWAY, "state is under way");

  // Accumulation: 3 m/s and 20 L/h. Run a clean 100 s and check both.
  TripStats t2; DayStats d2;
  t2.state = TRIP_UNDERWAY; t2.lastTickMs = 0; t2.stateSinceMs = 0;
  for (uint32_t ms = 100000; ms <= 200000; ms += 250)
    tripUpdate(t2, d2, c, 3.0f, 1800.0f, 20.0f, ms, 1755400000u, DK);
  near(t2.distanceM, 3.0 * 100.0, 2.0, "trip distance = SOG x time");
  near(t2.fuelL, 20.0 * 100.0 / 3600.0, 0.02, "trip fuel = rate x time");
  near(d2.distanceM, 3.0 * 100.0, 2.0, "day distance tracks too");

  // A pause does NOT end the trip — this is the bridge/lock/lunch case.
  run(45250, 100000, 0.0f, 0.0f, NAN);
  ok(t.state == TRIP_PAUSED, "stopping pauses rather than ends");
  run(100250, 160000, 3.0f, 1800.0f, 20.0f);
  ok(t.state == TRIP_UNDERWAY, "moving again resumes the SAME trip");

  // Only a long stop ends it.
  ev = TE_NONE;
  run(160250, 800000, 0.0f, 0.0f, NAN, &ev);
  ok(ev == TE_ENDED, "a long stop ends the trip");
  ok(t.state == TRIP_IDLE, "state returns to idle");

  // Missing senders must not fabricate motion.
  { TripStats q; DayStats qd; TripEvent e = TE_NONE;
    for (uint32_t ms = 1000; ms <= 60000; ms += 250) {
      TripEvent r = tripUpdate(q, qd, c, NAN, NAN, NAN, ms, 0, 0);
      if (r != TE_NONE) e = r;
    }
    ok(q.state == TRIP_IDLE, "no data -> no trip");
    ok(e == TE_NONE, "no data -> no events");
    near(qd.distanceM, 0.0, 1e-9, "no data -> no distance");
    near(qd.fuelL, 0.0, 1e-9, "no data -> no fuel"); }

  // Fuel at anchor counts toward the DAY but not toward a trip.
  { TripStats q; DayStats qd;
    for (uint32_t ms = 1000; ms <= 100000; ms += 250)
      tripUpdate(q, qd, c, 0.0f, 700.0f, 5.0f, ms, 1755400000u, DK);
    ok(q.state != TRIP_IDLE, "engine running does start a trip");
    ok(qd.fuelL > 0.1, "day fuel accrues while idling");
    near(qd.distanceM, 0.0, 1e-6, "no distance while stationary"); }

  // GNSS jitter below the floor contributes nothing.
  { TripStats q; DayStats qd;
    for (uint32_t ms = 1000; ms <= 300000; ms += 250)
      tripUpdate(q, qd, c, 0.05f, NAN, NAN, ms, 1755400000u, DK);
    near(qd.distanceM, 0.0, 1e-6, "sub-threshold SOG adds no distance"); }

  // A stalled caller must not credit a huge dt at the last known speed.
  { TripStats q; DayStats qd;
    tripUpdate(q, qd, c, 5.0f, NAN, NAN, 1000, 0, 0);
    tripUpdate(q, qd, c, 5.0f, NAN, NAN, 601000, 0, 0);   // 10 min gap
    ok(qd.distanceM <= 5.0 * (TRIP_MAX_DT_MS / 1000.0) + 0.01,
       "a long gap is capped, not credited in full"); }

  // Day rollover clears the day but the clock arriving late does not.
  { TripStats q; DayStats qd;
    for (uint32_t ms = 1000; ms <= 60000; ms += 250)
      tripUpdate(q, qd, c, 3.0f, NAN, 10.0f, ms, 0, 0);   // clock not set yet
    double before = qd.distanceM;
    ok(before > 100.0, "distance accrues before the clock is known");
    tripUpdate(q, qd, c, 3.0f, NAN, 10.0f, 60250, 1755400000u, DK);
    ok(qd.dateKey == DK, "first real date is adopted");
    near(qd.distanceM, before, 5.0, "adopting a date does NOT wipe the day");
    tripUpdate(q, qd, c, 3.0f, NAN, 10.0f, 60500, 1755500000u,
               tripDateKey(2026, 8, 18));
    ok(qd.dateKey == tripDateKey(2026,8,18), "date advances at midnight");
    near(qd.distanceM, 0.0, 5.0, "a new day starts from zero"); }
}

// ── chart format round trip ─────────────────────────────────────────────────
// Parses test/testcell.n2c — written by tools/make_test_cell.py — with the SAME
// chartParse() that runs on the boat. This is the only way to verify the chart
// pipeline's byte-level contract without GDAL, an ENC and a card reader: if
// Python and C++ ever disagree about endianness, field order, record size or
// point accounting, it fails here rather than at sea.
struct StdioStream {
  FILE* f;
  bool read(void* dst, size_t n) { return fread(dst, 1, n, f) == n; }
};

static void test_chart_format() {
  printf("chart format\n");

  FILE* f = fopen("testcell.n2c", "rb");
  if (!f) {
    printf("  SKIP: testcell.n2c missing "
           "(run: python3 ../tools/make_test_cell.py testcell.n2c)\n");
    return;
  }
  StdioStream s{f};

  static ChartFeature feats[64];
  static ChartPoint   pts[2048];
  ChartCellMeta meta;
  char err[64] = { 0 };
  bool okParse = chartParse(s, feats, 64, pts, 2048, meta, err, sizeof err);
  fclose(f);

  ok(okParse, "cell parses");
  if (!okParse) { printf("    parser said: %s\n", err); return; }

  ok(meta.featureCount == 6, "six features");
  ok(meta.pointCount == 261, "261 points total");

  // Features must arrive pre-sorted by type: the renderer paints back-to-front
  // in one linear pass and does no sorting of its own.
  bool sorted = true;
  for (uint32_t i = 1; i < meta.featureCount; i++)
    if (feats[i].type < feats[i - 1].type) sorted = false;
  ok(sorted, "features are sorted by draw order");

  // Point offsets must tile the pool exactly, with no gaps or overlaps.
  uint32_t expect = 0;
  bool tiled = true;
  for (uint32_t i = 0; i < meta.featureCount; i++) {
    if (feats[i].pointOffset != expect) tiled = false;
    expect += feats[i].pointCount;
  }
  ok(tiled, "point offsets tile the pool with no gaps");
  ok(expect == meta.pointCount, "offsets account for every point");

  // Find features by type and check the awkward values survived the round trip.
  auto find = [&](uint8_t t) -> const ChartFeature* {
    for (uint32_t i = 0; i < meta.featureCount; i++)
      if (feats[i].type == t) return &feats[i];
    return nullptr;
  };

  const ChartFeature* area = find(CF_DEPTH_AREA);
  ok(area && chartFeatureIsClosed(*area), "depth area is flagged closed");
  ok(area && area->pointCount == 4, "depth area kept its four vertices");
  ok(area && area->scaleMin == 0, "scaleMin 0 survives");

  const ChartFeature* coast = find(CF_COASTLINE);
  ok(coast && !chartFeatureIsClosed(*coast), "coastline is not closed");
  ok(coast && coast->scaleMin == 90000, "large scaleMin survives");

  // A negative attr must come back negative: int16, not uint16.
  const ChartFeature* obs = find(CF_OBSTRUCTION);
  ok(obs && obs->attr == -1, "negative attr round-trips as int16");

  // Southern/western coordinates catch sign errors in the int32 packing.
  const ChartFeature* snd = find(CF_SOUNDING);
  if (snd) {
    double la = chartI32ToDeg(pts[snd->pointOffset].lat);
    double lo = chartI32ToDeg(pts[snd->pointOffset].lon);
    near(la, -33.86,   1e-6, "negative latitude round-trips");
    near(lo, -151.21,  1e-6, "negative longitude round-trips");
    ok(snd->attr == 37, "sounding depth in decimetres");
  } else ok(false, "sounding present");

  // Bounding box spans both hemispheres in this synthetic cell.
  near(meta.minLat, -33.86, 1e-6, "bbox min latitude");
  near(meta.maxLon, -71.29, 1e-6, "bbox max longitude");

  // ── the SCAMIN filter ────────────────────────────────────────────────────
  // Zoomed in (small denominator) everything shows; zoomed out, the fine stuff
  // drops away while the coarse coastline stays.
  ok(!chartFeatureTooFine(*coast, 10000.0), "coastline drawn when zoomed in");
  ok(!chartFeatureTooFine(*coast, 90000.0), "coastline drawn exactly at its SCAMIN");
  ok(chartFeatureTooFine(*coast, 120000.0), "coastline dropped past its SCAMIN");
  ok(!chartFeatureTooFine(*area, 1e9), "scaleMin 0 is never filtered out");
  { const ChartFeature* buoy = find(CF_BUOY);
    ok(buoy && chartFeatureTooFine(*buoy, 40000.0), "buoy dropped at passage zoom");
    ok(buoy && !chartFeatureTooFine(*buoy, 8000.0), "buoy shown at harbour zoom"); }

  // ── pool exhaustion must fail cleanly, not half-load ─────────────────────
  { FILE* g = fopen("testcell.n2c", "rb");
    StdioStream s2{g};
    ChartCellMeta m2; char e2[64] = { 0 };
    bool r = chartParse(s2, feats, 2, pts, 2048, m2, e2, sizeof e2);
    fclose(g);
    ok(!r, "too many features is rejected");
    ok(e2[0] != 0, "and says why"); }

  { FILE* g = fopen("testcell.n2c", "rb");
    StdioStream s3{g};
    ChartCellMeta m3; char e3[64] = { 0 };
    bool r = chartParse(s3, feats, 64, pts, 8, m3, e3, sizeof e3);
    fclose(g);
    ok(!r, "point pool overflow is rejected");
    ok(e3[0] != 0, "and says why"); }

  // ── corrupt input ────────────────────────────────────────────────────────
  { FILE* g = tmpfile();
    const char junk[] = "NOTACHART....................";
    fwrite(junk, 1, sizeof junk, g);
    rewind(g);
    StdioStream s4{g};
    ChartCellMeta m4; char e4[64] = { 0 };
    bool r = chartParse(s4, feats, 64, pts, 2048, m4, e4, sizeof e4);
    fclose(g);
    ok(!r, "bad magic is rejected"); }
}

// ── display scale ───────────────────────────────────────────────────────────
static void test_chart_scale() {
  printf("chart scale\n");
  ChartView v;
  v.centerLat = 41.5; v.centerLon = -71.3; v.w = 690; v.h = 356;

  // 690 px at 0.1361 mm is 93.9 mm of glass. 2 nm = 3704 m across that is
  // roughly 1:39000 — a plausible harbour-approach scale, which is the sanity
  // check that matters: if this were out by 10x, SCAMIN filtering would either
  // hide everything or nothing.
  chartSetRangeNm(v, 2.0);
  double d2 = chartScaleDenom(v);
  ok(d2 > 30000 && d2 < 50000, "2 nm across a 5-inch panel is about 1:39000");

  // Scale must be linear in range: twice the range, twice the denominator.
  chartSetRangeNm(v, 4.0);
  near(chartScaleDenom(v) / d2, 2.0, 0.01, "denominator scales with range");

  // Zooming IN must reduce the denominator, or the SCAMIN test is inverted.
  chartSetRangeNm(v, 0.5);
  ok(chartScaleDenom(v) < d2, "zooming in lowers the scale denominator");
}

// ── device naming ───────────────────────────────────────────────────────────
static void test_devnames() {
  printf("device names\n");
  for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName();

  ok(devNameGet(DEV_BATTERY, 46, 0) == nullptr, "unnamed device has no label");

  devNameSet(DEV_BATTERY, 46, 0, "House");
  devNameSet(DEV_BATTERY, 47, 0, "Start");
  // The collision case again: same instance, different source, so the two
  // labels must not land on each other.
  ok(std::string(devNameGet(DEV_BATTERY, 46, 0)) == "House", "label sticks to its source");
  ok(std::string(devNameGet(DEV_BATTERY, 47, 0)) == "Start", "and the other source keeps its own");

  // Kind is part of the key: a tank and a battery may share source+instance.
  devNameSet(DEV_TANK, 46, 0, "Port Fuel");
  ok(std::string(devNameGet(DEV_TANK, 46, 0)) == "Port Fuel", "tank named independently");
  ok(std::string(devNameGet(DEV_BATTERY, 46, 0)) == "House", "battery label unaffected");

  // Renaming updates in place rather than consuming another slot.
  devNameSet(DEV_BATTERY, 46, 0, "House Bank");
  ok(std::string(devNameGet(DEV_BATTERY, 46, 0)) == "House Bank", "rename replaces");
  { int used = 0;
    for (int i = 0; i < DEV_NAMES_MAX; i++) if (g_devNames[i].used) used++;
    ok(used == 3, "renaming did not consume a second slot"); }

  // Clearing removes the entry, so a blank field is how you undo a name.
  devNameSet(DEV_BATTERY, 46, 0, "");
  ok(devNameGet(DEV_BATTERY, 46, 0) == nullptr, "empty name clears the label");

  // Falling back to the identity, and using the name when there is one.
  char b[40];
  devNameLabel(DEV_BATTERY, 46, 0, b, sizeof b);
  ok(std::string(b).find("46") != std::string::npos, "unnamed falls back to the identity");
  devNameLabel(DEV_BATTERY, 47, 0, b, sizeof b);
  ok(std::string(b) == "Start", "named device shows its name");

  // A long name must be truncated, not overflow the fixed buffer.
  devNameSet(DEV_TANK, 12, 3, "An Extremely Long Tank Name That Will Not Fit");
  ok(strlen(devNameGet(DEV_TANK, 12, 3)) == DEV_NAME_MAX - 1, "long names are truncated safely");

  // NVS keys must be unique per (kind, source, instance) and short enough for
  // the 15-character limit Preferences imposes.
  { char k1[16], k2[16], k3[16];
    devNameKey(DEV_BATTERY, 46, 0, k1, sizeof k1);
    devNameKey(DEV_TANK,    46, 0, k2, sizeof k2);
    devNameKey(DEV_BATTERY, 46, 1, k3, sizeof k3);
    ok(std::string(k1) != std::string(k2), "kind changes the key");
    ok(std::string(k1) != std::string(k3), "instance changes the key");
    ok(strlen(k1) < 15, "key fits the NVS limit"); }

  // ── amp-hours drawn ──────────────────────────────────────────────────────
  // The library hands this field over in coulombs (its scale is 3600), so the
  // 554400 that appeared on screen is 154 Ah - which against a 920 Ah bank at
  // 84 % SOC is amp-hours consumed, not bank capacity.
  { BatteryState b;
    uint32_t now = 90000;
    isNan(battConsumedAh(b, now), "nothing reported -> NAN");

    b.capacityC.set(554400.0f, now);
    near(battConsumedAh(b, now), 154.0, 0.01, "554400 coulombs is 154 Ah");
    near(battConsumedAh(b, now) / 920.0 * 100.0, 16.74, 0.05,
         "154 Ah of a 920 Ah bank is a 17 % draw, matching 84 % SOC");

    b.capacityC.set(3600.0f, now);
    near(battConsumedAh(b, now), 1.0, 1e-4, "3600 coulombs is 1 Ah");

    b.capacityC.set(554400.0f, now - TTL_SLOW - 1);
    isNan(battConsumedAh(b, now), "stale value goes NAN like everything else");

    b.capacityC.set(1.0e9f, now);
    isNan(battConsumedAh(b, now), "implausible draw is rejected, not shown");
    b.capacityC.set(0.0f, now);
    isNan(battConsumedAh(b, now), "zero is not a reading"); }

  // ── slot identity ─────────────────────────────────────────────────
  // A slot claimed by a device that then reports nothing usable stays unseen
  // and is legitimately reclaimed. It must not hand the next device the
  // previous one's readings.
  { BatteryState b[N2K_MAX_BATTERIES];
    uint32_t now = 50000;

    int i0 = battSlot(b, 225, 239);
    eq(i0, 0, "first device claims slot 0");
    b[i0].capacityC.set(554400.0f, now);       // written, but nothing set `seen`

    int i1 = battSlot(b, 30, 1);
    eq(i1, 0, "unseen slot is reclaimed");
    eq((int)b[0].source, 30,   "reclaimed slot carries the new source");
    eq((int)b[0].instance, 1,  "reclaimed slot carries the new instance");
    isNan(b[0].capacityC.get(now, TTL_SLOW),
          "reclaimed slot does not inherit the old device's reading");

    // A slot that IS seen belongs to its device and is never handed away.
    b[0].seen = true;
    eq(battSlot(b, 30, 1), 0, "seen slot matches its own device");
    eq(battSlot(b, 225, 239), 1, "a different device gets a different slot");

    // Identity is (source, instance) together - the collision case.
    b[1].seen = true;
    eq(battSlot(b, 225, 239), 1, "same source+instance is the same battery");
    eq(battSlot(b, 99, 239), 2,  "same instance, different source is not"); }

  // Tanks allocate slots the same way and had the same defect.
  { TankState t[N2K_MAX_TANKS];
    uint32_t now = 50000;
    int i0 = tankSlot(t, 12, 130);
    eq(i0, 0, "first tank claims slot 0");
    t[i0].levelPct.set(88.0f, now);

    int i1 = tankSlot(t, 40, 2);
    eq(i1, 0, "unseen tank slot is reclaimed");
    eq((int)t[0].source, 40, "reclaimed tank slot carries the new source");
    isNan(t[0].levelPct.get(now, TTL_SLOW),
          "reclaimed tank slot does not inherit the old level"); }

  // ── recording part boundaries ────────────────────────────────────────────
  // Trip parts close at the top of each wall-clock hour so they upload while
  // the boat is still moving.
  // 1766930400 = 490814 * 3600, an actual top of hour (computed, not assumed:
  // the first version of this test used a plausible-looking epoch that was
  // 20 minutes past the hour, and failed against a correct function).
  { eq(nextHourEpoch(1766930400), 1766934000, "a part opened exactly on the hour runs the full hour");
    eq(nextHourEpoch(1766930401), 1766934000, "one second past the hour still closes at the next");
    eq(nextHourEpoch(1766933999), 1766934000, "one second before the boundary closes at the boundary");
    ok(nextHourEpoch(1766929530) % 3600 == 0, "every boundary is a top of hour"); }

  // ── trip computers ───────────────────────────────────────────────────────
  { FuelTrip t;
    // An hour at 10 kn burning 40 L/h, ticked in 1 s steps.
    const float sog = 5.1444f;                 // 10 kn in m/s
    for (int i = 0; i < 3600; i++) fuelTripTick(t, sog, 40.0f, true, 1.0, 0.10f);
    near(t.distanceM / 1852.0, 10.0, 0.01, "an hour at 10 kn logs 10 nm");
    near(t.fuelL, 40.0, 0.01,              "an hour at 40 L/h logs 40 L");
    near(t.underwaySec, 3600.0, 0.5,       "underway time counts while moving");
    near(fuelTripEconMpl(t) , 1852.0 * 10 / 40.0, 0.5, "economy is distance over fuel");

    // Missing senders must not fabricate anything. Fuel still accrues without
    // SOG (idling at the dock burns real fuel) and distance without a fuel
    // sender, so each case gets its own accumulator.
    { FuelTrip q; fuelTripTick(q, NAN, 40.0f, false, 1.0, 0.10f);
      near(q.distanceM, 0.0, 1e-9, "no SOG, no distance");
      ok(q.fuelL > 0,              "idling still burns fuel"); }
    { FuelTrip q; fuelTripTick(q, 5.0f, NAN, true, 1.0, 0.10f);
      near(q.fuelL, 0.0, 1e-9,     "no fuel rate, no fuel");
      near(q.distanceM, 5.0, 1e-6, "distance still accrues"); }
    { FuelTrip q; fuelTripTick(q, 5.0f, 40.0f, true, 0.0, 0.10f);
      near(q.distanceM, 0.0, 1e-9, "zero dt is a no-op"); }

    // The economy floor: a fresh reset must not show a wild ratio.
    FuelTrip r;
    fuelTripTick(r, 5.0f, 4.0f, true, 30.0, 0.10f);   // 30 s: 150 m on 0.033 L
    isNan(fuelTripEconMpl(r), "too little fuel burned for a meaningful ratio");

    fuelTripReset(t, 1723900000u);
    near(t.distanceM, 0.0, 1e-9, "reset zeroes the accumulators");
    ok(t.startEpoch == 1723900000u, "reset stamps the epoch");

    // THE regression that shipped: the UI ticks at 4 Hz, and accumulating
    // seconds as (uint32_t)(0.25 + 0.5) adds ZERO on every tick. A minute of
    // running at the real tick rate must count a minute, not stay at 0:00.
    FuelTrip rt;
    for (int i = 0; i < 240; i++) fuelTripTick(rt, 5.0f, 40.0f, true, 0.25, 0.10f);
    near(rt.underwaySec, 60.0, 0.01, "a minute of 250 ms ticks counts a minute");

    // And the same for the day/trip accumulators, which had the identical bug.
    { TripStats ts; DayStats d; TripCfg cfg;
      uint32_t ms = 1000;
      for (int i = 0; i < 240; i++) {
        tripUpdate(ts, d, cfg, 5.0f, 900.0f, 40.0f, ms, 0, 0);
        ms += 250;
      }
      near(d.underwaySec, 59.75, 0.3, "day underway advances at 4 Hz too"); } }

  // ── the engines-on edge ──────────────────────────────────────────────────
  { EngineOnEdge e;
    uint32_t t = 1000;
    ok(!engineOnEdge(e, NAN, t),        "no rpm, no edge");
    ok(engineOnEdge(e, 900.0f, t += 1000),  "start fires the edge");
    ok(!engineOnEdge(e, 900.0f, t += 1000), "running is not a second edge");

    // A fast-packet dropout mid-cruise: rpm NAN for 10 s, then back. The
    // engine-pulsing episode proved this happens in normal running; it must
    // NOT read as an engine stop.
    for (int i = 0; i < 10; i++)
      ok(!engineOnEdge(e, NAN, t += 1000), "dropout does not end the run");
    ok(!engineOnEdge(e, 900.0f, t += 1000), "recovery after a dropout is not a start");

    // A real stop: off for the full hold, then a start the next morning.
    for (int i = 0; i < 31; i++) engineOnEdge(e, NAN, t += 1000);
    ok(!e.running, "31 s of silence is a real stop");
    ok(engineOnEdge(e, 800.0f, t += 1000), "the next start fires again"); }

  // ── economy and distance formatting ──────────────────────────────────────
  { // 1 nm/gal is 1852 m per 3.785 L.
    near(uEcon((float)(1852.0 / 3.785411784), DIST_NM, VOL_GAL), 1.0, 1e-3,
         "uEcon: nm per US gallon");
    near(uEcon(1000.0f, DIST_KM, VOL_L), 1.0, 1e-6, "uEcon: km per litre");
    isNan(uEcon(NAN, DIST_NM, VOL_GAL), "uEcon passes NAN through");

    ok(strcmp(uDistFmt(5.25f),   "%.2f") == 0, "short distances get 2 decimals");
    ok(strcmp(uDistFmt(99.99f),  "%.2f") == 0, "99.99 still fits 2 decimals");
    ok(strcmp(uDistFmt(99.996f), "%.1f") == 0, "99.996 would round to 100.00 - drop to 1");
    ok(strcmp(uDistFmt(250.0f),  "%.1f") == 0, "three digits get 1 decimal"); }

  // ── DC display order ─────────────────────────────────────────────────────
  // Monitored banks (the ones reporting amp-hours drawn) first, then by label.
  { for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName();
    BatteryState b[N2K_MAX_BATTERIES];
    uint32_t now = 60000;

    // Deliberately built in an unhelpful order, the way address claims arrive.
    b[0].seen = true; b[0].source = 46;  b[0].instance = 0;    // "Windlass"
    b[1].seen = true; b[1].source = 225; b[1].instance = 239;  // "House", has Ah
    b[2].seen = true; b[2].source = 5;   b[2].instance = 50;   // "Bow", has Ah
    b[3].seen = true; b[3].source = 99;  b[3].instance = 1;    // unnamed
    b[1].capacityC.set(554400.0f, now);
    b[2].capacityC.set(180000.0f, now);
    devNameSet(DEV_BATTERY, 46,  0,   "Windlass");
    devNameSet(DEV_BATTERY, 225, 239, "House");
    devNameSet(DEV_BATTERY, 5,   50,  "Bow");

    int o[N2K_MAX_BATTERIES];
    int n = battDisplayOrder(b, now, o, N2K_MAX_BATTERIES);
    eq(n, 4, "every visible battery is ordered");
    eq(o[0], 2, "Bow leads: reports amp-hours, and B sorts before H");
    eq(o[1], 1, "House second: also reports amp-hours");
    eq(o[2], 0, "Windlass third: named, but reports no amp-hours");
    eq(o[3], 3, "unnamed devices collect at the bottom");

    // The amp-hours tier outranks having a name: an unnamed monitored bank is
    // still the more useful card, so it must not fall to the bottom.
    b[3].capacityC.set(90000.0f, now);
    n = battDisplayOrder(b, now, o, N2K_MAX_BATTERIES);
    eq(o[2], 3, "an unnamed bank reporting amp-hours outranks a named one without");
    eq(o[3], 0, "Windlass drops below it");
    b[3].capacityC = N2kVal();

    // Hidden devices take no part.
    devSetHidden(DEV_BATTERY, 225, 239, true);
    n = battDisplayOrder(b, now, o, N2K_MAX_BATTERIES);
    eq(n, 3, "a hidden battery is left out of the order");
    eq(o[0], 2, "the remaining monitored bank still leads");
    devSetHidden(DEV_BATTERY, 225, 239, false);

    // Stale amp-hours must drop a bank back into the alphabetical group, or a
    // card would keep a promoted position it no longer earns.
    b[2].capacityC.set(180000.0f, now - TTL_SLOW - 1);
    n = battDisplayOrder(b, now, o, N2K_MAX_BATTERIES);
    eq(o[0], 1, "House leads once Bow's amp-hours go stale");
    eq(o[1], 2, "Bow falls back into the alphabetical group");

    ok(battLabelCmp("bow", "House") < 0, "compare is case-insensitive");
    ok(battLabelCmp("House", "House") == 0, "equal labels compare equal");
    for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName(); }

  // ── name persistence is enumerable ───────────────────────────────────────
  // Names are stored one NVS key per device, and Preferences cannot list its
  // keys. The loader used to guess the key space as instances 0..7, so a name
  // on DC 239 saved fine and vanished on reboot. The index has to carry every
  // entry regardless of how high its instance runs.
  { for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName();

    ok(devNameSet(DEV_BATTERY, 225, 239, "House"),    "name a high DC instance");
    ok(devNameSet(DEV_BATTERY, 5,   50,  "Thruster"), "name another");
    ok(devNameSet(DEV_BATTERY, 46,  0,   "Start"),    "name a low one");
    devSetHidden(DEV_TANK, 12, 130, true);            // hidden, never named

    uint8_t idx[DEV_NAMES_MAX * 3];
    int n = devNamesIndex(idx, sizeof idx);
    eq(n, 4, "every persistable entry is in the index");

    bool has225 = false, has5 = false, hasTank = false, lowOnly = true;
    for (int i = 0; i < n; i++) {
      uint8_t kind = idx[i*3], src = idx[i*3+1], inst = idx[i*3+2];
      if (kind == DEV_BATTERY && src == 225 && inst == 239) has225 = true;
      if (kind == DEV_BATTERY && src == 5   && inst == 50)  has5   = true;
      if (kind == DEV_TANK    && src == 12  && inst == 130) hasTank = true;
      if (inst >= 8) lowOnly = false;
    }
    ok(has225,   "SA 225 / DC 239 survives the round trip");
    ok(has5,     "SA 5 / DC 50 survives the round trip");
    ok(hasTank,  "a hidden-but-unnamed device is persisted too");
    ok(!lowOnly, "the index is not limited to instances 0-7");

    // Keys must stay distinct and inside the 15-char Preferences limit.
    char ka[16], kb[16];
    devNameKey(DEV_BATTERY, 225, 239, ka, sizeof ka);
    devNameKey(DEV_TANK,    225, 239, kb, sizeof kb);
    ok(strcmp(ka, kb) != 0, "kind is part of the key");
    ok(strlen(ka) < 15,     "key fits the NVS limit");

    // An entry with neither a name nor a hidden flag is not worth a key.
    devNameSet(DEV_BATTERY, 46, 0, "");
    eq(devNamesIndex(idx, sizeof idx), 3, "cleared entries leave the index");

    for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName(); }

  // ── hiding ───────────────────────────────────────────────────────────────
  { for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName();
    ok(!devHidden(DEV_BATTERY, 5, 50), "unknown device is visible by default");

    devSetHidden(DEV_BATTERY, 5, 50, true);
    ok(devHidden(DEV_BATTERY, 5, 50), "hiding takes effect");
    ok(!devHidden(DEV_BATTERY, 5, 51), "and does not leak to a neighbour instance");
    ok(!devHidden(DEV_TANK, 5, 50), "nor across kinds");

    // A hidden device with no name must survive: an "empty name deletes the
    // entry" rule would silently un-hide it on the next edit.
    devNameSet(DEV_BATTERY, 5, 50, "");
    ok(devHidden(DEV_BATTERY, 5, 50), "clearing the name keeps it hidden");

    // Naming a hidden device keeps it hidden.
    devNameSet(DEV_BATTERY, 5, 50, "Charger rail");
    ok(devHidden(DEV_BATTERY, 5, 50), "naming does not un-hide");
    ok(std::string(devNameGet(DEV_BATTERY, 5, 50)) == "Charger rail", "and the name sticks");

    // Un-hiding a device that has no name should drop the entry entirely.
    devEntrySet(DEV_BATTERY, 5, 50, "", false);
    ok(!devHidden(DEV_BATTERY, 5, 50), "un-hidden again");
    ok(devNameGet(DEV_BATTERY, 5, 50) == nullptr, "and no label left behind");
    { int used = 0;
      for (int i = 0; i < DEV_NAMES_MAX; i++) if (g_devNames[i].used) used++;
      ok(used == 0, "an entry with neither name nor hide is released"); } }

  // A hidden battery must be excluded from the low-voltage alarm, or hiding a
  // charger rail parked at 11.5 V would leave the alarm on forever.
  { for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName();
    AlarmSet al; alarmsInitDefaults(al);
    al.cfg[ALM_LOW_VOLT] = { true, 11.8f, 0, 0.4f };
    AisTable ais; N2kState st;
    uint32_t now = 500000;
    st.batt[0].seen = true; st.batt[0].source = 5;  st.batt[0].instance = 50;
    st.batt[0].volts.set(11.5f, now);                       // the nuisance source
    st.batt[1].seen = true; st.batt[1].source = 47; st.batt[1].instance = 0;
    st.batt[1].volts.set(13.1f, now);                       // the real bank

    alarmsEvaluate(al, st, ais, now);
    alarmsEvaluate(al, st, ais, now + 1000);
    ok(al.rt[ALM_LOW_VOLT].active, "the low source alarms while visible");

    devSetHidden(DEV_BATTERY, 5, 50, true);
    st.batt[0].volts.set(11.5f, now + 2000);
    st.batt[1].volts.set(13.1f, now + 2000);
    alarmsEvaluate(al, st, ais, now + 2000);
    ok(!al.rt[ALM_LOW_VOLT].active, "hiding it clears the alarm");
    for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName(); }

  // Filling the table must refuse gracefully, not scribble.
  { for (int i = 0; i < DEV_NAMES_MAX; i++) g_devNames[i] = DevName();
    for (int i = 0; i < DEV_NAMES_MAX; i++)
      ok(devNameSet(DEV_BATTERY, (uint8_t)i, 0, "x") || i >= DEV_NAMES_MAX, "fills");
    ok(!devNameSet(DEV_BATTERY, 200, 0, "overflow"), "full table refuses a new name"); }
}

int main() {
  test_units();
  test_staleness();
  test_derived();
  test_geo();
  test_ais();
  test_alarms();
  test_trips();
  test_chart_format();
  test_chart_scale();
  test_devnames();
  printf("\n%d checks, %d failed\n", g_run, g_fail);
  return g_fail ? 1 : 0;
}
