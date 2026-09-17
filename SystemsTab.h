/* ============================================================================
 * SystemsTab.h  -  Systems tab: every tank and every DC source on the boat
 *
 * The Engine tab carries three tanks and three batteries as an afterthought
 * beneath the engines, because that is all that fits there. This tab exists to
 * show ALL of them, which on a real boat is more than a corner strip can hold:
 * house bank, start bank, thruster, generator start, plus whatever the charger,
 * inverter and solar controller each report about themselves.
 *
 * EVERY DEVICE IS LISTED SEPARATELY, ON PURPOSE
 * ---------------------------------------------
 * Entries are keyed by (source address, DC instance) - see the long note in
 * N2kState.h. Several devices on the same boat routinely ship defaulted to
 * instance 0, so keying on instance alone silently merges a charger's idea of
 * the house bank with a shunt's, producing one impossible battery whose voltage
 * jumps between banks. Listing them separately means you may see the same
 * physical bank twice, which is obvious and diagnosable; merging them produces
 * confident wrong numbers, which is neither.
 *
 * Each row therefore shows WHO reported it. "SA 46 / DC 0" is not decoration:
 * it is how you tell two entries for instance 0 apart, and how you find the
 * offending device in Menu -> Bus Diagnostics.
 *
 * STATE OF CHARGE IS SHOWN ONLY WHEN A DEVICE MEASURES IT
 * -------------------------------------------------------
 * SOC comes from PGN 127506, which a shunt or BMS computes by counting coulombs.
 * Voltage alone cannot give it: a resting 12.6 V and a 12.6 V under load are
 * completely different states of charge. Where no device reports 127506 the SOC
 * column stays blank rather than showing a number derived from voltage, which
 * is the lie that strands people.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "Header.h"
#include "DeviceNames.h"
#include "N2kState.h"
#include "Units.h"

struct SysBatteryRow {
  lv_obj_t* panel = nullptr;
  lv_obj_t* name  = nullptr;    // "SA 46 / DC 0"  + type
  lv_obj_t* volts = nullptr;
  lv_obj_t* amps  = nullptr;
  lv_obj_t* soc   = nullptr;    // percentage text, blank when unmeasured
  lv_obj_t* bar   = nullptr;
  lv_obj_t* extra = nullptr;    // temperature / time remaining
  // Second line, shown only for banks that report consumed amp-hours. Those
  // are the ones worth a taller card: on everything else it would be two empty
  // labels and a row you can fit fewer of.
  lv_obj_t* ttg  = nullptr;
  lv_obj_t* used = nullptr;
};

struct SysTankRow {
  lv_obj_t* panel = nullptr;
  lv_obj_t* name  = nullptr;
  lv_obj_t* value = nullptr;
  lv_obj_t* bar   = nullptr;
};

inline SysBatteryRow sy_batt[N2K_MAX_BATTERIES];
inline SysTankRow    sy_tank[N2K_MAX_TANKS];
inline lv_obj_t*     sy_tankHdr = nullptr;
inline lv_obj_t*     sy_battHdr = nullptr;
inline int           sy_tankRows = 0, sy_battRows = 0;
// Kept from create() so the update pass can lay the DC column out itself:
// card heights vary with what each battery reports, so fixed offsets no longer
// describe the column.
inline int           sy_battTop = 0, sy_battBot = 0, sy_gap = 0;
static const int     SY_BATT_H = 62;      // volts / amps / SOC / bar
static const int     SY_BATT_H_TALL = 86; // + time-to-go and amp-hours used

// Tank colour by what is in it: consumables drain (amber when low), waste fills
// (amber when high). Reading a black-water tank with the fuel-tank colour scale
// is how you get a nasty surprise at 90%.
inline bool sy_isWaste(uint8_t fluid) { return fluid == 2 || fluid == 5; }

inline lv_obj_t* sy_label(lv_obj_t* parent, const lv_font_t* f, int x, int y,
                          int w, lv_color_t col) {
  lv_obj_t* l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, col, 0);
  lv_obj_set_width(l, w);
  lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
  lv_label_set_text(l, "");
  lv_obj_set_pos(l, x, y);
  return l;
}

inline void systemsTabBuild(lv_obj_t* page) {
  lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(page, 0, 0);

  const int gap = 5, side = 6;
  const int contentH = hdrContentH();
  const int hdrH_    = (int)lv_font_get_line_height(&lv_font_montserrat_16) + 4;

  // Tanks left, DC right. Tanks are simple bars and need less width; the DC
  // rows carry five numbers each and need the room.
  const int tankW = (int)(hdrW() * 0.34f);
  const int battW = hdrW() - tankW - 2 * side - gap;
  const int battX = side + tankW + gap;

  sy_tankHdr = sy_label(page, &lv_font_montserrat_16, side, 2, tankW,
                        lv_palette_main(LV_PALETTE_GREY));
  lv_label_set_text(sy_tankHdr, "Tanks");
  sy_battHdr = sy_label(page, &lv_font_montserrat_16, battX, 2, battW,
                        lv_palette_main(LV_PALETTE_GREY));
  lv_label_set_text(sy_battHdr, "DC Sources");

  // Rows are sized so that as many as the panel can hold get built, and the
  // rest simply never appear. A fixed count would either waste space on a small
  // boat or silently hide the sixth battery on a big one.
  const int tankRowH = 52, battRowH = SY_BATT_H;
  sy_tankRows = (contentH - hdrH_ - 4) / (tankRowH + gap);
  sy_battRows = (contentH - hdrH_ - 4) / (battRowH + gap);
  if (sy_tankRows > N2K_MAX_TANKS)     sy_tankRows = N2K_MAX_TANKS;
  if (sy_battRows > N2K_MAX_BATTERIES) sy_battRows = N2K_MAX_BATTERIES;
  sy_battTop = hdrH_ + 2;
  sy_battBot = hdrH_ + 2 + contentH - hdrH_ - 4;   // last usable y in the column
  sy_gap     = gap;

  for (int i = 0; i < sy_tankRows; i++) {
    lv_obj_t* p = lv_obj_create(page);
    lv_obj_set_size(p, tankW, tankRowH);
    lv_obj_set_pos(p, side, hdrH_ + 2 + i * (tankRowH + gap));
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p, 5, 0);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    sy_tank[i].panel = p;

    const int inW = tankW - 12;
    sy_tank[i].name  = sy_label(p, &lv_font_montserrat_16, 0, 0, inW - 70,
                                lv_color_white());
    sy_tank[i].value = sy_label(p, &lv_font_montserrat_16, inW - 70, 0, 70,
                                lv_color_white());
    lv_obj_set_style_text_align(sy_tank[i].value, LV_TEXT_ALIGN_RIGHT, 0);

    lv_obj_t* b = lv_bar_create(p);
    lv_obj_set_size(b, inW, 12);
    lv_obj_set_pos(b, 0, 24);
    lv_bar_set_range(b, 0, 100);
    lv_bar_set_value(b, 0, LV_ANIM_OFF);
    sy_tank[i].bar = b;
  }

  for (int i = 0; i < sy_battRows; i++) {
    lv_obj_t* p = lv_obj_create(page);
    lv_obj_set_size(p, battW, battRowH);
    lv_obj_set_pos(p, battX, hdrH_ + 2 + i * (battRowH + gap));
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p, 5, 0);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    sy_batt[i].panel = p;

    const int inW = battW - 12;
    const int vW = 96, aW = 90, sW = 74;
    sy_batt[i].name  = sy_label(p, &lv_font_montserrat_14, 0, 0, inW - vW - aW - sW - 6,
                                lv_palette_main(LV_PALETTE_GREY));
    sy_batt[i].volts = sy_label(p, &lv_font_montserrat_24, inW - vW - aW - sW, 0, vW,
                                lv_color_white());
    sy_batt[i].amps  = sy_label(p, &lv_font_montserrat_24, inW - aW - sW, 0, aW,
                                lv_color_white());
    sy_batt[i].soc   = sy_label(p, &lv_font_montserrat_24, inW - sW, 0, sW,
                                lv_color_white());
    lv_obj_set_style_text_align(sy_batt[i].soc, LV_TEXT_ALIGN_RIGHT, 0);

    lv_obj_t* b = lv_bar_create(p);
    lv_obj_set_size(b, inW - 150, 10);
    lv_obj_set_pos(b, 0, 34);
    lv_bar_set_range(b, 0, 100);
    lv_bar_set_value(b, 0, LV_ANIM_OFF);
    sy_batt[i].bar = b;

    sy_batt[i].extra = sy_label(p, &lv_font_montserrat_14, inW - 146, 32, 146,
                                lv_palette_main(LV_PALETTE_GREY));
    lv_obj_set_style_text_align(sy_batt[i].extra, LV_TEXT_ALIGN_RIGHT, 0);

    // Built once and hidden, like every other widget here - the naming dialog
    // taught us that allocating on refresh tears the panel.
    sy_batt[i].ttg  = sy_label(p, &lv_font_montserrat_14, 0, 50, inW / 2,
                               lv_color_white());
    sy_batt[i].used = sy_label(p, &lv_font_montserrat_14, inW / 2, 50, inW - inW / 2,
                               lv_color_white());
    lv_obj_set_style_text_align(sy_batt[i].used, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_add_flag(sy_batt[i].ttg,  LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(sy_batt[i].used, LV_OBJ_FLAG_HIDDEN);
  }
}

inline void systemsTabUpdate(const N2kState& s, const UnitPrefs& u, uint32_t now,
                             float lowVoltLimit) {
  if (!sy_tankHdr) return;

  // ── tanks ────────────────────────────────────────────────────────────────
  int shown = 0;
  for (int i = 0; i < N2K_MAX_TANKS && shown < sy_tankRows; i++) {
    const TankState& t = s.tank[i];
    if (!t.seen || devHidden(DEV_TANK, t.source, t.instance)) continue;
    SysTankRow& r = sy_tank[shown++];
    lv_obj_clear_flag(r.panel, LV_OBJ_FLAG_HIDDEN);

    float pct = t.levelPct.get(now, TTL_SLOW);
    float cap = t.capacityL.get(now, TTL_SLOW);
    { const char* nm = devNameGet(DEV_TANK, t.source, t.instance);
      if (nm) lv_label_set_text_fmt(r.name, "%s", nm);
      else    lv_label_set_text_fmt(r.name, "%s  SA%u", tankFluidName(t.fluidType),
                                    (unsigned)t.source); }

    if (isnan(pct)) {
      lv_label_set_text(r.value, "--");
      lv_bar_set_value(r.bar, 0, LV_ANIM_OFF);
    } else {
      if (isnan(cap)) lv_label_set_text_fmt(r.value, "%.0f%%", pct);
      else lv_label_set_text_fmt(r.value, "%.0f%%  %.0f%s", pct,
                                 uVol(cap * pct / 100.0f, u.vol), uVolLbl(u.vol));
      lv_bar_set_value(r.bar, (int)pct, LV_ANIM_OFF);
      // Consumables warn when low, waste when high - opposite ends of the same
      // bar, because a full black tank is the problem a full fuel tank is not.
      bool bad = sy_isWaste(t.fluidType) ? (pct > 80.0f) : (pct < 25.0f);
      lv_obj_set_style_bg_color(r.bar,
          bad ? lv_palette_main(LV_PALETTE_AMBER) : lv_palette_main(LV_PALETTE_BLUE),
          LV_PART_INDICATOR);
    }
  }
  for (int i = shown; i < sy_tankRows; i++)
    if (sy_tank[i].panel) lv_obj_add_flag(sy_tank[i].panel, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text_fmt(sy_tankHdr, shown ? "Tanks (%d)" : "Tanks: none reporting", shown);

  // ── DC sources ───────────────────────────────────────────────────────────
  shown = 0;
  // Slot order is address-claim arrival order, which means nothing to the
  // reader. Sort into monitored-banks-first, then alphabetical.
  int battY = sy_battTop;
  int order[N2K_MAX_BATTERIES];
  const int nOrder = battDisplayOrder(s.batt, now, order, N2K_MAX_BATTERIES);

  for (int oi = 0; oi < nOrder && shown < sy_battRows; oi++) {
    const BatteryState& b = s.batt[order[oi]];

    // A bank that reports amp-hours drawn gets the taller card. Decide before
    // laying the row out, because the height changes where the next one goes.
    const float usedAh = battConsumedAh(b, now);
    const float remS   = b.timeRemainS.get(now, TTL_SLOW);
    const bool  tall   = !isnan(usedAh);
    const int   rowH   = tall ? SY_BATT_H_TALL : SY_BATT_H;

    // Stop rather than overflow the column. Cards are no longer a fixed height,
    // so the row count worked out in create() is an upper bound, not a fit.
    if (battY + rowH > sy_battBot) break;

    SysBatteryRow& r = sy_batt[shown++];
    lv_obj_clear_flag(r.panel, LV_OBJ_FLAG_HIDDEN);
    // Only touch geometry when it actually changed: with full-refresh enabled
    // every invalidation repaints the whole panel.
    if (lv_obj_get_y(r.panel) != battY || lv_obj_get_height(r.panel) != rowH) {
      lv_obj_set_pos(r.panel, lv_obj_get_x(r.panel), battY);
      lv_obj_set_height(r.panel, rowH);
    }
    battY += rowH + sy_gap;

    // Source address AND instance: the whole point of this tab is that these
    // two together are the identity, and either alone can collide.
    // A name when the boat has given one, the identity when it has not. The
    // identity line stays either way: with instance collisions it is the only
    // thing that tells two entries apart.
    { const char* nm = devNameGet(DEV_BATTERY, b.source, b.instance);
      if (nm) lv_label_set_text_fmt(r.name, "%s\nSA %u/DC %u",
                                    nm, (unsigned)b.source, (unsigned)b.instance);
      else    lv_label_set_text_fmt(r.name, "SA %u/DC %u\n%s",
                                    (unsigned)b.source, (unsigned)b.instance,
                                    dcTypeName(b.dcType)); }

    float v = b.volts.get(now, TTL_SLOW);
    float a = b.amps.get(now, TTL_SLOW);
    float soc = b.socPct.get(now, TTL_SLOW);

    if (isnan(v)) { lv_label_set_text(r.volts, "--"); }
    else {
      lv_label_set_text_fmt(r.volts, "%.2fV", v);
      lv_obj_set_style_text_color(r.volts,
          v < lowVoltLimit ? lv_palette_main(LV_PALETTE_RED)
                           : v < lowVoltLimit + 0.4f ? lv_palette_main(LV_PALETTE_AMBER)
                                                     : lv_color_white(), 0);
    }

    // Sign matters: charging and discharging at 20 A are opposite situations.
    if (isnan(a)) lv_label_set_text(r.amps, "--");
    else {
      lv_label_set_text_fmt(r.amps, "%+.1fA", a);
      lv_obj_set_style_text_color(r.amps,
          a > 0.2f ? lv_palette_main(LV_PALETTE_GREEN)
                   : a < -0.2f ? lv_palette_main(LV_PALETTE_ORANGE)
                               : lv_palette_main(LV_PALETTE_GREY), 0);
    }

    if (isnan(soc)) {
      // Blank, not a guess. Voltage cannot give state of charge.
      lv_label_set_text(r.soc, "");
      lv_bar_set_value(r.bar, 0, LV_ANIM_OFF);
      lv_obj_add_flag(r.bar, LV_OBJ_FLAG_HIDDEN);
    } else {
      lv_obj_clear_flag(r.bar, LV_OBJ_FLAG_HIDDEN);
      lv_label_set_text_fmt(r.soc, "%.0f%%", soc);
      lv_bar_set_value(r.bar, (int)soc, LV_ANIM_OFF);
      lv_obj_set_style_bg_color(r.bar,
          soc < 30.0f ? lv_palette_main(LV_PALETTE_RED)
                      : soc < 55.0f ? lv_palette_main(LV_PALETTE_AMBER)
                                    : lv_palette_main(LV_PALETTE_GREEN),
          LV_PART_INDICATOR);
    }

    // Second line, for banks that report amp-hours drawn. Time to go earns its
    // own labelled cell here rather than sharing the corner with temperature,
    // because on a bank you are actually monitoring it is the number you look
    // at first.
    if (tall) {
      lv_obj_clear_flag(r.ttg,  LV_OBJ_FLAG_HIDDEN);
      lv_obj_clear_flag(r.used, LV_OBJ_FLAG_HIDDEN);
      if (isnan(remS)) lv_label_set_text(r.ttg, "Time to go  --");
      else { char hm[16]; uFmtHM(remS, hm, sizeof hm);
             lv_label_set_text_fmt(r.ttg, "Time to go  %s", hm); }
      lv_label_set_text_fmt(r.used, "%.0f Ah used", usedAh);
      // Amps already carry the charge/discharge colour; keep this line quiet.
      lv_obj_set_style_text_color(r.used, lv_palette_main(LV_PALETTE_GREY), 0);
      lv_obj_set_style_text_color(r.ttg,  lv_palette_main(LV_PALETTE_GREY), 0);
    } else {
      lv_obj_add_flag(r.ttg,  LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(r.used, LV_OBJ_FLAG_HIDDEN);
    }

    // The corner slot: on a tall card time-to-go has moved to its own cell, so
    // this shows temperature only and never repeats it.
    { char ex[48] = "";
      float tC = b.tempC.get(now, TTL_SLOW);
      if (!tall && !isnan(remS)) { char hm[16]; uFmtHM(remS, hm, sizeof hm);
                                   snprintf(ex, sizeof ex, "%s h left", hm); }
      else if (!isnan(tC)) snprintf(ex, sizeof ex, "%.0f%s",
                                    uTemp(tC, u.temp), uTempLbl(u.temp));
      lv_label_set_text(r.extra, ex); }
  }
  for (int i = shown; i < sy_battRows; i++)
    if (sy_batt[i].panel) lv_obj_add_flag(sy_batt[i].panel, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text_fmt(sy_battHdr,
                        shown ? "DC Sources (%d)" : "DC Sources: none reporting", shown);
}
