/* ============================================================================
 * AutoLog.h  -  record automatically while the boat is underway
 *
 * Ported from CANLogger-Playback, with one structural change: that box had
 * its own bus decoder (BusModel.h) to learn SOG and RPM from; this display
 * already decodes the whole bus into N2kState, so the caller hands the two
 * numbers in. Trips are written to the microSD in parts that close at the top
 * of each hour (Recorder.h) and upload as they close (Cloud.h).
 *
 * The stop rule, by the skipper's instruction: once the boat has been quiet
 * for three minutes (below half the start speed, engines off), the recording
 * closes - and closing is what hands the final part to the uploader. A lunch
 * stop therefore costs one recording boundary, not three minutes of lost
 * frames: a new trip starts the moment the boat moves again.
 *
 * Pressing Stop on a trip holds automatic recording off until the boat has
 * stopped, so it does not restart under your finger.
 * ============================================================================ */
#pragma once
#include "GwConfig.h"
#include "GwSettings.h"
#include "Recorder.h"

struct AutoState {
  const char* state = "off";     // off / waiting / starting / recording / stopping / held / blocked
  uint32_t countdownS = 0;       // until recording starts or stops
  bool     mine = false;         // the recording now running was started here
  bool     held = false;
  uint32_t underMs = 0, stillMs = 0;
};
inline AutoState g_auto;

// 1 Hz. sogMs may be NAN (no fix); engineOn is "any engine above idle-crank".
inline void autoTick(float sogMs, bool engineOn) {
  AutoState& a = g_auto;

  double sogKn   = isnan(sogMs) ? -1.0 : sogMs * 1.9438445;
  double startKn = g_settings.autoKn10 / 10.0;
  bool engine = g_settings.autoEngine && engineOn;
  bool under = sogKn >= startKn || engine;                  // enough to start
  bool still = !(sogKn >= startKn / 2 || engine);           // quiet enough to stop

  uint32_t stopMs = g_settings.autoStopMin * 60000UL;
  a.underMs = under ? a.underMs + 1000 : 0;
  a.stillMs = still ? a.stillMs + 1000 : 0;
  a.countdownS = 0;

  // Our recording ended without us ending it: Stop button, reboot, full card.
  if (a.mine && !g_rec.active) { a.mine = false; a.held = true; a.stillMs = 0; }

  if (!g_settings.autoRec) {
    if (a.mine) { a.mine = false; recStop(); }
    a.held = false;
    a.state = "off";
    return;
  }
  if (a.mine) {
    a.state = still ? "stopping" : "recording";
    if (still) {
      if (a.stillMs >= stopMs) { a.mine = false; recStop(); a.state = "waiting"; }
      else a.countdownS = (stopMs - a.stillMs) / 1000;
    }
    return;
  }
  if (a.held) {
    a.state = "held";
    if (a.stillMs >= stopMs) a.held = false;
    return;
  }
  if (g_rec.active || g_rec.stopping || !g_canOpen) {
    a.underMs = 0;
    a.state = "blocked";
    return;
  }
  if (!under) { a.state = "waiting"; return; }
  if (a.underMs < g_settings.autoStartS * 1000UL) {
    a.state = "starting";
    a.countdownS = (g_settings.autoStartS * 1000UL - a.underMs) / 1000;
    return;
  }
  if (recStart(TRIP_PREFIX)) { a.mine = true; a.stillMs = 0; a.state = "recording"; }
  else a.state = "blocked";
}
