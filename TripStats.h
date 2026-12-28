/* ============================================================================
 * TripStats.h  -  what counts as a trip, and how far/long/how much fuel
 *
 * WHAT A "TRIP" IS
 * ----------------
 * There is no PGN for "the skipper has departed", so a trip has to be inferred.
 * The rule here: a trip begins when the boat is genuinely under way - SOG above
 * a walking pace, or an engine actually turning - held for long enough that a
 * surge alongside the dock does not open a file. It ends only after a long
 * stationary GRACE PERIOD, not the moment you slow down.
 *
 * That grace period is the whole design. Without it a lunch stop, a lock, a
 * fuel dock or waiting for a bridge each end the trip and start another, and
 * you come home to fourteen track files for one day's run. Ten minutes of
 * genuinely stopped is a real end-of-passage; two minutes is a bridge.
 *
 * DAY STATS vs TRIP STATS
 * -----------------------
 * Deliberately different accumulators, because they answer different questions:
 *
 *   TRIP  accrues only between trip start and trip end. "This passage."
 *   DAY   accrues from local midnight regardless of trip state, so fuel burned
 *         idling at anchor still counts. "What did today cost?"
 *
 * Both integrate rather than differencing position: distance is SOG x dt, not
 * the length of the GNSS breadcrumb. A stationary boat's fix wanders several
 * metres a minute, and summing those jitters would have you steaming twenty
 * miles overnight on a mooring. SOG is already filtered by the receiver and
 * reads a true zero when stopped.
 *
 * Fuel is likewise rate x dt. Neither figure is a substitute for a calibrated
 * flow meter - both inherit whatever error the sender has - but they are
 * consistent, and consistent is what makes them useful for comparison.
 *
 * Arduino-free on purpose: host-testable (test/host_test.cpp).
 * ============================================================================ */
#pragma once
#include <math.h>
#include <stdint.h>

enum TripState : uint8_t { TRIP_IDLE = 0, TRIP_UNDERWAY, TRIP_PAUSED };
enum TripEvent : uint8_t { TE_NONE = 0, TE_STARTED, TE_ENDED };

struct TripCfg {
  float    startSogMs   = 0.26f;    // 0.5 kn - above GNSS noise, below steerage
  float    stopSogMs    = 0.15f;    // 0.3 kn - hysteresis against the start test
  float    startRpm     = 500.0f;   // an engine above idle-crank
  float    stopRpm      = 300.0f;
  uint32_t startHoldMs  = 20000;    // sustained before a trip opens
  uint32_t pauseGraceMs = 600000;   // 10 min stopped before a trip closes
  float    minSogForDistMs = 0.10f; // below this, contribute no distance at all
};

// Everything accumulated since local midnight. dateKey is YYYYMMDD in LOCAL
// time; 0 means "clock not set yet", which suppresses rollover entirely rather
// than rolling over at an arbitrary moment.
struct DayStats {
  uint32_t dateKey     = 0;
  double   distanceM   = 0;
  double   fuelL       = 0;
  // DOUBLE, like the other two accumulators, and for the same reason. As a
  // uint32 incremented by (uint32_t)(dtS + 0.5), a 250 ms UI tick added
  // (uint32_t)0.75 = ZERO every single tick - the underway clock sat frozen at
  // 0:00 forever while distance and fuel, already doubles, quietly worked.
  double   underwaySec = 0;
};

struct TripStats {
  TripState state         = TRIP_IDLE;
  uint32_t  stateSinceMs  = 0;      // when the current state was entered
  uint32_t  movingSinceMs = 0;      // when continuous motion began (0 = not moving)
  uint32_t  lastTickMs    = 0;      // 0 = no previous sample
  uint32_t  startedEpoch  = 0;      // wall clock at trip start, 0 if unknown
  double    distanceM     = 0;
  double    fuelL         = 0;
  double    underwaySec   = 0;      // double: see the note on DayStats
  uint32_t  pointCount    = 0;      // track points written, for the file header
};

// A single dt is capped at this. Without it, a display that was asleep or
// blocked for a minute would credit the whole gap at the last known speed.
static const uint32_t TRIP_MAX_DT_MS = 5000;

// ── the update ──────────────────────────────────────────────────────────────
// Call once per UI tick. sogMs / rpm / fuelLph may each be NAN - a missing
// sender must never fabricate motion or fuel burn. `epoch` is the wall clock
// (0 if unset) and `dateKey` is YYYYMMDD local (0 if unset).
//
// Returns TE_STARTED / TE_ENDED exactly once at each transition, so the caller
// can open and close the track file.
inline TripEvent tripUpdate(TripStats& t, DayStats& d, const TripCfg& c,
                            float sogMs, float rpm, float fuelLph,
                            uint32_t nowMs, uint32_t epoch, uint32_t dateKey) {
  TripEvent ev = TE_NONE;

  // ── day rollover ─────────────────────────────────────────────────────────
  // Only once the clock is actually set. A boat that boots with no RTC and
  // acquires time from GNSS ten minutes later must not have those ten minutes
  // erased - so the first real dateKey adopts rather than resets.
  if (dateKey != 0) {
    if (d.dateKey == 0)            d.dateKey = dateKey;         // adopt, keep totals
    else if (d.dateKey != dateKey) { d = DayStats(); d.dateKey = dateKey; }
  }

  // ── dt ───────────────────────────────────────────────────────────────────
  uint32_t dtMs = 0;
  if (t.lastTickMs != 0) {
    dtMs = (uint32_t)(nowMs - t.lastTickMs);
    if (dtMs > TRIP_MAX_DT_MS) dtMs = TRIP_MAX_DT_MS;
  }
  t.lastTickMs = nowMs ? nowMs : 1;
  const double dtS = dtMs / 1000.0;

  const bool sogOk  = !isnan(sogMs);
  const bool rpmOk  = !isnan(rpm);
  const bool fuelOk = !isnan(fuelLph);

  // ── motion tests ─────────────────────────────────────────────────────────
  // Either signal can start a trip: a sailing boat under way has no rpm, and a
  // boat manoeuvring in a marina may show almost no SOG with engines running.
  const bool moving  = (sogOk && sogMs > c.startSogMs) || (rpmOk && rpm > c.startRpm);
  const bool stopped = (!sogOk || sogMs < c.stopSogMs) && (!rpmOk || rpm < c.stopRpm);

  // ── day accumulators: always on ──────────────────────────────────────────
  // Independent of trip state, because "what did today cost" includes the
  // generator hours at anchor and the idling at the fuel dock.
  if (dtS > 0) {
    if (sogOk && sogMs > c.minSogForDistMs) d.distanceM += sogMs * dtS;
    if (fuelOk && fuelLph > 0)              d.fuelL     += fuelLph * dtS / 3600.0;
    if (moving)                             d.underwaySec += dtS;
  }

  // ── trip state machine ───────────────────────────────────────────────────
  switch (t.state) {
    case TRIP_IDLE:
      if (moving) {
        if (t.movingSinceMs == 0) t.movingSinceMs = nowMs ? nowMs : 1;
        if ((uint32_t)(nowMs - t.movingSinceMs) >= c.startHoldMs) {
          // Fresh trip: zero the accumulators, keep the day's.
          t.distanceM = 0; t.fuelL = 0; t.underwaySec = 0; t.pointCount = 0;
          t.startedEpoch = epoch;
          t.state = TRIP_UNDERWAY;
          t.stateSinceMs = nowMs;
          t.movingSinceMs = 0;
          ev = TE_STARTED;
        }
      } else {
        t.movingSinceMs = 0;      // motion must be CONTINUOUS to count
      }
      break;

    case TRIP_UNDERWAY:
      if (stopped) { t.state = TRIP_PAUSED; t.stateSinceMs = nowMs; }
      break;

    case TRIP_PAUSED:
      if (moving) {
        t.state = TRIP_UNDERWAY;  // bridge, lock, lunch - same trip
        t.stateSinceMs = nowMs;
      } else if ((uint32_t)(nowMs - t.stateSinceMs) >= c.pauseGraceMs) {
        t.state = TRIP_IDLE;
        t.stateSinceMs = nowMs;
        ev = TE_ENDED;
      }
      break;
  }

  // ── trip accumulators: on while the trip is open, paused included ────────
  // A paused trip still burns fuel if the engine is idling, and that fuel
  // belongs to this passage.
  if (t.state != TRIP_IDLE && dtS > 0) {
    if (sogOk && sogMs > c.minSogForDistMs) t.distanceM += sogMs * dtS;
    if (fuelOk && fuelLph > 0)              t.fuelL     += fuelLph * dtS / 3600.0;
    if (moving)                             t.underwaySec += dtS;
  }
  return ev;
}

// ── resettable fuel/distance accumulators ───────────────────────────────────
// One of these per trip computer. Same integration rules as the trip and day
// accumulators above - SOG x dt and rate x dt - so all three computers on the
// Efficiency tab agree with the chart's day stats by construction.
struct FuelTrip {
  double   distanceM   = 0;
  double   fuelL       = 0;
  double   underwaySec = 0;     // double: see the note on DayStats
  uint32_t startEpoch  = 0;     // wall clock at last reset; 0 = unknown
};

inline void fuelTripReset(FuelTrip& t, uint32_t epoch) {
  t = FuelTrip();
  t.startEpoch = epoch;
}

inline void fuelTripTick(FuelTrip& t, float sogMs, float fuelLph, bool moving,
                         double dtS, float minSogMs) {
  if (dtS <= 0) return;
  if (!isnan(sogMs) && sogMs > minSogMs) t.distanceM += sogMs * dtS;
  if (!isnan(fuelLph) && fuelLph > 0)    t.fuelL     += fuelLph * dtS / 3600.0;
  if (moving)                            t.underwaySec += dtS;
}

// Average economy in metres per litre, or NAN when there is not yet enough
// fuel burned to divide by. The floor is 0.2 L, not epsilon: right after a
// reset, thirty seconds of idling gives distance/fuel a denominator so small
// the "economy" swings across the whole scale, and a number that unstable
// teaches you nothing. 0.2 L is a few minutes of running - by then the ratio
// has settled to something worth reading.
inline float fuelTripEconMpl(double distanceM, double fuelL) {
  if (fuelL < 0.2) return NAN;
  return (float)(distanceM / fuelL);
}
inline float fuelTripEconMpl(const FuelTrip& t) {
  return fuelTripEconMpl(t.distanceM, t.fuelL);
}

// ── "the engines were turned on" ─────────────────────────────────────────────
// A rising edge from genuinely OFF to running, which is what resets the Trip
// computer. The asymmetry is deliberate: turning ON is believed instantly, but
// turning OFF must be sustained. rpm goes NAN for a moment whenever fast-packet
// reassembly drops a frame - the engine-pulsing episode proved it happens in
// normal running - and treating a dropout as a stop would reset the trip
// computer mid-passage the moment the data came back.
struct EngineOnEdge {
  bool     running    = false;
  uint32_t offSinceMs = 0;      // when rpm was last seen above offRpm; 0 = n/a
};

inline bool engineOnEdge(EngineOnEdge& e, float rpm, uint32_t nowMs,
                         float onRpm = 500.0f, float offRpm = 200.0f,
                         uint32_t offHoldMs = 30000) {
  if (e.running) {
    const bool off = isnan(rpm) || rpm < offRpm;
    if (!off)                     e.offSinceMs = 0;
    else if (e.offSinceMs == 0)   e.offSinceMs = nowMs ? nowMs : 1;
    else if ((uint32_t)(nowMs - e.offSinceMs) >= offHoldMs) {
      e.running = false;
      e.offSinceMs = 0;
    }
    return false;
  }
  if (!isnan(rpm) && rpm > onRpm) {
    // This also fires once at boot if the engines are already running: the
    // display power-cycling mid-cruise starts a fresh trip, which is what an
    // unpersisted "since engines on" computer would do anyway.
    e.running = true;
    return true;
  }
  return false;
}

// The wall-clock second the current recording part should close at: the next
// top of the hour. Pure so the host tests can pin the boundary arithmetic -
// an off-by-one here silently merges two hours into one upload.
inline uint32_t nextHourEpoch(uint32_t epoch) {
  return epoch - (epoch % 3600u) + 3600u;
}

// Build YYYYMMDD from a broken-down local date. Kept here so the host tests can
// exercise rollover without pulling in <time.h> behaviour.
inline uint32_t tripDateKey(int year, int month, int day) {
  return (uint32_t)year * 10000u + (uint32_t)month * 100u + (uint32_t)day;
}

inline const char* tripStateName(TripState s) {
  switch (s) {
    case TRIP_UNDERWAY: return "under way";
    case TRIP_PAUSED:   return "stopped";
    default:            return "idle";
  }
}
