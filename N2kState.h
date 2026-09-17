/* ============================================================================
 * N2kState.h  -  the decoded NMEA 2000 data model
 *
 * This is the whole contract between the bus side (N2kHandlers.h, running on
 * the N2K task) and the screen side (the four tabs, running on the UI task).
 * The .ino takes one mutex-protected snapshot per UI tick and hands the copy to
 * the tabs; nothing else crosses the thread boundary.
 *
 * WHY EVERY VALUE CARRIES A TIMESTAMP
 * -----------------------------------
 * The single biggest difference between an OBD display and an N2k display: OBD
 * is request/response, so silence means "I asked and got nothing". N2k is pure
 * broadcast - a value simply stops arriving when its sender is unplugged, gets
 * a wet connector, or loses its own sensor. A depth of 12.0 ft that stopped
 * updating four minutes ago looks exactly like a live 12.0 ft, and that is the
 * reading that puts a boat on the bottom. So every field is an N2kVal carrying
 * the millis() of its last update, and every read goes through get(now, ttl),
 * which returns NAN once the value is older than its time-to-live. Stale data
 * disappears from the screen rather than lying.
 *
 * TTLs are per-quantity because broadcast rates differ by two orders of
 * magnitude (position rapid-update is 10 Hz; engine hours is 0.1 Hz).
 *
 * Units are SI throughout, temperatures in Celsius - see Units.h.
 *
 * Arduino-free on purpose: host-testable (test/host_test.cpp).
 * ============================================================================ */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "DeviceNames.h"

// ── capacities ──────────────────────────────────────────────────────────────
// Fixed arrays, no heap: this state lives for the life of the device and is
// copied under a mutex every 250 ms. Bump these if your boat is bigger.
#define N2K_MAX_ENGINES    2
#define N2K_MAX_TANKS      8
#define N2K_MAX_BATTERIES  8

// ── time-to-live per quantity (ms) ──────────────────────────────────────────
// Roughly 4-6x the standard broadcast interval: long enough that one dropped
// frame never blanks a gauge, short enough that a dead sender is obvious within
// a couple of seconds on the fast stuff.
static const uint32_t TTL_FAST   = 3000;    // 10 Hz PGNs: position, COG/SOG, RPM, heading
static const uint32_t TTL_NORMAL = 8000;    // 1-2 Hz: depth, wind, speed, engine dynamic
static const uint32_t TTL_SLOW   = 45000;   // 0.1-0.4 Hz: tanks, temps, baro, engine hours
static const uint32_t TTL_STATIC = 600000;  // AIS static data (name, dimensions) - 6 min

// ── one timestamped value ───────────────────────────────────────────────────
// Templated because latitude/longitude must be double: float32 resolves to
// ~2.4 m at 180 degrees, which is visible jitter on a zoomed-in chart.
template <typename T>
struct N2kValT {
  T        v  = (T)NAN;
  uint32_t ms = 0;              // millis() at last update; 0 = never seen

  void set(T x, uint32_t now) { v = x; ms = now ? now : 1; }   // never store 0

  // The only sanctioned read. Unsigned subtraction makes the 49.7-day millis()
  // wrap a non-event: (now - ms) stays correct across the rollover.
  T get(uint32_t now, uint32_t ttl) const {
    return (ms != 0 && (uint32_t)(now - ms) <= ttl) ? v : (T)NAN;
  }
  bool fresh(uint32_t now, uint32_t ttl) const {
    return ms != 0 && (uint32_t)(now - ms) <= ttl;
  }
  uint32_t ageMs(uint32_t now) const { return ms ? (uint32_t)(now - ms) : UINT32_MAX; }
};

typedef N2kValT<float>  N2kVal;
typedef N2kValT<double> N2kValD;

// ── environment ─────────────────────────────────────────────────────────────
struct EnvState {
  // 128267 Water Depth. depthM is BELOW THE TRANSDUCER as the PGN defines it;
  // offsetM is the sender's configured offset (positive = distance from surface
  // to transducer, so add it for depth below surface; negative = keel offset,
  // so add it for depth below keel). We keep both raw and let the UI apply it,
  // because getting this backwards is a grounding, not a cosmetic bug.
  N2kVal depthM, depthOffsetM;

  // 130306 Wind Data, split by reference. A masthead unit sends apparent; a
  // multi-function sender may also compute true. They are NOT interchangeable
  // and merging them into one "wind" field is how displays end up lying.
  N2kVal awsMs,  awaRad;        // apparent: speed + angle relative to bow, +stbd
  N2kVal twsMs,  twaRad;        // true, boat-referenced (N2kWind_True_boat)
  N2kVal gwsMs,  gwdRad;        // ground/true-north referenced: speed + direction

  N2kVal waterTempC;            // 130310 / 130316 sea temperature
  N2kVal airTempC;              // 130310 / 130311 outside air
  N2kVal cabinTempC;            // 130312 / 130316 inside
  N2kVal baroPa;                // 130310 / 130311 atmospheric pressure
  N2kVal humidityPct;           // 130311 relative humidity

  N2kVal stwMs;                 // 128259 speed through water (paddlewheel)
  N2kVal logM, tripLogM;        // 128275 distance log, cumulative + trip

  N2kVal pitchRad, rollRad, yawRad;   // 127257 attitude
};

// ── engine ──────────────────────────────────────────────────────────────────
struct EngineState {
  bool     seen = false;        // has instance N ever transmitted?
  N2kVal   rpm;                 // 127488
  N2kVal   boostPa;             // 127488
  int8_t   tiltTrim = -128;     // 127488, percent; -128 = not available
  uint32_t tiltMs   = 0;

  N2kVal   oilPressPa, oilTempC, coolantTempC, coolantPressPa,   // 127489
           fuelPressPa, altVoltage, fuelRateLph, hoursS,
           loadPct, torquePct;

  // 127489 discrete status bits - the engine's own alarm word. Kept raw so the
  // Alarms module can decide policy; a display that silently drops these is
  // hiding the ECU's opinion of itself.
  uint16_t status1 = 0, status2 = 0;
  uint32_t statusMs = 0;
};

struct TankState {
  bool     seen     = false;
  uint8_t  source   = 255;      // see the note on battery identity below
  uint8_t  instance = 0;
  uint8_t  fluidType = 0xFF;    // tN2kFluidType: 0 fuel, 1 water, 2 gray, 3 live well, 4 oil, 5 black
  N2kVal   levelPct;            // 127505
  N2kVal   capacityL;
};

// IDENTITY IS (SOURCE ADDRESS, INSTANCE), NOT INSTANCE ALONE
// ----------------------------------------------------------
// The standard says a DC instance identifies a battery bank uniquely across the
// bus. In practice it frequently does not: chargers, inverters, shunts and
// engine gateways all ship defaulted to instance 0, and a boat with several of
// them has genuine collisions. Keying on instance alone merges those devices
// into one impossible battery whose voltage jumps between banks.
//
// So a battery is identified by the device that reported it AND the instance it
// claimed. The trade-off worth knowing: a device that re-claims a different
// source address (address conflict, or a reboot in a different order) appears
// as a new battery until its old entry ages out. Merging distinct banks is the
// worse failure, because it produces confident wrong numbers rather than an
// obvious duplicate.
struct BatteryState {
  bool     seen     = false;
  uint8_t  source   = 255;       // reporting device's N2K source address
  uint8_t  instance = 0;         // DC instance it claimed
  N2kVal   volts, amps, tempC;   // 127508 Battery Status

  // 127506 DC Detailed Status - what turns a voltage into a fuel gauge.
  //
  // capacityC is in COULOMBS (amp-seconds): ParseN2kPGN127506 reads it with
  // Get2ByteUDouble(3600, ...), where 3600 is a SCALE FACTOR, not a divisor.
  // Decoded and kept for the raw log, but NOT displayed - see SystemsTab.h for
  // why the field's meaning is not trustworthy across vendors.
  N2kVal   socPct, sohPct, timeRemainS, rippleV, capacityC;
  uint8_t  dcType   = 0xFF;      // tN2kDCType: 0 battery, 1 alternator, ...
};

struct TransState {
  bool     seen  = false;
  int8_t   gear  = -1;          // tN2kTransmissionGear: 0 fwd, 1 neutral, 2 rev
  uint32_t gearMs = 0;
  N2kVal   oilPressPa, oilTempC;   // 127493
};

// ── navigation ──────────────────────────────────────────────────────────────
struct NavState {
  N2kValD lat, lon;             // 129025 rapid / 129029 GNSS - degrees
  N2kVal  sogMs, cogRad;        // 129026
  bool    cogIsTrue = true;     // 129026 reference; magnetic COG is rare but legal

  N2kVal  headingRad;           // 127250
  bool    headingIsTrue = false;// most compasses send magnetic
  N2kVal  variationRad, deviationRad;

  // 129029 GNSS quality - the difference between a fix you can navigate on and
  // a fix you can't. Surfaced on the Nav tab rather than buried in diagnostics.
  N2kVal   altitudeM, hdop, pdop;
  uint8_t  satellites  = 0;
  uint8_t  gnssMethod  = 0xFF;  // tN2kGNSSmethod: 0 none, 1 GNSS, 2 DGNSS, 3 PGNSS-fixed, ...
  uint32_t gnssMs      = 0;
  uint16_t daysSince1970 = 0;
  double   secondsSinceMidnight = NAN;

  // active route leg - 129283 XTE, 129284 Navigation Data
  N2kVal   xteM;                // signed: positive = steer left to return (per PGN)
  N2kVal   dtwM, btwRad, wcvMs; // distance/bearing to waypoint, closing velocity
  N2kValD  wpLat, wpLon;
  uint32_t wpNumber   = 0;
  bool     arrivalCircleEntered = false;
  bool     perpendicularCrossed = false;
};

// ── the whole world ─────────────────────────────────────────────────────────
struct N2kState {
  EnvState     env;
  EngineState  eng[N2K_MAX_ENGINES];
  TankState    tank[N2K_MAX_TANKS];
  BatteryState batt[N2K_MAX_BATTERIES];
  TransState   trans;
  NavState     nav;

  // bus health, maintained by the N2K task
  uint32_t rxMsgs    = 0;       // decoded N2k messages since boot
  uint32_t rxFrames  = 0;       // raw CAN frames since boot
  uint32_t lastRxMs  = 0;       // millis() of the most recent frame
  uint8_t  ownSource = 255;     // our claimed source address (255 = not claimed)
};

// ── derived helpers (pure, host-tested) ─────────────────────────────────────

// Depth below the surface (or below keel, if the sender's offset is negative -
// that's the NMEA convention and we honour whatever the sender configured).
// Returns NAN if depth is stale, even when a cached offset is still fresh.
inline float envDepthCorrected(const EnvState& e, uint32_t now) {
  float d = e.depthM.get(now, TTL_NORMAL);
  if (isnan(d)) return NAN;
  float off = e.depthOffsetM.get(now, TTL_SLOW);
  return isnan(off) ? d : d + off;
}

// Local copy of the normaliser so this header stays independent of Units.h
// (Units.h is about display; this is about model correctness).
inline float uNorm2PiLocal(float rad) {
  const float twoPi = 6.283185307179586f;
  if (isnan(rad)) return NAN;
  rad = fmodf(rad, twoPi);
  return rad < 0 ? rad + twoPi : rad;
}

// True heading from whatever the compass gave us. A magnetic heading plus
// variation is true; without variation we cannot convert, so say so (NAN)
// rather than quietly plotting a magnetic heading on a true-north chart.
inline float navTrueHeading(const NavState& n, uint32_t now) {
  float h = n.headingRad.get(now, TTL_FAST);
  if (isnan(h)) return NAN;
  if (n.headingIsTrue) return h;
  float var = n.variationRad.get(now, TTL_SLOW);
  if (isnan(var)) return NAN;
  return uNorm2PiLocal(h + var);
}

// Velocity made good toward the active waypoint, m/s. Positive = closing.
// Some senders provide this directly (129284 WCV); when they don't, derive it
// from SOG and the angle between COG and bearing-to-waypoint.
inline float navVmg(const NavState& n, uint32_t now) {
  float wcv = n.wcvMs.get(now, TTL_NORMAL);
  if (!isnan(wcv)) return wcv;
  float sog = n.sogMs.get(now, TTL_FAST);
  float cog = n.cogRad.get(now, TTL_FAST);
  float btw = n.btwRad.get(now, TTL_NORMAL);
  if (isnan(sog) || isnan(cog) || isnan(btw)) return NAN;
  return sog * cosf(btw - cog);
}

// Time to go to the waypoint, seconds. Only meaningful while actually closing;
// a receding or stationary boat gets NAN rather than a negative or absurd ETA.
inline float navTtgS(const NavState& n, uint32_t now) {
  float dtw = n.dtwM.get(now, TTL_NORMAL);
  float vmg = navVmg(n, now);
  if (isnan(dtw) || isnan(vmg) || vmg < 0.05f) return NAN;   // < 0.1 kn: no ETA
  return dtw / vmg;
}

// Total fuel burn across every engine that is currently reporting, L/h.
// Engines that are silent contribute nothing; if none report, NAN (not 0.0,
// which would read as "not burning fuel" instead of "don't know").
inline float engTotalFuelLph(const N2kState& s, uint32_t now) {
  float sum = 0; bool any = false;
  for (int i = 0; i < N2K_MAX_ENGINES; i++) {
    float f = s.eng[i].fuelRateLph.get(now, TTL_NORMAL);
    if (!isnan(f)) { sum += f; any = true; }
  }
  return any ? sum : NAN;
}

// Nautical miles per gallon-equivalent: distance per unit fuel, in SI
// (metres per litre). Meaningless below steerage way or at idle, where the
// number explodes toward zero or infinity - return NAN in those bands.
inline float engEfficiencyMpl(const N2kState& s, uint32_t now) {
  float sog = s.nav.sogMs.get(now, TTL_FAST);
  float lph = engTotalFuelLph(s, now);
  if (isnan(sog) || isnan(lph)) return NAN;
  if (lph < 0.5f || sog < 0.5f) return NAN;                  // idle / drifting
  return sog / (lph / 3600.0f);                              // (m/s) / (L/s)
}

// Find (or claim) the slot for a tank instance. Returns -1 when full, so a boat
// with more senders than slots drops the extras rather than corrupting slot 0.
inline int tankSlot(TankState* t, uint8_t source, uint8_t instance) {
  for (int i = 0; i < N2K_MAX_TANKS; i++)
    if (t[i].seen && t[i].source == source && t[i].instance == instance) return i;
  // Reset on claim, for the reason spelled out in battSlot().
  for (int i = 0; i < N2K_MAX_TANKS; i++)
    if (!t[i].seen) {
      t[i] = TankState();
      t[i].source = source; t[i].instance = instance;
      return i;
    }
  return -1;
}
inline int battSlot(BatteryState* b, uint8_t source, uint8_t instance) {
  for (int i = 0; i < N2K_MAX_BATTERIES; i++)
    if (b[i].seen && b[i].source == source && b[i].instance == instance) return i;
  // Claiming a free slot RESETS it first. The old code only stamped the new
  // source/instance over the existing struct, so a slot that had been claimed
  // by one device and then reclaimed by another carried the first device's
  // readings under the second device's label - the exact shape of "where did
  // that number come from". Devices that report nothing usable never set
  // `seen`, so their slots really do get reclaimed in normal running.
  for (int i = 0; i < N2K_MAX_BATTERIES; i++)
    if (!b[i].seen) {
      b[i] = BatteryState();
      b[i].source = source; b[i].instance = instance;
      return i;
    }
  return -1;
}

// Amp-hours drawn out of the bank, from the 127506 field the library decodes
// as "Capacity" with a 3600 scale (so it arrives in coulombs).
//
// The field is NOT bank capacity in practice. On this boat SA 225 reports ~154
// against a 920 Ah bank at 84 % SOC, and 16 % of 920 is 147 Ah - consumed, not
// capacity. Victron populates it that way; a strictly spec-compliant device
// would not. Nothing in the message distinguishes the two readings, so the
// plausibility bound below is the only defence against a device that means the
// other thing: no small-craft bank is drawn down 5000 Ah, and showing nothing
// beats showing a confident wrong number.
inline float battConsumedAh(const BatteryState& b, uint32_t now) {
  float c = b.capacityC.get(now, TTL_SLOW);
  if (isnan(c) || c <= 0) return NAN;
  float ah = c / 3600.0f;
  return (ah > 5000.0f) ? NAN : ah;
}

// Case-insensitive compare. Written out rather than reaching for strcasecmp,
// which lives in <strings.h> on the host and is not reliably declared in the
// Arduino toolchain's headers.
inline int battLabelCmp(const char* a, const char* b) {
  for (; *a && *b; a++, b++) {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
    if (ca != cb) return ca < cb ? -1 : 1;
  }
  return *a ? 1 : (*b ? -1 : 0);
}

// What a battery is called on screen: its label, else the identity. Reports
// whether the name was the boat's or a fallback, which the sort needs.
inline bool battLabel(const BatteryState& b, char* out, size_t n) {
  const char* nm = devNameGet(DEV_BATTERY, b.source, b.instance);
  if (nm) { snprintf(out, n, "%s", nm); return true; }
  snprintf(out, n, "SA %u/DC %u", (unsigned)b.source, (unsigned)b.instance);
  return false;
}

// Display order for the DC column: banks that report amp-hours drawn first,
// then alphabetically by label. Fills `out` with slot indices and returns how
// many are visible.
//
// The monitored banks are the ones with a shunt behind them, so they carry the
// numbers worth reading and the taller cards. Floating them to the top keeps
// them above the fold no matter which slot the address claim happened to land
// in - slot order is arrival order, which is meaningless to the person looking
// at it. Three tiers, in order: reports amp-hours, then has a name, then the
// label itself. The middle tier is there because a purely alphabetical sort
// puts "SA 99/DC 1" between "House" and "Windlass", and an identity string
// interleaved with real names reads as noise. Anything still unnamed collects
// at the bottom where it is easy to work through.
//
// The amp-hours tier stays on top of all of it: an unnamed monitored bank is
// still the more useful card.
inline int battDisplayOrder(const BatteryState* b, uint32_t now, int* out, int cap) {
  int n = 0;
  for (int i = 0; i < N2K_MAX_BATTERIES && n < cap; i++) {
    if (!b[i].seen || devHidden(DEV_BATTERY, b[i].source, b[i].instance)) continue;
    out[n++] = i;
  }
  // Insertion sort: at most N2K_MAX_BATTERIES entries, and it is stable, so
  // equal labels keep a fixed order instead of swapping between refreshes.
  for (int i = 1; i < n; i++) {
    const int  cur    = out[i];
    const bool curAh  = !isnan(battConsumedAh(b[cur], now));
    char curLbl[DEV_NAME_MAX + 20];
    const bool curNamed = battLabel(b[cur], curLbl, sizeof curLbl);

    int j = i - 1;
    while (j >= 0) {
      const int  o    = out[j];
      const bool oAh  = !isnan(battConsumedAh(b[o], now));
      char oLbl[DEV_NAME_MAX + 20];
      const bool oNamed = battLabel(b[o], oLbl, sizeof oLbl);

      bool curFirst;
      if (oAh != curAh)          curFirst = curAh;      // amp-hours outrank all
      else if (oNamed != curNamed) curFirst = curNamed; // named outrank unnamed
      else                       curFirst = battLabelCmp(curLbl, oLbl) < 0;
      if (!curFirst) break;
      out[j + 1] = out[j];
      j--;
    }
    out[j + 1] = cur;
  }
  return n;
}

inline const char* dcTypeName(uint8_t t) {
  switch (t) { case 0: return "Battery";   case 1: return "Alternator";
               case 2: return "Converter"; case 3: return "Solar";
               case 4: return "Wind";      default: return "DC"; }
}

inline const char* tankFluidName(uint8_t f) {
  switch (f) { case 0: return "Fuel";  case 1: return "Water";     case 2: return "Gray";
               case 3: return "Live";  case 4: return "Oil";       case 5: return "Black";
               default: return "Tank"; }
}

inline const char* gnssMethodName(uint8_t m) {
  switch (m) { case 0: return "no fix"; case 1: return "GNSS";  case 2: return "DGNSS";
               case 3: return "PPS";    case 4: return "RTK fix"; case 5: return "RTK float";
               case 6: return "est";    case 7: return "manual"; case 8: return "sim";
               default: return "--"; }
}

inline const char* gearName(int8_t g) {
  switch (g) { case 0: return "FWD"; case 1: return "NEU"; case 2: return "REV"; default: return "--"; }
}
