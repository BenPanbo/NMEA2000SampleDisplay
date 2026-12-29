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
 *
 * A trip that ends because the RECORDER gave up (a write error, a card that
 * stopped answering) is a different thing and is not held: it starts again
 * as a new trip within seconds, backing off if it keeps failing. The two
 * cases used to share one rule, so a single card hiccup under way ended
 * recording for the rest of the passage - found on the first trip out, when
 * a recording stopped at 4 knots with both engines turning.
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
  uint32_t mineMs = 0;           // how long the recording we started has run
  uint32_t waitMs = 0;           // pause before trying again after a failure
  uint8_t  fails = 0;            // consecutive failures, for the back-off
  uint32_t restarts = 0;         // trips restarted after the recorder gave up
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

  // Our recording ended without us ending it.
  if (a.mine && !g_rec.active) {
    a.mine = false;
    if (g_rec.userStop) { a.held = true; a.stillMs = 0; }      // Stop was pressed: off until the boat has stopped
    else {                                                     // the recorder gave up: go again, soon
      if (a.mineMs >= 300000UL) a.fails = 0;                   // it had been running fine for a while
      if (a.fails < 8) a.fails++;
      a.waitMs = 5000UL << (a.fails - 1);                      // 5 s, 10 s, ... capped below
      if (a.waitMs > 300000UL) a.waitMs = 300000UL;
      a.restarts++;
    }
  }

  if (!g_settings.autoRec) {
    if (a.mine) { a.mine = false; recStop("automatic recording switched off"); }
    a.held = false;
    a.state = "off";
    return;
  }
  if (a.mine) {
    a.mineMs += 1000;
    if (a.mineMs >= 300000UL) a.fails = 0;
    a.state = still ? "stopping" : "recording";
    if (still) {
      if (a.stillMs >= stopMs) { a.mine = false; a.fails = 0; recStop("boat stopped"); a.state = "waiting"; }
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
  if (!under) { a.state = "waiting"; a.waitMs = 0; return; }
  if (a.waitMs) {                                    // after a failure: a short pause, not the full start delay
    a.state = "retrying";
    a.countdownS = (a.waitMs + 999) / 1000;
    a.waitMs = a.waitMs > 1000 ? a.waitMs - 1000 : 0;
    return;
  }
  if (a.underMs < g_settings.autoStartS * 1000UL && !a.fails) {
    a.state = "starting";
    a.countdownS = (g_settings.autoStartS * 1000UL - a.underMs) / 1000;
    return;
  }
  if (recStart(TRIP_PREFIX)) { a.mine = true; a.mineMs = 0; a.stillMs = 0; a.state = "recording"; }
  else {                                             // could not even open a file: back off, do not hammer the card
    if (a.fails < 8) a.fails++;
    a.waitMs = 5000UL << (a.fails - 1);
    if (a.waitMs > 300000UL) a.waitMs = 300000UL;
    a.state = "blocked";
  }
}
