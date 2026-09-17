/* ============================================================================
 * NavTab.h  -  Navigation tab: position, COG/SOG, heading, active route leg
 *
 * FIX QUALITY IS A FIRST-CLASS READOUT, NOT DIAGNOSTICS
 * ----------------------------------------------------
 * Most small-boat displays show latitude and longitude to three decimal
 * minutes and say nothing about whether the fix deserves that precision. A
 * GNSS receiver with two satellites and an HDOP of 20 prints exactly the same
 * number of digits as an RTK fix. So the fix method, satellite count and HDOP
 * get a permanent card here, and the position readout greys out entirely when
 * the fix goes stale - the same staleness rule as everywhere else, applied to
 * the one value people are most tempted to trust unconditionally.
 *
 * The route-leg row (XTE, DTW, BTW, VMG, TTG) only means anything when another
 * device on the bus is actively navigating to a waypoint. When nothing is
 * broadcasting 129283/129284 the row goes to dashes rather than disappearing,
 * so its absence reads as "no active route" rather than "this display is broken".
 *
 * An anchor-watch control lives here because dropping the hook is a navigation
 * action, and the alarm it arms is the one you set right at that moment.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "Alarms.h"
#include "Header.h"
#include "N2kState.h"
#include "Units.h"

inline ValCard nv_sog, nv_cog, nv_hdg, nv_stw;
inline ValCard nv_xte, nv_dtw, nv_btw, nv_vmg, nv_ttg;
inline lv_obj_t* nv_lat = nullptr;
inline lv_obj_t* nv_lon = nullptr;
inline lv_obj_t* nv_fix = nullptr;
inline lv_obj_t* nv_anchorBtn = nullptr;
inline lv_obj_t* nv_anchorLbl = nullptr;
inline lv_obj_t* nv_anchorInfo = nullptr;

// Set by the .ino: toggles the anchor watch on/off at the current position.
inline void (*navOnAnchorToggle)() = nullptr;
inline void nv_onAnchor(lv_event_t*) { if (navOnAnchorToggle) navOnAnchorToggle(); }

inline void navTabBuild(lv_obj_t* page) {
  lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(page, 0, 0);

  const int gap = 6, side = 6;
  const int contentH = hdrContentH();
  const int posH = (int)(contentH * 0.30f);
  const int bigH = (int)(contentH * 0.34f);
  const int legH = contentH - posH - bigH - 3 * gap - 4;

  // ── position panel, left; fix quality + anchor watch, right ──────────────
  const int posW = (int)(hdrW() * 0.55f);
  {
    lv_obj_t* p = lv_obj_create(page);
    lv_obj_set_size(p, posW, posH);
    lv_obj_set_pos(p, side, 2);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p, 6, 0);

    lv_obj_t* cap = lv_label_create(p);
    lv_obj_set_style_text_font(cap, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cap, lv_palette_main(LV_PALETTE_GREY), 0);
    lv_label_set_text(cap, "Position");
    lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 0, 0);

    // Stack the two lines explicitly from the top. Aligning latitude to
    // LEFT_MID and longitude to BOTTOM_LEFT looks reasonable and is not: at
    // this panel height their 41 px line boxes overlap by 6 px, so the
    // longitude's ascenders cut into the latitude's descenders.
    const int capH  = (int)lv_font_get_line_height(&lv_font_montserrat_14);
    const int lineH = (int)lv_font_get_line_height(&lv_font_montserrat_38);

    nv_lat = lv_label_create(p);
    lv_obj_set_style_text_font(nv_lat, &lv_font_montserrat_38, 0);
    lv_label_set_long_mode(nv_lat, LV_LABEL_LONG_CLIP);
    lv_label_set_text(nv_lat, "--");
    lv_obj_align(nv_lat, LV_ALIGN_TOP_LEFT, 0, capH + 2);

    nv_lon = lv_label_create(p);
    lv_obj_set_style_text_font(nv_lon, &lv_font_montserrat_38, 0);
    lv_label_set_long_mode(nv_lon, LV_LABEL_LONG_CLIP);
    lv_label_set_text(nv_lon, "--");
    lv_obj_align(nv_lon, LV_ALIGN_TOP_LEFT, 0, capH + 2 + lineH + 2);
  }
  {
    int x = side + posW + gap, w = hdrW() - x - side;
    lv_obj_t* p = lv_obj_create(page);
    lv_obj_set_size(p, w, posH);
    lv_obj_set_pos(p, x, 2);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p, 6, 0);

    lv_obj_t* cap = lv_label_create(p);
    lv_obj_set_style_text_font(cap, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cap, lv_palette_main(LV_PALETTE_GREY), 0);
    lv_label_set_text(cap, "GNSS Fix");
    lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 0, 0);

    nv_fix = lv_label_create(p);
    lv_obj_set_style_text_font(nv_fix, &lv_font_montserrat_20, 0);
    lv_label_set_text(nv_fix, "--");
    lv_obj_align(nv_fix, LV_ALIGN_TOP_LEFT, 0, 22);

    nv_anchorBtn = lv_btn_create(p);                 // >>> v9: lv_button_create
    lv_obj_set_size(nv_anchorBtn, 150, 44);
    lv_obj_align(nv_anchorBtn, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(nv_anchorBtn, nv_onAnchor, LV_EVENT_CLICKED, NULL);
    nv_anchorLbl = lv_label_create(nv_anchorBtn);
    lv_label_set_text(nv_anchorLbl, "Drop Anchor");
    lv_obj_center(nv_anchorLbl);

    // Bounded to the space left of the button and clipped, so a long anchor
    // string cannot run underneath "Weigh Anchor".
    nv_anchorInfo = lv_label_create(p);
    lv_obj_set_style_text_font(nv_anchorInfo, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(nv_anchorInfo, lv_palette_main(LV_PALETTE_GREY), 0);
    lv_obj_set_width(nv_anchorInfo, w - 12 - 150 - 10);
    lv_label_set_long_mode(nv_anchorInfo, LV_LABEL_LONG_CLIP);
    lv_label_set_text(nv_anchorInfo, "");
    lv_obj_align(nv_anchorInfo, LV_ALIGN_BOTTOM_LEFT, 0, -4);
  }

  // ── the four big steering numbers ────────────────────────────────────────
  int y = 2 + posH + gap;
  const int bw = (hdrW() - 2 * side - 3 * gap) / 4;
  nv_sog = hdrCard(page, "SOG",     side + 0 * (bw + gap), y, bw, bigH, &lv_font_montserrat_48);
  nv_cog = hdrCard(page, "COG",     side + 1 * (bw + gap), y, bw, bigH, &lv_font_montserrat_48);
  nv_hdg = hdrCard(page, "Heading", side + 2 * (bw + gap), y, bw, bigH, &lv_font_montserrat_48);
  nv_stw = hdrCard(page, "STW",     side + 3 * (bw + gap), y, bw, bigH, &lv_font_montserrat_48);

  // ── active route leg ─────────────────────────────────────────────────────
  y += bigH + gap;
  const int lw = (hdrW() - 2 * side - 4 * gap) / 5;
  nv_xte = hdrCard(page, "XTE",  side + 0 * (lw + gap), y, lw, legH, &lv_font_montserrat_28);
  nv_dtw = hdrCard(page, "DTW",  side + 1 * (lw + gap), y, lw, legH, &lv_font_montserrat_28);
  nv_btw = hdrCard(page, "BTW",  side + 2 * (lw + gap), y, lw, legH, &lv_font_montserrat_28);
  nv_vmg = hdrCard(page, "VMG",  side + 3 * (lw + gap), y, lw, legH, &lv_font_montserrat_28);
  nv_ttg = hdrCard(page, "TTG",  side + 4 * (lw + gap), y, lw, legH, &lv_font_montserrat_28);
}

inline void navTabUpdate(const N2kState& s, const AlarmSet& alm,
                         const UnitPrefs& u, uint32_t now) {
  if (!nv_sog.val) return;
  const NavState& n = s.nav;

  // ── position ─────────────────────────────────────────────────────────────
  {
    double lat = n.lat.get(now, TTL_FAST), lon = n.lon.get(now, TTL_FAST);
    char b[32];
    uFmtLat(lat, b, sizeof b); lv_label_set_text(nv_lat, b);
    uFmtLon(lon, b, sizeof b); lv_label_set_text(nv_lon, b);
    lv_color_t c = isnan(lat) ? lv_palette_main(LV_PALETTE_GREY) : lv_color_white();
    lv_obj_set_style_text_color(nv_lat, c, 0);
    lv_obj_set_style_text_color(nv_lon, c, 0);
  }

  // ── fix quality ──────────────────────────────────────────────────────────
  {
    bool fresh = n.gnssMs != 0 && (uint32_t)(now - n.gnssMs) <= TTL_NORMAL;
    float hdop = n.hdop.get(now, TTL_NORMAL);
    if (!fresh) {
      lv_label_set_text(nv_fix, "no GNSS data");
      lv_obj_set_style_text_color(nv_fix, lv_palette_main(LV_PALETTE_RED), 0);
    } else {
      char b[64];
      if (isnan(hdop)) snprintf(b, sizeof b, "%s   %u sats",
                                gnssMethodName(n.gnssMethod), (unsigned)n.satellites);
      else snprintf(b, sizeof b, "%s   %u sats   HDOP %.1f",
                    gnssMethodName(n.gnssMethod), (unsigned)n.satellites, hdop);
      lv_label_set_text(nv_fix, b);
      // No fix at all is red; a usable-but-loose fix (HDOP > 5, or fewer than
      // four satellites) is amber. Both are things you want to know BEFORE you
      // rely on the position, not after.
      bool noFix = (n.gnssMethod == 0);
      bool weak  = n.satellites < 4 || (!isnan(hdop) && hdop > 5.0f);
      lv_obj_set_style_text_color(nv_fix,
          noFix ? lv_palette_main(LV_PALETTE_RED)
                : weak ? lv_palette_main(LV_PALETTE_AMBER)
                       : lv_palette_main(LV_PALETTE_GREEN), 0);
    }
  }

  // ── anchor watch ─────────────────────────────────────────────────────────
  {
    lv_label_set_text(nv_anchorLbl, alm.anchorSet ? "Weigh Anchor" : "Drop Anchor");
    lv_obj_set_style_bg_color(nv_anchorBtn,
        alm.anchorSet ? lv_palette_darken(LV_PALETTE_GREEN, 2)
                      : lv_palette_darken(LV_PALETTE_BLUE, 2), 0);
    if (!alm.anchorSet) {
      lv_label_set_text(nv_anchorInfo, "");
    } else {
      double lat = n.lat.get(now, TTL_FAST), lon = n.lon.get(now, TTL_FAST);
      if (isnan(lat) || isnan(alm.anchorLat)) lv_label_set_text(nv_anchorInfo, "anchor set, no fix");
      else {
        float r = (float)geoDistanceM(alm.anchorLat, alm.anchorLon, lat, lon);
        lv_label_set_text_fmt(nv_anchorInfo, "%.0f / %.0f m",
                              r, alm.cfg[ALM_ANCHOR].threshold);
        lv_obj_set_style_text_color(nv_anchorInfo,
            r > alm.cfg[ALM_ANCHOR].threshold ? lv_palette_main(LV_PALETTE_RED)
                                              : lv_palette_main(LV_PALETTE_GREY), 0);
      }
    }
  }

  // ── the big four ─────────────────────────────────────────────────────────
  hdrSet(nv_sog, "%.1f", uSpeed(n.sogMs.get(now, TTL_FAST), u.speed));
  hdrSetUnit(nv_sog, uSpeedLbl(u.speed));

  { float cog = n.cogRad.get(now, TTL_FAST);
    hdrSet(nv_cog, "%03.0f", isnan(cog) ? NAN : uDeg(uNorm2Pi(cog)));
    // The reference is part of the number: a course of 045 True and 045
    // Magnetic are 15 degrees apart in New England, and confusing them is a
    // classic way to miss a channel entrance.
    hdrSetUnit(nv_cog, isnan(cog) ? "\xC2\xB0" : (n.cogIsTrue ? "\xC2\xB0 True" : "\xC2\xB0 Mag")); }

  { float hdg = n.headingRad.get(now, TTL_FAST);
    hdrSet(nv_hdg, "%03.0f", isnan(hdg) ? NAN : uDeg(uNorm2Pi(hdg)));
    hdrSetUnit(nv_hdg, isnan(hdg) ? "\xC2\xB0" : (n.headingIsTrue ? "\xC2\xB0 True" : "\xC2\xB0 Mag")); }

  hdrSet(nv_stw, "%.1f", uSpeed(s.env.stwMs.get(now, TTL_NORMAL), u.speed));
  hdrSetUnit(nv_stw, uSpeedLbl(u.speed));

  // ── route leg ────────────────────────────────────────────────────────────
  // XTE is signed; show the magnitude with the side you must steer toward,
  // which is the actionable half of the number.
  { float xte = n.xteM.get(now, TTL_NORMAL);
    if (isnan(xte)) { hdrSetText(nv_xte, "--"); }
    else {
      static char b[24];
      snprintf(b, sizeof b, "%.2f %c", fabsf(uDist(fabsf(xte), u.dist)), xte > 0 ? 'L' : 'R');
      hdrSetText(nv_xte, b);
    }
    hdrSetUnit(nv_xte, uDistLbl(u.dist)); }

  hdrSet(nv_dtw, "%.2f", uDist(n.dtwM.get(now, TTL_NORMAL), u.dist));
  hdrSetUnit(nv_dtw, uDistLbl(u.dist));

  { float btw = n.btwRad.get(now, TTL_NORMAL);
    hdrSet(nv_btw, "%03.0f", isnan(btw) ? NAN : uDeg(uNorm2Pi(btw)));
    hdrSetUnit(nv_btw, "\xC2\xB0"); }

  hdrSet(nv_vmg, "%.1f", uSpeed(navVmg(n, now), u.speed));
  hdrSetUnit(nv_vmg, uSpeedLbl(u.speed));

  { char b[16]; uFmtHM(navTtgS(n, now), b, sizeof b);
    hdrSetText(nv_ttg, b);
    hdrSetUnit(nv_ttg, "h:mm"); }
}
