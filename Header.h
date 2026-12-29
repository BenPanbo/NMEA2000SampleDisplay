/* ============================================================================
 * Header.h  -  the tab shell and the shared "value card" widget
 *
 * The OBD build this project grew out of used separate lv_scr_load() screens
 * with a nav row on each. A boat display wants tabs instead: at sea you change
 * views with a wet glove on a moving deck, and a swipe or a fat finger on a
 * permanent tab bar beats hunting for the right button on each screen.
 * So: one screen, one lv_tabview, four tabs.
 *
 * LAYOUT, AND WHY IT IS NOT HARDCODED
 * -----------------------------------
 * The board config in esp_panel_board_custom_conf.h builds for either the
 * LCD-5 (800x480) or the LCD-5B (1024x600). Every position here derives from
 * lv_disp_get_hor_res()/ver_res() so both work from one source. Anything
 * pinned to 800x480 would silently crop on the 5B.
 *
 * The tab bar leaves room on the right for a status strip (bus health, fix
 * quality, clock) and the Menu button, which live on the top layer so they stay
 * visible on every tab.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * v9 notes: lv_btn_create -> lv_button_create, lv_scr_act -> lv_screen_active.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include <math.h>
#include <string.h>

// tab indices - the tabs are built in this order in the .ino
enum { TAB_ENV = 0, TAB_ENGINE, TAB_NAV, TAB_CHART, TAB_SYSTEMS, TAB_TRIPS, TAB_COUNT };

// Reserved width on the right of the tab bar - just the Menu button now.
// This was 300 while a bus/AIS/clock strip lived up here, which squeezed four
// tabs into 500 px and clipped the "E" off "Environment". That strip moved to
// the bottom of the Menu, where it is readable and out of the way, so the tab
// bar gets the width back: 700 px / 4 tabs = 175 each, comfortably more than
// the ~118 px "Environment" needs at 20 pt.
static const int HDR_RIGHT_W = 100;
static const int HDR_TAB_H   = 54;            // big enough for a gloved finger

inline lv_obj_t* g_tabview = nullptr;

inline int hdrW() { return lv_disp_get_hor_res(NULL); }
inline int hdrH() { return lv_disp_get_ver_res(NULL); }

// The recording strip along the bottom of the main screen (RecStrip.h).
static const int HDR_FOOT_H  = 28;

// The usable content area inside a tab page, after the tab bar, the padding
// and the recording strip. Every tab sizes itself from this.
inline int hdrContentH() { return hdrH() - HDR_TAB_H - 8 - HDR_FOOT_H; }

// ── the shared value card ───────────────────────────────────────────────────
// Every tab is mostly a grid of these: small grey caption, big number, small
// grey unit. Returning the value label (not the card) is deliberate - callers
// only ever want to write to it, and handing back the container would invite
// per-tab restyling that breaks the visual consistency the tabs depend on.
struct ValCard {
  lv_obj_t* box  = nullptr;
  lv_obj_t* val  = nullptr;
  lv_obj_t* unit = nullptr;
  lv_obj_t* cap  = nullptr;   // kept so the top row can be re-split, see hdrSetUnit
  int contentW   = 0;
};

// Choose the largest caption font that fits `w` pixels, 14 down to 12. A
// slightly smaller label beats a truncated one: "Time Today" losing its last
// letters tells you less than the same words one point smaller.
inline const lv_font_t* hdrCapFont(const char* txt, int w) {
  if (lv_txt_get_width(txt, strlen(txt), &lv_font_montserrat_14, 0,
                       LV_TEXT_FLAG_NONE) <= w)
    return &lv_font_montserrat_14;
  return &lv_font_montserrat_12;
}

// Card geometry, fixed explicitly rather than inherited from the theme - the
// fit arithmetic below has to know these exactly, and the default theme's
// padding and border differ between widget types and LVGL versions.
static const int HDR_CARD_PAD    = 4;
static const int HDR_CARD_BORDER = 1;

// Largest-first ladder of the fonts enabled in lv_conf.h.
inline const lv_font_t* const* hdrFontLadder(int& n) {
  static const lv_font_t* const ladder[] = {
    &lv_font_montserrat_48, &lv_font_montserrat_40, &lv_font_montserrat_38,
    &lv_font_montserrat_36, &lv_font_montserrat_30, &lv_font_montserrat_28,
    &lv_font_montserrat_24, &lv_font_montserrat_20, &lv_font_montserrat_18,
    &lv_font_montserrat_16, &lv_font_montserrat_14,
  };
  n = (int)(sizeof(ladder) / sizeof(ladder[0]));
  return ladder;
}

// Pick the biggest font no larger than `want` that fits in `availH` pixels.
//
// This exists because hand-computed layouts lie. The first version of this file
// sized the engine sub-cards at 42 px, which after padding leaves 28 px of
// content - but a 14 px caption (16 px line height) plus a 24 pt value (27 px)
// needs 44. The value label was drawn straight over the caption on almost every
// card. Deriving the font from the space actually available makes that class of
// bug impossible instead of merely fixed once.
inline const lv_font_t* hdrFitFont(const lv_font_t* want, int availH) {
  int n; const lv_font_t* const* ladder = hdrFontLadder(n);
  int start = 0;
  for (int i = 0; i < n; i++) if (ladder[i] == want) { start = i; break; }
  for (int i = start; i < n; i++)
    if ((int)lv_font_get_line_height(ladder[i]) <= availH) return ladder[i];
  return ladder[n - 1];                 // nothing fits: smallest, and it clips
}

inline ValCard hdrCard(lv_obj_t* parent, const char* caption,
                       int x, int y, int w, int h,
                       const lv_font_t* valFont = &lv_font_montserrat_28) {
  ValCard c;
  c.box = lv_obj_create(parent);
  lv_obj_set_size(c.box, w, h);
  lv_obj_set_pos(c.box, x, y);
  lv_obj_clear_flag(c.box, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(c.box, HDR_CARD_PAD, 0);
  lv_obj_set_style_border_width(c.box, HDR_CARD_BORDER, 0);

  const int contentW = w - 2 * HDR_CARD_PAD - 2 * HDR_CARD_BORDER;
  const int contentH = h - 2 * HDR_CARD_PAD - 2 * HDR_CARD_BORDER;
  const int capH     = (int)lv_font_get_line_height(&lv_font_montserrat_14);

  // Caption and unit share the TOP row. Putting the unit here rather than at
  // bottom-right is what stops a wide value ("12.4 045S" at 38 pt) from running
  // into it - they can no longer occupy the same line at all.
  // Caption and unit share the top row, so the row must be DIVIDED between them
  // - both are LV_SIZE_CONTENT by nature, and a long unit once grew leftwards
  // until it sat on the caption ("TIME TODAYh:mm under way").
  //
  // The split is MEASURED, and re-measured whenever the unit changes (see
  // hdrSetUnit). A fixed ratio was the first attempt and it truncated captions:
  // reserving 40% for a unit that reads "nm" wastes two thirds of that space
  // while "Distance Today" runs out of room. The unit is given what it actually
  // needs and the caption keeps the rest.
  c.contentW = contentW;
  int unitW = 34;                       // provisional; hdrSetUnit refines it
  int capW  = contentW - unitW - 4;
  if (capW < 20) capW = 20;

  const lv_font_t* capFont = hdrCapFont(caption, capW);

  lv_obj_t* cap = lv_label_create(c.box);
  c.cap = cap;
  lv_obj_set_style_text_font(cap, capFont, 0);
  lv_obj_set_style_text_color(cap, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_obj_set_width(cap, capW);
  lv_label_set_long_mode(cap, LV_LABEL_LONG_CLIP);
  lv_label_set_text(cap, caption);
  lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 0, 0);

  c.unit = lv_label_create(c.box);
  lv_obj_set_style_text_font(c.unit, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(c.unit, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_obj_set_width(c.unit, unitW > 20 ? unitW : 20);
  lv_obj_set_style_text_align(c.unit, LV_TEXT_ALIGN_RIGHT, 0);
  lv_label_set_long_mode(c.unit, LV_LABEL_LONG_CLIP);
  lv_label_set_text(c.unit, "");
  lv_obj_align(c.unit, LV_ALIGN_TOP_RIGHT, 0, 0);

  c.val = lv_label_create(c.box);
  lv_obj_set_style_text_font(c.val, hdrFitFont(valFont, contentH - capH - 1), 0);
  // Explicit width + CLIP is the other half of the fix: a label left at
  // LV_SIZE_CONTENT still gets clamped to the parent and then WRAPS, and a
  // wrapped two-line value aligned to the bottom grows upward over the caption.
  lv_obj_set_width(c.val, contentW);
  lv_label_set_long_mode(c.val, LV_LABEL_LONG_CLIP);
  lv_label_set_text(c.val, "--");
  lv_obj_align(c.val, LV_ALIGN_BOTTOM_LEFT, 0, 0);
  return c;
}

// ── writing values ──────────────────────────────────────────────────────────
// THE staleness rule, in one place: NAN prints as "--" in grey. Every gauge on
// every tab goes through here, so a value that stopped arriving can never be
// mistaken for a live one - see the N2kState.h header comment for why that is
// the single most important behaviour in this project.
inline void hdrSet(const ValCard& c, const char* fmt, float v) {
  if (!c.val) return;
  if (isnan(v)) {
    lv_label_set_text(c.val, "--");
    lv_obj_set_style_text_color(c.val, lv_palette_main(LV_PALETTE_GREY), 0);
  } else {
    lv_label_set_text_fmt(c.val, fmt, v);
    lv_obj_set_style_text_color(c.val, lv_color_white(), 0);
  }
}

// Same, but colour the number when it crosses a limit - used for depth, engine
// temperature and oil pressure, where the number itself is the warning.
inline void hdrSetWarn(const ValCard& c, const char* fmt, float v, bool warn, bool crit = false) {
  hdrSet(c, fmt, v);
  if (!c.val || isnan(v)) return;
  lv_obj_set_style_text_color(c.val,
      crit ? lv_palette_main(LV_PALETTE_RED)
           : warn ? lv_palette_main(LV_PALETTE_AMBER)
                  : lv_color_white(), 0);
}

inline void hdrSetText(const ValCard& c, const char* s) {
  if (!c.val) return;
  bool empty = (!s || !s[0] || strcmp(s, "--") == 0);
  lv_label_set_text(c.val, empty ? "--" : s);
  lv_obj_set_style_text_color(c.val,
      empty ? lv_palette_main(LV_PALETTE_GREY) : lv_color_white(), 0);
}

// Setting the unit re-divides the top row: the unit takes only the width its
// text needs, and the caption gets everything else. That is what lets a card
// with a short unit ("nm") show a long caption ("Distance Today") in full,
// while a card with a long unit ("ft below surface") still shows all of it.
inline void hdrSetUnit(const ValCard& c, const char* u) {
  if (!c.unit) return;
  const char* txt = u ? u : "";
  lv_label_set_text(c.unit, txt);
  if (!c.cap || c.contentW <= 0) return;

  int need = (int)lv_txt_get_width(txt, strlen(txt), &lv_font_montserrat_14, 0,
                                   LV_TEXT_FLAG_NONE) + 2;
  if (need < 18) need = 18;
  // Cap the unit at 45% of the row. Giving it everything it asked for was the
  // opposite failure to the fixed ratio it replaced: on a narrow card a unit
  // like "° True" claimed 55 of 96 pixels and clipped "Heading" instead. Beyond
  // this the unit is the thing that should be abbreviated, not the caption.
  int unitCap = c.contentW * 45 / 100;
  if (need > unitCap) need = unitCap;

  int capW = c.contentW - need - 4;
  if (capW < 20) capW = 20;
  lv_obj_set_width(c.unit, need);
  lv_obj_set_width(c.cap, capW);
  lv_obj_set_style_text_font(c.cap, hdrCapFont(lv_label_get_text(c.cap), capW), 0);
}
