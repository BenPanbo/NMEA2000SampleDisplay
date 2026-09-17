/* ============================================================================
 * EfficiencyTab.h  -  the Trips tab: fuel economy, examined properly
 *
 * The Engine tab's single Economy card answers "how am I doing right now".
 * This tab answers the questions that decide how a day is run: what has this
 * passage cost, what has today cost, and how far will the fuel on board go.
 *
 * THREE TRIP COMPUTERS
 * --------------------
 *   TRIP  since the engines were turned on. Resets itself on that edge
 *         (TripStats.h::engineOnEdge) - the morning start is the natural
 *         beginning of "this run", and nobody remembers to press a button.
 *   TODAY since local midnight. The same DayStats the chart shows, so the two
 *         tabs can never disagree.
 *   TANK  since the last fill-up. The only one reset by hand, because only
 *         the person holding the nozzle knows the tank is full. Persisted in
 *         NVS - it spans days, so a reboot must not zero it.
 *
 * The live row on top (economy now / burn rate / range) is what you trim the
 * throttles with; the columns are what you learn from. Range is fuel on board
 * times the LONGEST-baseline average available (tank, then today, then trip) -
 * instantaneous economy would have the range estimate surging with every wave.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "Header.h"
#include "N2kState.h"
#include "TripStats.h"
#include "Units.h"

// The .ino owns the accumulators and their persistence; this tab only draws.
inline void (*effOnTankReset)() = nullptr;

struct EffCol {
  lv_obj_t* title = nullptr;
  ValCard   time, dist, fuel, econ;
};

inline ValCard  ef_econNow, ef_rate, ef_range;
inline EffCol   ef_trip, ef_day, ef_tank;

inline void ef_onReset(lv_event_t*) { if (effOnTankReset) effOnTankReset(); }

inline EffCol ef_makeCol(lv_obj_t* page, const char* title, const char* timeCap,
                         int x, int y, int w, int rowH, int gap) {
  EffCol c;
  c.title = lv_label_create(page);
  lv_obj_set_style_text_font(c.title, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(c.title, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_label_set_long_mode(c.title, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(c.title, w - 8);
  lv_label_set_text(c.title, title);
  lv_obj_set_pos(c.title, x + 4, y + 2);

  int cy = y + 24;
  c.time = hdrCard(page, timeCap,    x, cy, w, rowH, &lv_font_montserrat_24); cy += rowH + gap;
  c.dist = hdrCard(page, "Distance", x, cy, w, rowH, &lv_font_montserrat_24); cy += rowH + gap;
  c.fuel = hdrCard(page, "Fuel",     x, cy, w, rowH, &lv_font_montserrat_24); cy += rowH + gap;
  c.econ = hdrCard(page, "Economy",  x, cy, w, rowH, &lv_font_montserrat_24);
  return c;
}

inline void efficiencyTabBuild(lv_obj_t* page) {
  lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(page, 0, 0);

  const int gap = 6, side = 6;
  const int contentH = hdrContentH();

  // Live row on top, sized like the other tabs' big rows.
  const int liveH = (int)((contentH - 3 * gap) * 0.30f);
  const int liveW = (hdrW() - 2 * side - 2 * gap) / 3;
  int x = side;
  ef_econNow = hdrCard(page, "Economy Now", x, 2, liveW, liveH, &lv_font_montserrat_36); x += liveW + gap;
  ef_rate    = hdrCard(page, "Burn Rate",   x, 2, liveW, liveH, &lv_font_montserrat_36); x += liveW + gap;
  ef_range   = hdrCard(page, "Est Range",   x, 2, liveW, liveH, &lv_font_montserrat_36);

  // Three columns below: Trip / Today / Tank. Row height from what is left,
  // measured against the space rather than assumed - the card-overlap episode
  // is not getting a sequel.
  const int colY = 2 + liveH + gap;
  const int colW = (hdrW() - 2 * side - 2 * gap) / 3;
  const int rowH = (contentH - colY - 24 - 3 * gap - 4) / 4;

  // All three columns count time actually UNDER WAY - the skipper's call:
  // engine-on wall time was tried and rejected, because idling at a sandbar is
  // not running time worth comparing fuel against.
  ef_trip = ef_makeCol(page, "Trip - since engines on", "Underway", side,                    colY, colW, rowH, gap);
  ef_day  = ef_makeCol(page, "Today - since midnight",  "Underway", side + colW + gap,       colY, colW, rowH, gap);
  ef_tank = ef_makeCol(page, "Tank - since fill-up",    "Underway", side + 2 * (colW + gap), colY, colW, rowH, gap);

  // The one manual reset on the tab, on the column it resets. Sized to be easy
  // to hit with a boat-motion finger but small enough not to read as a fourth
  // data card.
  { lv_obj_t* b = lv_btn_create(page);                 // >>> v9: lv_button_create
    lv_obj_set_size(b, 92, 28);
    lv_obj_set_pos(b, side + 2 * (colW + gap) + colW - 96, colY - 4);
    lv_obj_add_event_cb(b, ef_onReset, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_label_set_text(l, "Filled up");
    lv_obj_center(l); }
}

inline void ef_setCol(EffCol& c, double distM, double fuelL, float timeS,
                      const UnitPrefs& u) {
  { char hm[16]; uFmtHM(timeS, hm, sizeof hm); hdrSetText(c.time, hm); }
  hdrSetUnit(c.time, "h:m");

  { float dv = uDist((float)distM, u.dist);
    hdrSet(c.dist, uDistFmt(dv), dv);
    hdrSetUnit(c.dist, uDistLbl(u.dist)); }

  hdrSet(c.fuel, "%.1f", uVol((float)fuelL, u.vol));
  hdrSetUnit(c.fuel, uVolLbl(u.vol));

  hdrSet(c.econ, "%.2f", uEcon(fuelTripEconMpl(distM, fuelL), u.dist, u.vol));
  { static char b[16];
    snprintf(b, sizeof b, "%s/%s", uDistLbl(u.dist), uVolLbl(u.vol));
    hdrSetUnit(c.econ, b); }
}

// Fuel on board: every FUEL tank with a fresh level AND a known capacity.
// Tanks reporting only a percentage contribute nothing rather than a guess -
// a range figure built on invented litres is worse than none.
inline float effFuelAboardL(const N2kState& s, uint32_t now) {
  float total = NAN;
  for (int i = 0; i < N2K_MAX_TANKS; i++) {
    const TankState& t = s.tank[i];
    if (!t.seen || t.fluidType != 0) continue;
    float pct = t.levelPct.get(now, TTL_SLOW);
    float cap = t.capacityL.get(now, TTL_SLOW);
    if (isnan(pct) || isnan(cap)) continue;
    if (isnan(total)) total = 0;
    total += cap * pct / 100.0f;
  }
  return total;
}

inline void efficiencyTabUpdate(const N2kState& s, const UnitPrefs& u, uint32_t now,
                                const FuelTrip& trip, const DayStats& day,
                                const FuelTrip& tank) {
  if (!ef_econNow.val) return;

  // ── live row ─────────────────────────────────────────────────────────────
  hdrSet(ef_econNow, "%.2f", uEcon(engEfficiencyMpl(s, now), u.dist, u.vol));
  { static char b[16];
    snprintf(b, sizeof b, "%s/%s", uDistLbl(u.dist), uVolLbl(u.vol));
    hdrSetUnit(ef_econNow, b); }

  hdrSet(ef_rate, "%.1f", uFlow(engTotalFuelLph(s, now), u.vol));
  { static char b[12]; snprintf(b, sizeof b, "%s/h", uVolLbl(u.vol));
    hdrSetUnit(ef_rate, b); }

  // Range: fuel aboard x the longest-baseline average economy available. The
  // tank computer spans the most running and moves the least; today and trip
  // stand in while the tank computer is freshly reset.
  { float mpl = fuelTripEconMpl(tank);
    if (isnan(mpl)) mpl = fuelTripEconMpl(day.distanceM, day.fuelL);
    if (isnan(mpl)) mpl = fuelTripEconMpl(trip);
    float aboardL = effFuelAboardL(s, now);
    float rangeM  = (!isnan(mpl) && !isnan(aboardL)) ? mpl * aboardL : NAN;
    hdrSet(ef_range, "%.0f", uDist(rangeM, u.dist));
    hdrSetUnit(ef_range, uDistLbl(u.dist)); }

  // ── the three computers ──────────────────────────────────────────────────
  ef_setCol(ef_trip, trip.distanceM, trip.fuelL, (float)trip.underwaySec, u);
  ef_setCol(ef_day,  day.distanceM,  day.fuelL,  (float)day.underwaySec,  u);
  ef_setCol(ef_tank, tank.distanceM, tank.fuelL, (float)tank.underwaySec, u);
}
