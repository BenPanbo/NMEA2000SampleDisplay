/* ============================================================================
 * N2kHandlers.h  -  PGN decode: the bus into N2kState
 *
 * One function per PGN, dispatched from n2kHandleMsg(). Everything writes into
 * the single global g_state under g_stateLock, because the UI task copies that
 * struct wholesale every tick.
 *
 * FOUR RULES THAT THIS FILE EXISTS TO ENFORCE
 * -------------------------------------------
 * 1. NEVER STAMP A "NOT AVAILABLE". Senders fill in only the fields they know,
 *    and a device may legitimately broadcast a PGN with almost everything set
 *    to NA. Writing that NA - with a fresh timestamp - actively erases good
 *    data from the device that DOES report it. Everything goes through the
 *    guarded setters setF/setT/setD/setI8 below, which write only real values;
 *    absent values age out through their TTL instead. See the long note there:
 *    this was a real bug, found on the water.
 *
 * 2. N2kIsNA -> NAN. The library signals "not available" with sentinel values
 *    (0xFFFF and friends decoded to specific doubles). Storing a sentinel as a
 *    number is how a display ends up showing a fuel level of 429496729%. NAN
 *    renders as "--" everywhere downstream.
 *
 * 3. Kelvin -> Celsius at the boundary. The N2k wire format and library use
 *    Kelvin. Converting here, once, means no other file ever has to remember.
 *
 * 4. A failed parse writes NOTHING. ParseN2kPGNxxxxx returning false means the
 *    message was malformed or was not what we thought; the early return leaves
 *    the previous value and its timestamp intact, so a corrupt frame ages out
 *    naturally instead of poisoning the display with a partial decode.
 *
 * Instances matter: engines, tanks and batteries are per-instance, and a twin-
 * screw boat sends two of everything. Instance 0 is not "the" engine, it is the
 * port engine, and slot lookup is by instance number throughout.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <N2kMessages.h>
#include <NMEA2000.h>
#include "AisTargets.h"
#include "N2kState.h"

// ── shared state, owned here, snapshotted by the .ino ───────────────────────
inline N2kState         g_state;
inline AisTable         g_ais;
inline SemaphoreHandle_t g_stateLock = nullptr;

// ── "not available" -> NAN ──────────────────────────────────────────────────
inline float  nz (double v) { return N2kIsNA(v) ? NAN : (float)v; }
inline double nzD(double v) { return N2kIsNA(v) ? NAN : v; }
// Kelvin -> Celsius, preserving NA.
inline float  nzT(double k) { return N2kIsNA(k) ? NAN : (float)(k - 273.15); }

// ── NEVER STAMP A "NOT AVAILABLE" ───────────────────────────────────────────
// These are the only sanctioned way to write a field, and the reason is a bug
// that cost real debugging time on the water.
//
// A PGN is a fixed set of fields, and a sender fills in only the ones it knows.
// This boat carries a "WIF-Pro Water In Fuel Monitor" at source 75 which
// transmits PGN 127489 (Engine Dynamic) once a second for BOTH engine
// instances, with every measurement field set to Not Available and only the
// discrete status words populated - its payload is literally
// 00 ff ff ff ff ff ff ff ff 7f ff 7f ff ... 00 00 00 00 7f 7f.
// It is not an engine gateway; it is an alarm module borrowing the PGN.
//
// The first version of this file called field.set(nz(x), now) unconditionally.
// nz() correctly turned NA into NAN - and then set() stamped a FRESH TIMESTAMP
// on that NAN. So four times for every real message from the actual engine
// gateway at source 69, the alarm module wiped oil pressure, coolant
// temperature, fuel rate and hours to "--" and marked them as just-updated.
// That is the engine data "pulsing in and out".
//
// The rule: a field is written only when the sender actually provided it. A
// value that stops being transmitted must age out through its TTL, which is
// what the staleness model is for - it must never be actively blanked by a
// device that simply had nothing to say about it.
//
// Each returns true if it stored something, so callers can tell whether a
// message carried any real content.
inline bool setF(N2kVal& f, double raw, uint32_t now) {
  if (N2kIsNA(raw)) return false;
  f.set((float)raw, now);
  return true;
}
inline bool setT(N2kVal& f, double kelvin, uint32_t now) {     // Kelvin -> Celsius
  if (N2kIsNA(kelvin)) return false;
  f.set((float)(kelvin - 273.15), now);
  return true;
}
inline bool setD(N2kValD& f, double raw, uint32_t now) {       // lat/lon precision
  if (N2kIsNA(raw)) return false;
  f.set(raw, now);
  return true;
}
inline bool setI8(N2kVal& f, int8_t raw, uint32_t now) {
  if (raw == N2kInt8NA) return false;
  f.set((float)raw, now);
  return true;
}

// ── environment ─────────────────────────────────────────────────────────────
inline void h128267(const tN2kMsg& m, uint32_t now) {      // Water Depth
  unsigned char sid; double depth, offset, range;
  if (!ParseN2kPGN128267(m, sid, depth, offset, range)) return;
  setF(g_state.env.depthM, depth, now);
  setF(g_state.env.depthOffsetM, offset, now);
}

inline void h130306(const tN2kMsg& m, uint32_t now) {      // Wind Data
  unsigned char sid; double spd, ang; tN2kWindReference ref;
  if (!ParseN2kPGN130306(m, sid, spd, ang, ref)) return;
  // Apparent and true are different quantities from possibly different senders.
  // Routing by reference keeps them separate; a display that overwrites one
  // with the other shows a close-hauled boat 20 knots of phantom breeze.
  switch (ref) {
    // Apparent: what the masthead unit actually feels, relative to the
    // centerline. (The library also defines N2kWind_Apprent as a deprecated
    // alias for the same value 2 - listing both would be a duplicate case.)
    case N2kWind_Apparent:
      setF(g_state.env.awsMs, spd, now); setF(g_state.env.awaRad, ang, now); break;

    // Both of these are true wind expressed as an angle off the centerline,
    // which is the TWS/TWA a helmsman steers to. They differ in what they were
    // calculated against - _True_boat from COG/SOG, _True_water from heading
    // and speed through water - so in a current they will not agree. We take
    // whichever the sender offers; a boat with both is unusual, and the
    // timestamp means the more recent one wins.
    case N2kWind_True_boat:
    case N2kWind_True_water:
      setF(g_state.env.twsMs, spd, now); setF(g_state.env.twaRad, ang, now); break;

    // Ground-referenced: a compass DIRECTION the wind blows from, not an angle
    // off the bow. Kept separate because the two are not interchangeable.
    case N2kWind_True_North:
    case N2kWind_Magnetic:
      setF(g_state.env.gwsMs, spd, now); setF(g_state.env.gwdRad, ang, now); break;

    default: break;                    // Error / Unavailable: write nothing
  }
}

inline void h130310(const tN2kMsg& m, uint32_t now) {      // Outside Environmental (legacy)
  unsigned char sid; double water, air, baro;
  if (!ParseN2kPGN130310(m, sid, water, air, baro)) return;
  setT(g_state.env.waterTempC, water, now);
  setT(g_state.env.airTempC, air, now);
  setF(g_state.env.baroPa, baro, now);
}

inline void h130311(const tN2kMsg& m, uint32_t now) {      // Environmental Parameters
  unsigned char sid; tN2kTempSource ts; tN2kHumiditySource hs;
  double temp, hum, baro;
  if (!ParseN2kPGN130311(m, sid, ts, temp, hs, hum, baro)) return;
  switch (ts) {
    case N2kts_SeaTemperature:     setT(g_state.env.waterTempC, temp, now); break;
    case N2kts_OutsideTemperature: setT(g_state.env.airTempC, temp, now);   break;
    case N2kts_InsideTemperature:  setT(g_state.env.cabinTempC, temp, now); break;
    default: break;
  }
  setF(g_state.env.humidityPct, hum, now);
  setF(g_state.env.baroPa, baro, now);
}

// 130312 (Temperature) and 130316 (Temperature Extended Range) carry the same
// payload shape; 130316 is the modern one and handles cryogenic/high ranges.
inline void hTemp(const tN2kMsg& m, uint32_t now, bool extended) {
  unsigned char sid, inst; tN2kTempSource ts; double actual, setpoint;
  bool ok = extended ? ParseN2kPGN130316(m, sid, inst, ts, actual, setpoint)
                     : ParseN2kPGN130312(m, sid, inst, ts, actual, setpoint);
  if (!ok) return;
  switch (ts) {
    case N2kts_SeaTemperature:     setT(g_state.env.waterTempC, actual, now); break;
    case N2kts_OutsideTemperature: setT(g_state.env.airTempC, actual, now);   break;
    case N2kts_InsideTemperature:
    case N2kts_MainCabinTemperature: setT(g_state.env.cabinTempC, actual, now); break;
    default: break;
  }
}

inline void h128259(const tN2kMsg& m, uint32_t now) {      // Speed (through water)
  unsigned char sid; double water, ground; tN2kSpeedWaterReferenceType t;
  if (!ParseN2kPGN128259(m, sid, water, ground, t)) return;
  setF(g_state.env.stwMs, water, now);
}

inline void h128275(const tN2kMsg& m, uint32_t now) {      // Distance Log
  uint16_t days; double secs; uint32_t log, trip;
  if (!ParseN2kPGN128275(m, days, secs, log, trip)) return;
  if (log  != 0xFFFFFFFF) g_state.env.logM.set((float)log, now);
  if (trip != 0xFFFFFFFF) g_state.env.tripLogM.set((float)trip, now);
}

inline void h127257(const tN2kMsg& m, uint32_t now) {      // Attitude
  unsigned char sid; double yaw, pitch, roll;
  if (!ParseN2kPGN127257(m, sid, yaw, pitch, roll)) return;
  setF(g_state.env.yawRad, yaw, now);
  setF(g_state.env.pitchRad, pitch, now);
  setF(g_state.env.rollRad, roll, now);
}

// ── engine ──────────────────────────────────────────────────────────────────
inline void h127488(const tN2kMsg& m, uint32_t now) {      // Engine Rapid
  unsigned char inst; double rpm, boost; int8_t tilt;
  if (!ParseN2kPGN127488(m, inst, rpm, boost, tilt)) return;
  if (inst >= N2K_MAX_ENGINES) return;
  EngineState& e = g_state.eng[inst];
  bool any = false;
  any |= setF(e.rpm, rpm, now);
  any |= setF(e.boostPa, boost, now);
  if (tilt != N2kInt8NA) { e.tiltTrim = tilt; e.tiltMs = now; any = true; }
  // "seen" gates whether this engine gets a column on screen, so only a message
  // carrying an actual measurement may set it. Otherwise the water-in-fuel
  // module at SA75 - which addresses instances 0 AND 1 regardless of how many
  // engines exist - would conjure a phantom starboard engine on a single.
  if (any) e.seen = true;
}

inline void h127489(const tN2kMsg& m, uint32_t now) {      // Engine Dynamic
  unsigned char inst;
  double oilP, oilT, coolT, altV, fuel, hours, coolP, fuelP;
  int8_t load, torque;
  tN2kEngineDiscreteStatus1 s1; tN2kEngineDiscreteStatus2 s2;
  if (!ParseN2kPGN127489(m, inst, oilP, oilT, coolT, altV, fuel, hours,
                         coolP, fuelP, load, torque, s1, s2)) return;
  if (inst >= N2K_MAX_ENGINES) return;
  EngineState& e = g_state.eng[inst];
  bool any = false;
  any |= setF(e.oilPressPa, oilP, now);
  any |= setT(e.oilTempC, oilT, now);
  any |= setT(e.coolantTempC, coolT, now);
  any |= setF(e.altVoltage, altV, now);
  any |= setF(e.fuelRateLph, fuel, now);
  any |= setF(e.hoursS, hours, now);       // library returns SECONDS, not hours
  any |= setF(e.coolantPressPa, coolP, now);
  any |= setF(e.fuelPressPa, fuelP, now);
  any |= setI8(e.loadPct, load, now);
  any |= setI8(e.torquePct, torque, now);
  if (any) e.seen = true;

  // Status words are stored even from a message that carried no measurements -
  // for the water-in-fuel monitor that IS its entire payload, and discarding it
  // would throw away the one thing that sender exists to tell us.
  //
  // Caveat worth knowing: two devices report status for the same instance here
  // (the engine gateway and the alarm module) and this is last-writer-wins, so
  // they can overwrite each other's bits. Nothing currently displays these, so
  // it is latent; resolving it properly needs per-source status tracking.
  e.status1  = s1.Status;
  e.status2  = s2.Status;
  e.statusMs = now;
}

inline void h127493(const tN2kMsg& m, uint32_t now) {      // Transmission
  unsigned char inst, ds1; tN2kTransmissionGear gear; double oilP, oilT;
  if (!ParseN2kPGN127493(m, inst, gear, oilP, oilT, ds1)) return;
  TransState& t = g_state.trans;
  t.seen = true;
  t.gear = (int8_t)gear; t.gearMs = now;
  setF(t.oilPressPa, oilP, now);
  setT(t.oilTempC, oilT, now);
}

inline void h127505(const tN2kMsg& m, uint32_t now) {      // Fluid Level
  unsigned char inst; tN2kFluidType type; double level, capacity;
  if (!ParseN2kPGN127505(m, inst, type, level, capacity)) return;
  int i = tankSlot(g_state.tank, m.Source, inst);
  if (i < 0) return;                        // more senders than slots: drop the extras
  TankState& t = g_state.tank[i];
  bool any = setF(t.levelPct, level, now);
  any |= setF(t.capacityL, capacity, now);
  if (any) { t.seen = true; t.fluidType = (uint8_t)type; }
}

inline void h127508(const tN2kMsg& m, uint32_t now) {      // Battery Status
  unsigned char inst, sid; double v, a, tempK;
  if (!ParseN2kPGN127508(m, inst, v, a, tempK, sid)) return;
  int i = battSlot(g_state.batt, m.Source, inst);
  if (i < 0) return;
  BatteryState& b = g_state.batt[i];
  bool any = false;
  any |= setF(b.volts, v, now);
  any |= setF(b.amps, a, now);
  any |= setT(b.tempC, tempK, now);
  if (any) b.seen = true;
}

inline void h127506(const tN2kMsg& m, uint32_t now) {      // DC Detailed Status
  unsigned char sid, inst, soc, soh; tN2kDCType type;
  double timeRemaining, ripple, capacity;
  if (!ParseN2kPGN127506(m, sid, inst, type, soc, soh, timeRemaining, ripple, capacity)) return;
  int i = battSlot(g_state.batt, m.Source, inst);
  if (i < 0) return;
  BatteryState& b = g_state.batt[i];
  bool any = false;
  // SOC/SOH are percentages in a byte; 0xFF is the not-available sentinel.
  if (soc != N2kUInt8NA) { b.socPct.set((float)soc, now); any = true; }
  if (soh != N2kUInt8NA) { b.sohPct.set((float)soh, now); any = true; }
  any |= setF(b.timeRemainS, timeRemaining, now);
  any |= setF(b.rippleV, ripple, now);
  any |= setF(b.capacityC, capacity, now);   // coulombs; see BatteryState
  if (any) { b.seen = true; b.dcType = (uint8_t)type; }
}

// ── navigation ──────────────────────────────────────────────────────────────
inline void h129025(const tN2kMsg& m, uint32_t now) {      // Position Rapid
  double lat, lon;
  if (!ParseN2kPGN129025(m, lat, lon)) return;
  if (N2kIsNA(lat) || N2kIsNA(lon)) return;
  g_state.nav.lat.set(lat, now);
  g_state.nav.lon.set(lon, now);
}

inline void h129026(const tN2kMsg& m, uint32_t now) {      // COG / SOG Rapid
  unsigned char sid; tN2kHeadingReference ref; double cog, sog;
  if (!ParseN2kPGN129026(m, sid, ref, cog, sog)) return;
  setF(g_state.nav.cogRad, cog, now);
  setF(g_state.nav.sogMs, sog, now);
  g_state.nav.cogIsTrue = (ref == N2khr_true);
}

inline void h129029(const tN2kMsg& m, uint32_t now) {      // GNSS Position Data
  unsigned char sid, nSats, nRef; uint16_t days, refId;
  double secs, lat, lon, alt, hdop, pdop, geoid, ageCorr;
  tN2kGNSStype type, refType; tN2kGNSSmethod method;
  if (!ParseN2kPGN129029(m, sid, days, secs, lat, lon, alt, type, method,
                         nSats, hdop, pdop, geoid, nRef, refType, refId, ageCorr)) return;
  NavState& n = g_state.nav;
  // 129029 is the slow (1 Hz) position source and 129025 is the fast (10 Hz)
  // one. Take position from both - whichever arrives most recently wins on
  // timestamp - but take fix QUALITY only from here, since 129025 carries none.
  if (!N2kIsNA(lat) && !N2kIsNA(lon)) { n.lat.set(lat, now); n.lon.set(lon, now); }
  setF(n.altitudeM, alt, now);
  setF(n.hdop, hdop, now);
  setF(n.pdop, pdop, now);
  n.satellites = (nSats == N2kUInt8NA) ? 0 : nSats;
  n.gnssMethod = (uint8_t)method;
  n.gnssMs     = now;
  n.daysSince1970 = days;
  n.secondsSinceMidnight = nzD(secs);
}

inline void h127250(const tN2kMsg& m, uint32_t now) {      // Vessel Heading
  unsigned char sid; double heading, dev, var; tN2kHeadingReference ref;
  if (!ParseN2kPGN127250(m, sid, heading, dev, var, ref)) return;
  NavState& n = g_state.nav;
  setF(n.headingRad, heading, now);
  n.headingIsTrue = (ref == N2khr_true);
  // Variation and deviation are usually NA on a plain fluxgate, so the guarded
  // setters matter here too: navTrueHeading() must be able to tell "no
  // variation" from "stale variation".
  setF(n.variationRad, var, now);
  setF(n.deviationRad, dev, now);
}

inline void h129283(const tN2kMsg& m, uint32_t now) {      // Cross Track Error
  unsigned char sid; tN2kXTEMode mode; bool terminated; double xte;
  if (!ParseN2kPGN129283(m, sid, mode, terminated, xte)) return;
  setF(g_state.nav.xteM, xte, now);
}

inline void h129284(const tN2kMsg& m, uint32_t now) {      // Navigation Data
  unsigned char sid; double dtw, etaTime, bearingOrigin, btw, destLat, destLon, wcv;
  int16_t etaDate; uint32_t originWp, destWp;
  tN2kHeadingReference bearingRef; tN2kDistanceCalculationType calcType;
  bool perpCrossed, arrivalEntered;
  if (!ParseN2kPGN129284(m, sid, dtw, bearingRef, perpCrossed, arrivalEntered, calcType,
                         etaTime, etaDate, bearingOrigin, btw, originWp, destWp,
                         destLat, destLon, wcv)) return;
  NavState& n = g_state.nav;
  setF(n.dtwM, dtw, now);
  setF(n.btwRad, btw, now);
  setF(n.wcvMs, wcv, now);
  setD(n.wpLat, destLat, now);
  setD(n.wpLon, destLon, now);
  n.wpNumber = destWp;
  n.arrivalCircleEntered = arrivalEntered;
  n.perpendicularCrossed = perpCrossed;
}

// ── AIS ─────────────────────────────────────────────────────────────────────
inline void h129038(const tN2kMsg& m, uint32_t now) {      // Class A Position Report
  uint8_t msgId, secs, sid; tN2kAISRepeat repeat; uint32_t mmsi;
  double lat, lon, cog, sog, heading, rot;
  bool accuracy, raim; tN2kAISNavStatus nav; tN2kAISTransceiverInformation tx;
  if (!ParseN2kPGN129038(m, msgId, repeat, mmsi, lat, lon, accuracy, raim, secs,
                         cog, sog, heading, rot, nav, tx, sid)) return;
  if (N2kIsNA(lat) || N2kIsNA(lon)) return;   // a target with no position is not a target
  AisTarget* t = aisSlot(g_ais, mmsi, now);
  t->classB = false;
  t->lat = lat; t->lon = lon;
  t->cogRad = nz(cog); t->sogMs = nz(sog); t->headingRad = nz(heading);
  t->navStatus = (uint8_t)nav;
  t->posMs = now;
}

inline void h129039(const tN2kMsg& m, uint32_t now) {      // Class B Position Report
  uint8_t msgId, secs, sid; tN2kAISRepeat repeat; uint32_t mmsi;
  double lat, lon, cog, sog, heading;
  bool accuracy, raim, display, dsc, band, msg22, state;
  tN2kAISTransceiverInformation tx; tN2kAISUnit unit; tN2kAISMode mode;
  if (!ParseN2kPGN129039(m, msgId, repeat, mmsi, lat, lon, accuracy, raim, secs,
                         cog, sog, tx, heading, unit, display, dsc, band, msg22,
                         mode, state, sid)) return;
  if (N2kIsNA(lat) || N2kIsNA(lon)) return;
  AisTarget* t = aisSlot(g_ais, mmsi, now);
  t->classB = true;
  t->lat = lat; t->lon = lon;
  t->cogRad = nz(cog); t->sogMs = nz(sog); t->headingRad = nz(heading);
  t->posMs = now;
}

inline void h129794(const tN2kMsg& m, uint32_t now) {      // Class A Static & Voyage
  uint8_t msgId, vesselType, sid; tN2kAISRepeat repeat;
  uint32_t mmsi, imo; uint16_t etaDate;
  double length, beam, refStbd, refBow, etaTime, draught;
  char callsign[8], name[21], destination[21];
  tN2kAISVersion ver; tN2kGNSStype gnss; tN2kAISDTE dte;
  tN2kAISTransceiverInformation tx;
  if (!ParseN2kPGN129794(m, msgId, repeat, mmsi, imo, callsign, sizeof(callsign),
                         name, sizeof(name), vesselType, length, beam, refStbd, refBow,
                         etaDate, etaTime, draught, destination, sizeof(destination),
                         ver, gnss, dte, tx, sid)) return;
  AisTarget* t = aisSlot(g_ais, mmsi, now);
  strncpy(t->name, name, sizeof(t->name) - 1);         t->name[sizeof(t->name) - 1] = 0;
  strncpy(t->callsign, callsign, sizeof(t->callsign) - 1);
  t->callsign[sizeof(t->callsign) - 1] = 0;
  t->lengthM = nz(length); t->beamM = nz(beam);
  t->vesselType = vesselType;
  t->staticMs = now;
  // Deliberately NOT touching posMs: a static report proves the vessel exists,
  // not where it is. Refreshing posMs here would keep a target that stopped
  // transmitting position alive on the chart at a frozen, wrong location.
}

inline void h129809(const tN2kMsg& m, uint32_t now) {      // Class B Static Part A (name)
  uint8_t msgId, sid; tN2kAISRepeat repeat; uint32_t mmsi;
  char name[21]; tN2kAISTransceiverInformation tx;
  if (!ParseN2kPGN129809(m, msgId, repeat, mmsi, name, sizeof(name), tx, sid)) return;
  AisTarget* t = aisSlot(g_ais, mmsi, now);
  strncpy(t->name, name, sizeof(t->name) - 1); t->name[sizeof(t->name) - 1] = 0;
  t->classB = true;
  t->staticMs = now;
}

inline void h129810(const tN2kMsg& m, uint32_t now) {      // Class B Static Part B
  uint8_t msgId, vesselType, sid; tN2kAISRepeat repeat;
  uint32_t mmsi, mothership;
  double length, beam, refStbd, refBow;
  char vendor[8], callsign[8];
  tN2kAISTransceiverInformation tx;
  if (!ParseN2kPGN129810(m, msgId, repeat, mmsi, vesselType, vendor, sizeof(vendor),
                         callsign, sizeof(callsign), length, beam, refStbd, refBow,
                         mothership, tx, sid)) return;
  AisTarget* t = aisSlot(g_ais, mmsi, now);
  strncpy(t->callsign, callsign, sizeof(t->callsign) - 1);
  t->callsign[sizeof(t->callsign) - 1] = 0;
  t->lengthM = nz(length); t->beamM = nz(beam);
  t->vesselType = vesselType;
  t->classB = true;
  t->staticMs = now;
}

// ── dispatch ────────────────────────────────────────────────────────────────
// Called from the NMEA2000 message handler on the N2K task. Takes the state
// lock once per message rather than once per field: the UI only needs a
// self-consistent snapshot, and per-field locking would cost far more than the
// ~50 us this holds.
inline void n2kHandleMsg(const tN2kMsg& msg) {
  uint32_t now = millis();

  if (g_stateLock) xSemaphoreTake(g_stateLock, portMAX_DELAY);
  g_state.rxMsgs++;
  g_state.lastRxMs = now;

  switch (msg.PGN) {
    // environment
    case 128267UL: h128267(msg, now); break;
    case 128259UL: h128259(msg, now); break;
    case 128275UL: h128275(msg, now); break;
    case 130306UL: h130306(msg, now); break;
    case 130310UL: h130310(msg, now); break;
    case 130311UL: h130311(msg, now); break;
    case 130312UL: hTemp(msg, now, false); break;
    case 130316UL: hTemp(msg, now, true);  break;
    case 127257UL: h127257(msg, now); break;
    // engine
    case 127488UL: h127488(msg, now); break;
    case 127489UL: h127489(msg, now); break;
    case 127493UL: h127493(msg, now); break;
    case 127505UL: h127505(msg, now); break;
    case 127506UL: h127506(msg, now); break;
    case 127508UL: h127508(msg, now); break;
    // navigation
    case 129025UL: h129025(msg, now); break;
    case 129026UL: h129026(msg, now); break;
    case 129029UL: h129029(msg, now); break;
    case 127250UL: h127250(msg, now); break;
    case 129283UL: h129283(msg, now); break;
    case 129284UL: h129284(msg, now); break;
    // AIS
    case 129038UL: h129038(msg, now); break;
    case 129039UL: h129039(msg, now); break;
    // 129040 (Class B Extended Position Report) is deliberately absent: NMEA2000
    // v4.24.1 has no ParseN2kPGN129040, and its field layout differs from
    // 129039, so feeding it to that parser would decode plausible-looking
    // garbage positions. Class B targets still report position via 129039 and
    // their names via 129809, so nothing is actually lost.
    case 129794UL: h129794(msg, now); break;
    case 129809UL: h129809(msg, now); break;
    case 129810UL: h129810(msg, now); break;
    default: break;                            // everything else is somebody else's business
  }

  if (g_stateLock) xSemaphoreGive(g_stateLock);
}

// The PGNs we want the library to hand us. Declaring them via
// ExtendReceiveMessages() puts them in our PGN list, which is what a
// chartplotter reads back when it asks the display what it consumes.
inline const unsigned long N2K_RECEIVE_PGNS[] PROGMEM = {
  127250UL, 127257UL, 127488UL, 127489UL, 127493UL, 127505UL, 127506UL, 127508UL,
  128259UL, 128267UL, 128275UL,
  129025UL, 129026UL, 129029UL, 129038UL, 129039UL,
  129283UL, 129284UL, 129794UL, 129809UL, 129810UL,
  130306UL, 130310UL, 130311UL, 130312UL, 130316UL,
  0
};
