/* ============================================================================
 * RtcShim.h  -  the clock API the ported gateway modules expect
 *
 * CANLogger-Playback has its own Rtc.h (PCF85063 on that module's I2C pins).
 * This display already owns a clock stack (RtcClock.h); the ported modules
 * only ever ask three questions, answered here in their dialect.
 * ============================================================================ */
#pragma once
#include <time.h>
#include "RtcClock.h"

inline bool timeValid() { return rtcHasTime(); }

inline void timeStamp(char* out, size_t n, const char* fmt) {
  time_t tt = time(nullptr);
  struct tm lt;
  localtime_r(&tt, &lt);
  strftime(out, n, fmt, &lt);
}

// Net.h calls this when the station connects.
inline void ntpBegin() { rtcSyncNtp(); }
