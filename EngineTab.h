/* ============================================================================
 * EngineTab.h  -  Engine tab: RPM, temps, pressures, tanks, batteries
 *
 * TWIN-ENGINE FIRST
 * -----------------
 * The tab is built for N2K_MAX_ENGINES columns and shows them side by side,
 * even on a single-engine boat (where the second column simply stays empty and
 * is hidden). Building a single-engine layout and bolting on the second later
 * is how you end up with a display that shows the port engine's temperature
 * above the starboard engine's oil pressure - the failure mode is silent and
 * the consequence is a cooked engine.
 *
 * "Instance 0" is labelled PORT and instance 1 STARBOARD, matching the NMEA
 * convention that instance numbers run outboard from port.
 *
 * A tank row and a battery row run along the bottom as bars, because level is a
 * proportion and a bar communicates a proportion faster than a number does.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "Header.h"
#include "DeviceNames.h"
#include "N2kState.h"
#include "Units.h"

struct EngineCol {
  lv_obj_t* title = nullptr;
  ValCard   rpm, coolant, oilPress, fuel, volts, load, hours;
  lv_obj_t* panel = nullptr;
};

inline EngineCol en_col[N2K_MAX_ENGINES];

struct BarRow {
  lv_obj_t* bar   = nullptr;
  lv_obj_t* label = nullptr;
  lv_obj_t* value = nullptr;
  int       valW  = 0;      // width the value text has to fit in
};
inline BarRow en_tank[N2K_MAX_TANKS];
inline BarRow en_batt[N2K_MAX_BATTERIES];
inline ValCard en_totalFuel, en_efficiency, en_gear;

// Vertical space one bar row occupies: caption line + gap + the bar itself.
// Rows were previously stacked 26 px apart while needing 30, so each caption
// landed on the bar above it - the same off-by-measurement mistake as the cards.
static const int BAR_CAP_H  = 16;      // montserrat_14 line height
static const int BAR_H      = 12;
static const int BAR_ROW_H  = BAR_CAP_H + 2 + BAR_H + 6;   // = 36, incl. spacing

// A labelled horizontal bar: caption on the left, bar in the middle, value on
// the right. Used for both tanks and batteries so they read as one family.
inline BarRow en_makeBar(lv_obj_t* parent, int x, int y, int w, int h,
                         const char* cap, int valW) {
  BarRow r;
  r.label = lv_label_create(parent);
  lv_obj_set_style_text_font(r.label, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(r.label, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_label_set_long_mode(r.label, LV_LABEL_LONG_CLIP);
  lv_label_set_text(r.label, cap);
  lv_obj_set_pos(r.label, x, y);

  r.bar = lv_bar_create(parent);
  lv_obj_set_size(r.bar, w, h);
  lv_obj_set_pos(r.bar, x, y + BAR_CAP_H + 2);
  lv_bar_set_range(r.bar, 0, 100);
  lv_bar_set_value(r.bar, 0, LV_ANIM_OFF);

  // The value sits to the right of the bar, vertically centred on it. Given an
  // explicit width so the fitting below has something to fit INTO - an
  // auto-sized label just grows and gets clipped by the panel instead.
  r.value = lv_label_create(parent);
  lv_obj_set_style_text_font(r.value, &lv_font_montserrat_16, 0);
  lv_label_set_long_mode(r.value, LV_LABEL_LONG_CLIP);
  lv_label_set_text(r.value, "--");
  lv_obj_set_width(r.value, valW);
  lv_obj_set_pos(r.value, x + w + 8, y + BAR_CAP_H + 2 + (h - 18) / 2);
  r.valW = valW;

  // Nothing is shown until real data fills it. Rows used to be created with
  // their placeholder caption visible, so a boat with two tanks displayed a
  // third bar labelled "Tank" that never went away.
  lv_obj_add_flag(r.bar, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text(r.label, "");
  lv_label_set_text(r.value, "");
  return r;
}

// Blank a row completely. Used for rows past the end of the real devices, and
// for devices the user has hidden.
inline void en_clearBar(BarRow& r) {
  if (!r.bar) return;
  lv_obj_add_flag(r.bar, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text(r.label, "");
  lv_label_set_text(r.value, "");
}

// Set a bar's value text at the largest size that actually fits its cell.
// "13.37V -31A" at montserrat_16 needs about 90 px against the 68 px the strip
// used to reserve, which is why the amperage was losing its last character.
inline void en_setBarValue(BarRow& r, const char* txt) {
  if (!r.value) return;
  const lv_font_t* f = &lv_font_montserrat_16;
  if (lv_txt_get_width(txt, strlen(txt), f, 0, LV_TEXT_FLAG_NONE) > r.valW) {
    f = &lv_font_montserrat_14;
    if (lv_txt_get_width(txt, strlen(txt), f, 0, LV_TEXT_FLAG_NONE) > r.valW)
      f = &lv_font_montserrat_12;
  }
  lv_obj_set_style_text_font(r.value, f, 0);
  lv_label_set_text(r.value, txt);
}

inline void engineTabBuild(lv_obj_t* page) {
  lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(page, 0, 0);

  const int gap = 6, side = 6;
  const int contentH = hdrContentH();
  // 0.72, not 0.62. At 0.62 on an 800x480 panel the six sub-cards worked out at
  // 42 px each, which is below the ~54 px a 24 pt value plus its caption needs -
  // hdrCard would now shrink the font to fit rather than overlap, but a 14 pt
  // coolant temperature is not a gauge. Give the engine block the height it
  // actually needs and let the bottom strip take what is left.
  const int engH  = (int)(contentH * 0.72f);
  const int botH  = contentH - engH - gap - 4;
  const int colW  = (hdrW() - 2 * side - (N2K_MAX_ENGINES - 1) * gap) / N2K_MAX_ENGINES;

  static const char* names[N2K_MAX_ENGINES] = { "PORT", "STARBOARD" };

  for (int i = 0; i < N2K_MAX_ENGINES; i++) {
    int x = side + i * (colW + gap);
    lv_obj_t* p = lv_obj_create(page);
    lv_obj_set_size(p, colW, engH);
    lv_obj_set_pos(p, x, 2);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p, 4, 0);
    en_col[i].panel = p;

    lv_obj_t* t = lv_label_create(p);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_16, 0);
    lv_label_set_text(t, N2K_MAX_ENGINES > 1 ? names[i] : "ENGINE");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 2, 0);
    en_col[i].title = t;

    // Everything below is measured from the panel's real inner height rather
    // than from engH, so the panel's own padding and border are accounted for
    // exactly once. titleH is the label line plus a little breathing room.
    const int inW    = colW - 2 * 4 - 2 * 1;
    const int titleH = (int)lv_font_get_line_height(&lv_font_montserrat_16) + 4;
    const int inner  = engH - 2 * 4 - 2 * 1;
    const int avail  = inner - titleH;              // RPM + gap + three sub-rows

    // RPM spans the full column width - it is the number you glance at.
    const int rpmH = (int)(avail * 0.32f);
    en_col[i].rpm = hdrCard(p, "RPM", 0, titleH, inW, rpmH, &lv_font_montserrat_48);

    // Then a 2x3 grid of the supporting values, filling exactly what remains.
    const int cw = (inW - gap) / 2;
    const int ch = (avail - rpmH - gap - 2 * gap) / 3;
    int gy = titleH + rpmH + gap;
    // Oil temperature is gone: the gateway on this boat reports a literal 0 C
    // for it rather than the "not available" sentinel, so the card showed a
    // confident, wrong 32 F. Fuel rate is promoted into that slot, and engine
    // load fills the one it vacated.
    en_col[i].coolant  = hdrCard(p, "Coolant",   0,        gy + 0 * (ch + gap), cw, ch, &lv_font_montserrat_24);
    en_col[i].oilPress = hdrCard(p, "Oil Press", cw + gap, gy + 0 * (ch + gap), cw, ch, &lv_font_montserrat_24);
    en_col[i].fuel     = hdrCard(p, "Fuel Rate", 0,        gy + 1 * (ch + gap), cw, ch, &lv_font_montserrat_24);
    en_col[i].volts    = hdrCard(p, "Alternator",cw + gap, gy + 1 * (ch + gap), cw, ch, &lv_font_montserrat_24);
    en_col[i].load     = hdrCard(p, "Load",      0,        gy + 2 * (ch + gap), cw, ch, &lv_font_montserrat_24);
    en_col[i].hours    = hdrCard(p, "Hours",     cw + gap, gy + 2 * (ch + gap), cw, ch, &lv_font_montserrat_24);
  }

  // ── bottom strip: totals, tanks, batteries ────────────────────────────────
  int by = 2 + engH + gap;
  const int sumW = 150;
  en_totalFuel  = hdrCard(page, "Total Burn", side,                 by, sumW, botH, &lv_font_montserrat_28);
  en_efficiency = hdrCard(page, "Economy",    side + sumW + gap,    by, sumW, botH, &lv_font_montserrat_28);
  en_gear       = hdrCard(page, "Gear",       side + 2*(sumW+gap),  by, 110,  botH, &lv_font_montserrat_28);

  // Two bar columns (tanks, batteries) filling the width left of the summary
  // cards. The reserve is 100 px, not the 76 it was: the battery cell carries
  // voltage AND current ("13.37V -31A"), which does not fit in 76 at any font
  // worth reading. en_setBarValue drops a size if a particular string still
  // overruns, rather than clipping it.
  const int barX    = side + 2 * (sumW + gap) + 110 + gap + 8;
  const int barCols = (hdrW() - barX - side - gap) / 2;
  const int valRsv  = 100;
  int barW = barCols - valRsv;
  if (barW < 60) barW = 60;
  const int valW = barCols - barW - 8 - gap;

  // Only as many rows as actually fit in the strip, so a short bottom strip
  // drops rows instead of drawing them off the bottom of the panel.
  const int barRows = botH / BAR_ROW_H;

  for (int i = 0; i < N2K_MAX_TANKS && i < 3; i++)
    en_tank[i] = (i < barRows)
        ? en_makeBar(page, barX, by + i * BAR_ROW_H, barW, BAR_H, "Tank", valW)
        : BarRow();
  for (int i = 0; i < N2K_MAX_BATTERIES; i++)
    en_batt[i] = (i < barRows)
        ? en_makeBar(page, barX + barCols + gap, by + i * BAR_ROW_H, barW, BAR_H,
                     "Batt", valW)
        : BarRow();
}

inline void engineTabUpdate(const N2kState& s, const UnitPrefs& u, uint32_t now,
                            float tempLimitC, float oilLimitPa) {
  if (!en_col[0].rpm.val) return;

  for (int i = 0; i < N2K_MAX_ENGINES; i++) {
    const EngineState& e = s.eng[i];
    EngineCol& c = en_col[i];

    // Never-seen engines are hidden rather than shown full of dashes: on a
    // single-engine boat a permanently blank STARBOARD column trains the eye to
    // ignore half the tab, which is exactly the wrong habit.
    if (c.panel) {
      if (e.seen) lv_obj_clear_flag(c.panel, LV_OBJ_FLAG_HIDDEN);
      else        lv_obj_add_flag(c.panel, LV_OBJ_FLAG_HIDDEN);
    }
    if (!e.seen) continue;

    hdrSet(c.rpm, "%.0f", e.rpm.get(now, TTL_FAST));
    hdrSetUnit(c.rpm, "rpm");

    float ct = e.coolantTempC.get(now, TTL_NORMAL);
    hdrSetWarn(c.coolant, "%.0f", uTemp(ct, u.temp),
               !isnan(ct) && ct > tempLimitC - 8.0f, !isnan(ct) && ct > tempLimitC);
    hdrSetUnit(c.coolant, uTempLbl(u.temp));

    // Oil pressure only warns while the engine is turning; a stopped engine
    // reading zero is correct, not a fault (same reasoning as Alarms.h).
    float rpm = e.rpm.get(now, TTL_FAST);
    float op  = e.oilPressPa.get(now, TTL_NORMAL);
    bool running = !isnan(rpm) && rpm > 300.0f;
    hdrSetWarn(c.oilPress, "%.0f", uPress(op, u.press),
               running && !isnan(op) && op < oilLimitPa * 1.3f,
               running && !isnan(op) && op < oilLimitPa);
    hdrSetUnit(c.oilPress, uPressLbl(u.press));

    hdrSet(c.load, "%.0f", e.loadPct.get(now, TTL_NORMAL));
    hdrSetUnit(c.load, "%");

    hdrSet(c.volts, "%.1f", e.altVoltage.get(now, TTL_NORMAL));
    hdrSetUnit(c.volts, "V");

    hdrSet(c.fuel, "%.1f", uFlow(e.fuelRateLph.get(now, TTL_NORMAL), u.vol));
    { static char fb[N2K_MAX_ENGINES][12];
      snprintf(fb[i], sizeof(fb[i]), "%s/h", uVolLbl(u.vol));
      hdrSetUnit(c.fuel, fb[i]); }

    // Engine hours arrive in SECONDS; show whole hours, which is how they are
    // quoted for service intervals.
    { float hs = e.hoursS.get(now, TTL_SLOW);
      hdrSet(c.hours, "%.0f", isnan(hs) ? NAN : hs / 3600.0f);
      hdrSetUnit(c.hours, "h"); }
  }

  // ── totals ───────────────────────────────────────────────────────────────
  hdrSet(en_totalFuel, "%.1f", uFlow(engTotalFuelLph(s, now), u.vol));
  { static char b[12]; snprintf(b, sizeof(b), "%s/h", uVolLbl(u.vol));
    hdrSetUnit(en_totalFuel, b); }

  // Economy in distance-per-volume, in the user's units: nm/gal for most US
  // boats. Derived from SOG (over ground) rather than STW, because fuel spent
  // fighting a foul current is fuel spent.
  { hdrSet(en_efficiency, "%.2f", uEcon(engEfficiencyMpl(s, now), u.dist, u.vol));
    static char b[16];
    snprintf(b, sizeof(b), "%s/%s", uDistLbl(u.dist), uVolLbl(u.vol));
    hdrSetUnit(en_efficiency, b); }

  { const TransState& t = s.trans;
    bool fresh = t.seen && (uint32_t)(now - t.gearMs) <= TTL_NORMAL;
    hdrSetText(en_gear, fresh ? gearName(t.gear) : "--"); }

  // ── tanks ────────────────────────────────────────────────────────────────
  int tanksShown = 0;
  for (int i = 0, shown = 0; i < N2K_MAX_TANKS; i++) {
    if (shown >= 3) break;
    BarRow& r = en_tank[shown];
    if (!r.bar) break;
    const TankState& t = s.tank[i];
    if (!t.seen || devHidden(DEV_TANK, t.source, t.instance)) continue;

    float pct = t.levelPct.get(now, TTL_SLOW);
    { char nb[24]; const char* nm = devNameGet(DEV_TANK, t.source, t.instance);
      snprintf(nb, sizeof nb, "%s", nm ? nm : tankFluidName(t.fluidType));
      lv_label_set_text(r.label, nb); }
    if (isnan(pct)) {
      lv_bar_set_value(r.bar, 0, LV_ANIM_OFF);
      en_setBarValue(r, "--");
    } else {
      lv_bar_set_value(r.bar, (int)pct, LV_ANIM_OFF);
      float cap = t.capacityL.get(now, TTL_SLOW);
      char vb[32];
      if (isnan(cap)) snprintf(vb, sizeof vb, "%.0f%%", pct);
      else snprintf(vb, sizeof vb, "%.0f%%  %.0f%s", pct,
                    uVol(cap * pct / 100.0f, u.vol), uVolLbl(u.vol));
      en_setBarValue(r, vb);
      // Fuel and water below a quarter go amber - the level itself is the
      // warning, and there is no alarm for "you are going to run out".
      bool consumable = (t.fluidType == 0 || t.fluidType == 1);
      lv_obj_set_style_bg_color(r.bar,
          (consumable && pct < 25.0f) ? lv_palette_main(LV_PALETTE_AMBER)
                                      : lv_palette_main(LV_PALETTE_BLUE),
          LV_PART_INDICATOR);
    }
    lv_obj_clear_flag(r.bar, LV_OBJ_FLAG_HIDDEN);
    shown++;
    tanksShown = shown;
  }
  // Rows the real tanks did not reach. Without this a tank that goes away -
  // hidden by the user, or simply stopped reporting - leaves its last reading
  // frozen on screen, and rows never filled at all keep the "Tank" placeholder
  // they were built with.
  for (int i = tanksShown; i < N2K_MAX_TANKS; i++) en_clearBar(en_tank[i]);

  // ── batteries ────────────────────────────────────────────────────────────
  // Same order as the Systems tab - monitored banks first, then by name - so
  // the house bank leads on both pages. Slot order is address-claim arrival
  // order, and this strip usually has fewer rows than the boat has batteries,
  // which makes the ORDER the cut: whatever sorts last is what drops off.
  int battShown = 0;
  int order[N2K_MAX_BATTERIES];
  const int nOrder = battDisplayOrder(s.batt, now, order, N2K_MAX_BATTERIES);
  for (int oi = 0; oi < nOrder; oi++) {
    const BatteryState& b = s.batt[order[oi]];
    BarRow& r = en_batt[battShown];
    if (!r.bar) break;
    battShown++;
    lv_obj_clear_flag(r.bar, LV_OBJ_FLAG_HIDDEN);

    float v = b.volts.get(now, TTL_SLOW), a = b.amps.get(now, TTL_SLOW);
    { char nb[24]; devNameLabel(DEV_BATTERY, b.source, b.instance, nb, sizeof nb);
      lv_label_set_text(r.label, nb); }
    if (isnan(v)) { lv_bar_set_value(r.bar, 0, LV_ANIM_OFF); en_setBarValue(r, "--"); }
    else {
      // Map 11.0-14.6 V onto the bar. This is a VOLTAGE bar, not a state of
      // charge: SOC needs a shunt and a coulomb count, and presenting resting
      // voltage as SOC is a lie that gets people stranded.
      int pct = (int)((v - 11.0f) / 3.6f * 100.0f);
      lv_bar_set_value(r.bar, pct < 0 ? 0 : pct > 100 ? 100 : pct, LV_ANIM_OFF);
      char vb[24];
      if (isnan(a)) snprintf(vb, sizeof vb, "%.2fV", v);
      else          snprintf(vb, sizeof vb, "%.2fV %+.0fA", v, a);
      en_setBarValue(r, vb);
      lv_obj_set_style_bg_color(r.bar,
          v < 11.8f ? lv_palette_main(LV_PALETTE_RED)
                    : v < 12.2f ? lv_palette_main(LV_PALETTE_AMBER)
                                : lv_palette_main(LV_PALETTE_GREEN),
          LV_PART_INDICATOR);
    }
  }
  // Same reason as the tanks: rows past the last real battery must not keep a
  // stale reading or the "Batt" placeholder.
  for (int i = battShown; i < N2K_MAX_BATTERIES; i++) en_clearBar(en_batt[i]);
}
