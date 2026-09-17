/* ============================================================================
 * EnvTab.h  -  Environment tab: depth, wind, water, weather
 *
 * Layout priority is by consequence, not by broadcast rate. DEPTH gets the
 * biggest number on the tab and the top-left corner because it is the only
 * value here that can end the day, and because the eye lands top-left first.
 * Wind gets the second-biggest treatment: on a sailboat it is the working
 * instrument, and apparent vs true is shown as two distinct cards rather than
 * one switchable one, since knowing which you are looking at matters more than
 * saving a card.
 *
 * Sea/air temperature, barometer and humidity are slow-moving context and sit
 * in the smaller bottom row.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "Header.h"
#include "N2kState.h"
#include "Units.h"

// row 0 (large): depth, apparent wind, true wind
// row 1 (large): speed through water, wind direction (ground), log
// row 2 (small): water temp, air temp, barometer, humidity, heel, trim
inline ValCard ev_depth, ev_aws, ev_tws;
inline ValCard ev_stw, ev_gwd, ev_log;
inline ValCard ev_wtemp, ev_atemp, ev_baro, ev_hum, ev_heel, ev_trim;

inline void envTabBuild(lv_obj_t* page) {
  lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(page, 0, 0);

  // Two large rows over one small row. The large rows carry the numbers you
  // read at a glance underway; the small row is reference data.
  const int gap = 6, side = 6;
  const int contentH = hdrContentH();
  const int bigH   = (int)((contentH - 3 * gap) * 0.34f);
  const int smallH = contentH - 2 * bigH - 3 * gap - 4;
  const int bigW   = (hdrW() - 2 * side - 2 * gap) / 3;
  const int smallW = (hdrW() - 2 * side - 5 * gap) / 6;

  int y = 2;
  ev_depth = hdrCard(page, "Depth",           side + 0 * (bigW + gap), y, bigW, bigH, &lv_font_montserrat_48);
  ev_aws   = hdrCard(page, "Apparent Wind",   side + 1 * (bigW + gap), y, bigW, bigH, &lv_font_montserrat_38);
  ev_tws   = hdrCard(page, "True Wind",       side + 2 * (bigW + gap), y, bigW, bigH, &lv_font_montserrat_38);

  y += bigH + gap;
  ev_stw   = hdrCard(page, "Speed Thru Water", side + 0 * (bigW + gap), y, bigW, bigH, &lv_font_montserrat_38);
  ev_gwd   = hdrCard(page, "Wind Direction",   side + 1 * (bigW + gap), y, bigW, bigH, &lv_font_montserrat_38);
  ev_log   = hdrCard(page, "Trip Log",         side + 2 * (bigW + gap), y, bigW, bigH, &lv_font_montserrat_38);

  y += bigH + gap;
  ev_wtemp = hdrCard(page, "Sea Temp",  side + 0 * (smallW + gap), y, smallW, smallH, &lv_font_montserrat_24);
  ev_atemp = hdrCard(page, "Air Temp",  side + 1 * (smallW + gap), y, smallW, smallH, &lv_font_montserrat_24);
  ev_baro  = hdrCard(page, "Barometer", side + 2 * (smallW + gap), y, smallW, smallH, &lv_font_montserrat_24);
  ev_hum   = hdrCard(page, "Humidity",  side + 3 * (smallW + gap), y, smallW, smallH, &lv_font_montserrat_24);
  ev_heel  = hdrCard(page, "Heel",      side + 4 * (smallW + gap), y, smallW, smallH, &lv_font_montserrat_24);
  ev_trim  = hdrCard(page, "Trim",      side + 5 * (smallW + gap), y, smallW, smallH, &lv_font_montserrat_24);
}

inline void envTabUpdate(const N2kState& s, const UnitPrefs& u, uint32_t now,
                         float shallowLimitM) {
  if (!ev_depth.val) return;
  const EnvState& e = s.env;

  // ── depth ────────────────────────────────────────────────────────────────
  // The corrected figure, and the card says which correction is in force so
  // nobody has to guess whether "8.0" is under the keel or under the boat.
  float dM = envDepthCorrected(e, now);
  hdrSetWarn(ev_depth, "%.1f", uDepth(dM, u.depth),
             !isnan(dM) && dM < shallowLimitM * 2.0f,
             !isnan(dM) && dM < shallowLimitM);
  {
    float off = e.depthOffsetM.get(now, TTL_SLOW);
    const char* ref = isnan(off) ? "below xducer"
                    : off < 0    ? "below keel"
                    : off > 0    ? "below surface" : "below xducer";
    static char db[24];
    snprintf(db, sizeof(db), "%s %s", uDepthLbl(u.depth), ref);
    hdrSetUnit(ev_depth, db);
  }

  // ── wind ─────────────────────────────────────────────────────────────────
  // Speed and angle in one card: "12.4  045P" reads as one fact. Angle is shown
  // port/starboard rather than 0-360, which is what you steer to.
  {
    float sp = e.awsMs.get(now, TTL_NORMAL), an = e.awaRad.get(now, TTL_NORMAL);
    if (isnan(sp)) { hdrSetText(ev_aws, "--"); }
    else if (isnan(an)) { hdrSet(ev_aws, "%.1f", uSpeed(sp, u.speed)); }
    else {
      float d = uDeg(uNormPi(an));
      static char b[24];
      snprintf(b, sizeof(b), "%.1f  %03.0f%c", uSpeed(sp, u.speed),
               fabsf(d), d < 0 ? 'P' : 'S');
      hdrSetText(ev_aws, b);
    }
    hdrSetUnit(ev_aws, uSpeedLbl(u.speed));
  }
  {
    float sp = e.twsMs.get(now, TTL_NORMAL), an = e.twaRad.get(now, TTL_NORMAL);
    if (isnan(sp)) { hdrSetText(ev_tws, "--"); }
    else if (isnan(an)) { hdrSet(ev_tws, "%.1f", uSpeed(sp, u.speed)); }
    else {
      float d = uDeg(uNormPi(an));
      static char b[24];
      snprintf(b, sizeof(b), "%.1f  %03.0f%c", uSpeed(sp, u.speed),
               fabsf(d), d < 0 ? 'P' : 'S');
      hdrSetText(ev_tws, b);
    }
    hdrSetUnit(ev_tws, uSpeedLbl(u.speed));
  }

  // Ground wind: a compass direction, so show the rose point with it.
  {
    float sp = e.gwsMs.get(now, TTL_NORMAL), dir = e.gwdRad.get(now, TTL_NORMAL);
    if (isnan(dir)) hdrSetText(ev_gwd, "--");
    else {
      static char b[24];
      if (isnan(sp)) snprintf(b, sizeof(b), "%03.0f %s", uDeg(uNorm2Pi(dir)), uCompassPoint(dir));
      else snprintf(b, sizeof(b), "%03.0f %s  %.0f", uDeg(uNorm2Pi(dir)),
                    uCompassPoint(dir), uSpeed(sp, u.speed));
      hdrSetText(ev_gwd, b);
    }
    hdrSetUnit(ev_gwd, isnan(sp) ? "true" : uSpeedLbl(u.speed));
  }

  // ── water & log ──────────────────────────────────────────────────────────
  hdrSet(ev_stw, "%.1f", uSpeed(e.stwMs.get(now, TTL_NORMAL), u.speed));
  hdrSetUnit(ev_stw, uSpeedLbl(u.speed));

  hdrSet(ev_log, "%.1f", uDist(e.tripLogM.get(now, TTL_SLOW), u.dist));
  hdrSetUnit(ev_log, uDistLbl(u.dist));

  // ── slow context ─────────────────────────────────────────────────────────
  hdrSet(ev_wtemp, "%.0f", uTemp(e.waterTempC.get(now, TTL_SLOW), u.temp));
  hdrSetUnit(ev_wtemp, uTempLbl(u.temp));
  hdrSet(ev_atemp, "%.0f", uTemp(e.airTempC.get(now, TTL_SLOW), u.temp));
  hdrSetUnit(ev_atemp, uTempLbl(u.temp));
  hdrSet(ev_baro, u.baro == BARO_MB ? "%.0f" : "%.2f",
         uBaro(e.baroPa.get(now, TTL_SLOW), u.baro));
  hdrSetUnit(ev_baro, uBaroLbl(u.baro));
  hdrSet(ev_hum, "%.0f", e.humidityPct.get(now, TTL_SLOW));
  hdrSetUnit(ev_hum, "%");

  // Heel and trim from the attitude PGN. Signed, with a side letter, because
  // "12P" is instantly readable and "-12" needs a convention you have to recall.
  {
    float roll = e.rollRad.get(now, TTL_NORMAL);
    if (isnan(roll)) hdrSetText(ev_heel, "--");
    else { static char b[16]; float d = uDeg(uNormPi(roll));
           snprintf(b, sizeof(b), "%.0f%c", fabsf(d), d < 0 ? 'P' : 'S');
           hdrSetText(ev_heel, b); }
    hdrSetUnit(ev_heel, "\xC2\xB0");

    float pitch = e.pitchRad.get(now, TTL_NORMAL);
    if (isnan(pitch)) hdrSetText(ev_trim, "--");
    else { static char b[16]; float d = uDeg(uNormPi(pitch));
           snprintf(b, sizeof(b), "%.0f%c", fabsf(d), d < 0 ? 'D' : 'U');
           hdrSetText(ev_trim, b); }
    hdrSetUnit(ev_trim, "\xC2\xB0");
  }
}
