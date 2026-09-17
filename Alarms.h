/* ============================================================================
 * Alarms.h  -  threshold engine for depth, anchor, engine and AIS alarms
 *
 * DEBOUNCE AND HYSTERESIS ARE THE WHOLE DESIGN
 * --------------------------------------------
 * A naive "if (depth < limit) alarm" is useless on a boat and actively harmful:
 * a depth sounder loses bottom on aeration from your own wake and reports 0.9 m
 * for one broadcast; a fuel-tank sender slosh crosses a threshold twice a
 * second in a beam sea. An alarm that cries wolf gets muted, and a muted alarm
 * protects nothing. So every alarm here has:
 *
 *   - a DEBOUNCE: the condition must hold continuously for N ms before firing.
 *     Kills single-sample spikes without delaying a real event meaningfully
 *     (3 s at 6 kn is 9 m of travel; a depth alarm set with 3 s of margin is
 *     still a working alarm).
 *   - HYSTERESIS on the way out: clearing needs the value to recover past the
 *     threshold by a margin, so a reading sitting exactly on the limit doesn't
 *     chatter the banner on and off.
 *   - ACKNOWLEDGE that survives while the condition persists but re-arms once
 *     the condition clears. Acking a shallow-water alarm silences THIS
 *     grounding scare, not the next one.
 *
 * Stale data is NOT an alarm condition here (it would fire every time you key
 * the VHF next to a cheap sender), but it does suppress the alarm: a NAN
 * reading can neither raise nor clear, it just holds the current state. The
 * DATA_LOST alarm covers genuine loss of the depth sounder separately.
 *
 * Arduino-free on purpose: host-testable (test/host_test.cpp).
 * ============================================================================ */
#pragma once
#include "AisTargets.h"
#include "ChartGeo.h"
#include "DeviceNames.h"
#include "N2kState.h"
#include <math.h>
#include <stdint.h>

enum AlarmId : uint8_t {
  ALM_SHALLOW = 0,   // depth below the shallow limit
  ALM_DEEP,          // depth above the deep limit (dragging off soundings / anchor watch)
  ALM_ANCHOR,        // range from the dropped anchor exceeds the swing circle
  ALM_ENG_TEMP,      // any engine over coolant-temperature limit
  ALM_OIL_PRESS,     // any engine under oil-pressure limit (while running)
  ALM_LOW_VOLT,      // any battery under voltage limit
  ALM_AIS_CPA,       // an AIS target inside the CPA/TCPA guard
  ALM_DEPTH_LOST,    // the depth sounder has stopped transmitting
  ALM_COUNT
};

struct AlarmCfg {
  bool  enabled   = false;
  float threshold = NAN;        // SI: metres, Celsius, pascals, volts, seconds
  uint32_t debounceMs = 3000;
  float hysteresis = 0;         // SI, in the same unit as threshold
};

struct AlarmRt {
  bool     active  = false;     // condition currently latched
  bool     acked   = false;     // user has acknowledged THIS occurrence
  uint32_t sinceMs = 0;         // when the condition first became true (pending or active)
  bool     pending = false;     // condition true but debounce not yet satisfied
};

struct AlarmSet {
  AlarmCfg cfg[ALM_COUNT];
  AlarmRt  rt[ALM_COUNT];

  // anchor watch state - set when the user drops the hook on the Nav tab
  bool     anchorSet = false;
  double   anchorLat = NAN, anchorLon = NAN;

  // AIS guard, kept here so the CPA alarm and the chart's target colouring
  // always agree about what counts as dangerous
  float    aisCpaLimitM  = 926.0f;    // 0.5 nm
  float    aisTcpaLimitS = 600.0f;    // 10 min
};

// Defaults chosen for a small cruising powerboat/sailboat. All user-editable.
inline void alarmsInitDefaults(AlarmSet& a) {
  a.cfg[ALM_SHALLOW]    = { true,  2.5f,   3000,  0.5f  };   // 2.5 m ~= 8 ft
  a.cfg[ALM_DEEP]       = { false, 100.0f, 5000,  10.0f };
  a.cfg[ALM_ANCHOR]     = { false, 50.0f,  20000, 10.0f };   // 50 m swing, slow debounce
  a.cfg[ALM_ENG_TEMP]   = { true,  99.0f,  10000, 3.0f  };   // 99 C ~= 210 F
  a.cfg[ALM_OIL_PRESS]  = { true,  103000.0f, 5000, 20000.0f }; // ~15 psi
  a.cfg[ALM_LOW_VOLT]   = { true,  11.8f,  30000, 0.4f  };
  a.cfg[ALM_AIS_CPA]    = { true,  0,      5000,  0     };   // limits live in AlarmSet
  a.cfg[ALM_DEPTH_LOST] = { false, 15.0f,  0,     0     };   // threshold = seconds of silence
}

// ── the debounce/hysteresis core ────────────────────────────────────────────
// `raise` = the raw condition is true right now. `clear` = it is definitively
// false (already past the hysteresis margin). A reading that is neither - inside
// the hysteresis band, or NAN - leaves the state exactly as it was.
inline void alarmStep(AlarmSet& a, AlarmId id, bool raise, bool clear, uint32_t now) {
  AlarmRt&       rt = a.rt[id];
  const AlarmCfg& c = a.cfg[id];

  if (!c.enabled) { rt.active = rt.pending = rt.acked = false; return; }

  if (raise) {
    if (!rt.active) {
      if (!rt.pending) { rt.pending = true; rt.sinceMs = now; }
      if ((uint32_t)(now - rt.sinceMs) >= c.debounceMs) {
        rt.active  = true;
        rt.pending = false;
        rt.acked   = false;          // a fresh occurrence always demands attention
        rt.sinceMs = now;
      }
    }
  } else if (clear) {
    rt.pending = false;
    if (rt.active) { rt.active = false; rt.acked = false; }   // re-arm for next time
  } else {
    rt.pending = false;              // in the hysteresis band: stop any pending count
  }
}

// Helper for "value below threshold" alarms (depth, oil pressure, voltage).
inline void alarmStepLow(AlarmSet& a, AlarmId id, float v, uint32_t now) {
  const AlarmCfg& c = a.cfg[id];
  if (isnan(v)) { a.rt[id].pending = false; return; }         // hold state on NAN
  alarmStep(a, id, v < c.threshold, v > c.threshold + c.hysteresis, now);
}

// Helper for "value above threshold" alarms (engine temp, deep water).
inline void alarmStepHigh(AlarmSet& a, AlarmId id, float v, uint32_t now) {
  const AlarmCfg& c = a.cfg[id];
  if (isnan(v)) { a.rt[id].pending = false; return; }
  alarmStep(a, id, v > c.threshold, v < c.threshold - c.hysteresis, now);
}

// ── evaluate everything against one state snapshot ──────────────────────────
inline void alarmsEvaluate(AlarmSet& a, const N2kState& s, const AisTable& ais, uint32_t now) {
  // Depth: the corrected figure (below surface or below keel per the sender's
  // offset), because that is the number the skipper set the threshold against.
  float depth = envDepthCorrected(s.env, now);
  alarmStepLow (a, ALM_SHALLOW, depth, now);
  alarmStepHigh(a, ALM_DEEP,    depth, now);

  // Depth sounder silence. Threshold is in SECONDS here, not metres.
  {
    uint32_t age = s.env.depthM.ageMs(now);
    bool everSeen = s.env.depthM.ms != 0;
    bool lost = everSeen && age > (uint32_t)(a.cfg[ALM_DEPTH_LOST].threshold * 1000.0f);
    alarmStep(a, ALM_DEPTH_LOST, lost, everSeen && !lost, now);
  }

  // Anchor watch: straight-line range from where the hook went down.
  {
    double lat = s.nav.lat.get(now, TTL_FAST), lon = s.nav.lon.get(now, TTL_FAST);
    if (a.anchorSet && !isnan(lat) && !isnan(lon) && !isnan(a.anchorLat)) {
      float r = (float)geoDistanceM(a.anchorLat, a.anchorLon, lat, lon);
      alarmStepHigh(a, ALM_ANCHOR, r, now);
    } else {
      a.rt[ALM_ANCHOR].pending = false;      // no anchor or no fix: hold, don't clear
    }
  }

  // Engines: worst case across all instances, so a two-engine boat alarms on
  // either. Oil pressure is only meaningful while the engine is actually
  // turning - a stopped engine legitimately reads zero and must not alarm.
  {
    float worstTemp = NAN, worstOil = NAN;
    bool  anyRunning = false;
    for (int i = 0; i < N2K_MAX_ENGINES; i++) {
      const EngineState& e = s.eng[i];
      if (!e.seen) continue;
      float t = e.coolantTempC.get(now, TTL_NORMAL);
      if (!isnan(t) && (isnan(worstTemp) || t > worstTemp)) worstTemp = t;

      float rpm = e.rpm.get(now, TTL_FAST);
      if (!isnan(rpm) && rpm > 300.0f) {
        anyRunning = true;
        float p = e.oilPressPa.get(now, TTL_NORMAL);
        if (!isnan(p) && (isnan(worstOil) || p < worstOil)) worstOil = p;
      }
    }
    alarmStepHigh(a, ALM_ENG_TEMP, worstTemp, now);

    // Engine stopped is a DEFINITIVE clear, not a dropout. Feeding NAN here
    // would hold the alarm under the "NAN preserves state" rule, so shutting
    // down a genuinely sick engine would latch the warning on forever with no
    // way to clear it. A stopped engine cannot have an oil-pressure fault.
    if (!anyRunning) alarmStep(a, ALM_OIL_PRESS, false, true, now);
    else             alarmStepLow(a, ALM_OIL_PRESS, worstOil, now);
  }

  // Batteries: lowest reporting instance.
  {
    float lowest = NAN;
    for (int i = 0; i < N2K_MAX_BATTERIES; i++) {
      if (!s.batt[i].seen) continue;
      // A hidden device takes no part in alarms. The reason hiding exists is
      // that not every DC source on a bus is a battery you care about: a
      // charger output or a stray instance sitting at 11.5 V would otherwise
      // hold the low-voltage alarm on permanently, and an alarm that is always
      // on is an alarm nobody reads.
      if (devHidden(DEV_BATTERY, s.batt[i].source, s.batt[i].instance)) continue;
      float v = s.batt[i].volts.get(now, TTL_SLOW);
      if (!isnan(v) && (isnan(lowest) || v < lowest)) lowest = v;
    }
    alarmStepLow(a, ALM_LOW_VOLT, lowest, now);
  }

  // AIS guard: binary, so raise and clear are exact complements.
  {
    bool danger = aisWorst(ais, a.aisCpaLimitM, a.aisTcpaLimitS) != nullptr;
    alarmStep(a, ALM_AIS_CPA, danger, !danger, now);
  }
}

// ── queries for the UI ──────────────────────────────────────────────────────
inline bool alarmsAnyActive(const AlarmSet& a) {
  for (int i = 0; i < ALM_COUNT; i++) if (a.rt[i].active) return true;
  return false;
}
inline bool alarmsAnyUnacked(const AlarmSet& a) {
  for (int i = 0; i < ALM_COUNT; i++) if (a.rt[i].active && !a.rt[i].acked) return true;
  return false;
}
inline void alarmsAckAll(AlarmSet& a) {
  for (int i = 0; i < ALM_COUNT; i++) if (a.rt[i].active) a.rt[i].acked = true;
}

// The alarm to show in the banner: highest priority active one. Order is by
// how fast it can end the trip - you can be aground in seconds, cooked in
// minutes, and flat-batteried in hours.
inline int alarmsTop(const AlarmSet& a) {
  static const AlarmId order[] = { ALM_SHALLOW, ALM_AIS_CPA, ALM_ANCHOR, ALM_OIL_PRESS,
                                   ALM_ENG_TEMP, ALM_DEPTH_LOST, ALM_DEEP, ALM_LOW_VOLT };
  for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++)
    if (a.rt[order[i]].active) return (int)order[i];
  return -1;
}

inline const char* alarmName(int id) {
  switch (id) {
    case ALM_SHALLOW:    return "SHALLOW WATER";
    case ALM_DEEP:       return "DEEP WATER";
    case ALM_ANCHOR:     return "ANCHOR DRAG";
    case ALM_ENG_TEMP:   return "ENGINE OVERHEAT";
    case ALM_OIL_PRESS:  return "LOW OIL PRESSURE";
    case ALM_LOW_VOLT:   return "LOW BATTERY";
    case ALM_AIS_CPA:    return "AIS COLLISION RISK";
    case ALM_DEPTH_LOST: return "DEPTH SIGNAL LOST";
    default:             return "ALARM";
  }
}
