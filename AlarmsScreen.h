/* ============================================================================
 * AlarmsScreen.h  -  enable and set every alarm threshold from the helm
 *
 * WHY STEPPERS AND NOT A SLIDER OR A KEYBOARD
 * -------------------------------------------
 * A slider cannot resolve 8 ft from 9 ft across a 200 px track, and an on-screen
 * keyboard is unusable with wet hands on a moving boat. Big -/+ buttons with a
 * unit-appropriate step are precise, need no fine motor control, and can be
 * driven without looking at your finger. The step is chosen per quantity so one
 * press means something sensible: 1 ft of depth, 5 ft of anchor scope, 1 degree
 * of coolant temperature.
 *
 * UNITS ARE THE SUBTLE PART
 * -------------------------
 * Thresholds live in N2kState/Alarms in SI, always (see Units.h). This screen
 * converts SI -> display for the readout and display -> SI on every edit, via
 * the inverse converters in Units.h. Getting that backwards is not cosmetic: a
 * shallow alarm set to "8" while the display says feet, but stored as 8 metres,
 * would sit silently through a grounding. The clamp limits are held in SI for
 * the same reason, so switching feet to metres can never move a threshold.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "Alarms.h"
#include "Units.h"

inline void (*alarmsOnBack)()    = nullptr;   // set by the .ino
inline void (*alarmsOnChanged)() = nullptr;   // .ino persists to NVS

inline AlarmSet*  as_alarms = nullptr;        // pointed at the .ino's state
inline UnitPrefs* as_units  = nullptr;

// What kind of quantity a row edits - decides conversion, step and decimals.
enum AlarmKind : uint8_t { AK_DEPTH, AK_LEN, AK_TEMP, AK_PRESS, AK_VOLT, AK_RANGE };

struct AlarmRowDef {
  AlarmId     id;
  const char* name;
  AlarmKind   kind;
  float       minSi, maxSi;      // clamp limits, in SI - never in display units
};

// Ordered by how quickly the thing they warn about can ruin the day, matching
// the banner priority in Alarms.h.
static const AlarmRowDef AS_ROWS[] = {
  { ALM_SHALLOW,   "Shallow water",    AK_DEPTH,     0.3f,      30.0f     },
  { ALM_DEEP,      "Deep water",       AK_DEPTH,     5.0f,     200.0f     },
  { ALM_ANCHOR,    "Anchor drag",      AK_LEN,      10.0f,     300.0f     },
  { ALM_AIS_CPA,   "AIS CPA guard",    AK_RANGE,    92.6f,    5556.0f     },  // 0.05-3 nm
  { ALM_ENG_TEMP,  "Engine overheat",  AK_TEMP,     60.0f,     130.0f     },
  { ALM_OIL_PRESS, "Low oil pressure", AK_PRESS, 20000.0f,  500000.0f     },
  { ALM_LOW_VOLT,  "Low battery",      AK_VOLT,     10.0f,      13.5f     },
};
#define AS_ROW_COUNT ((int)(sizeof(AS_ROWS) / sizeof(AS_ROWS[0])))

inline lv_obj_t* as_sw[AS_ROW_COUNT]  = { nullptr };
inline lv_obj_t* as_val[AS_ROW_COUNT] = { nullptr };
inline lv_obj_t* as_unit[AS_ROW_COUNT]= { nullptr };

inline void as_onBack(lv_event_t*) { if (alarmsOnBack) alarmsOnBack(); }

// ── the threshold behind a row ──────────────────────────────────────────────
// ALM_AIS_CPA is the odd one out: its limit lives in AlarmSet::aisCpaLimitM
// rather than cfg[].threshold, because the chart's target colouring reads the
// same field and the two must never disagree about what "dangerous" means.
inline float as_getSi(int row) {
  if (!as_alarms) return NAN;
  const AlarmRowDef& d = AS_ROWS[row];
  return (d.id == ALM_AIS_CPA) ? as_alarms->aisCpaLimitM
                               : as_alarms->cfg[d.id].threshold;
}
inline void as_setSi(int row, float v) {
  if (!as_alarms) return;
  const AlarmRowDef& d = AS_ROWS[row];
  if (v < d.minSi) v = d.minSi;
  if (v > d.maxSi) v = d.maxSi;
  if (d.id == ALM_AIS_CPA) as_alarms->aisCpaLimitM = v;
  else                     as_alarms->cfg[d.id].threshold = v;
}

// ── unit plumbing ───────────────────────────────────────────────────────────
inline float as_toDisplay(AlarmKind k, float si) {
  const UnitPrefs& u = *as_units;
  switch (k) {
    case AK_DEPTH: return uDepth(si, u.depth);
    case AK_LEN:   return uLen(si, u.depth);
    case AK_TEMP:  return uTemp(si, u.temp);
    case AK_PRESS: return uPress(si, u.press);
    case AK_RANGE: return uDist(si, u.dist);
    default:       return si;                    // volts are volts
  }
}
inline float as_toSi(AlarmKind k, float disp) {
  const UnitPrefs& u = *as_units;
  switch (k) {
    case AK_DEPTH: return uDepthToSi(disp, u.depth);
    case AK_LEN:   return uLenToSi(disp, u.depth);
    case AK_TEMP:  return uTempToSi(disp, u.temp);
    case AK_PRESS: return uPressToSi(disp, u.press);
    case AK_RANGE: return uDistToSi(disp, u.dist);
    default:       return disp;
  }
}
inline const char* as_unitLbl(AlarmKind k) {
  const UnitPrefs& u = *as_units;
  switch (k) {
    case AK_DEPTH: return uDepthLbl(u.depth);
    case AK_LEN:   return uLenLbl(u.depth);
    case AK_TEMP:  return uTempLbl(u.temp);
    case AK_PRESS: return uPressLbl(u.press);
    case AK_RANGE: return uDistLbl(u.dist);
    default:       return "V";
  }
}

// One press should move the number by an amount that means something in the
// unit on screen - not by a fixed SI amount that lands on 2.7, 3.0, 3.3 ft.
inline float as_step(AlarmKind k) {
  const UnitPrefs& u = *as_units;
  switch (k) {
    case AK_DEPTH: return u.depth == DEPTH_FT ? 1.0f : 0.5f;
    case AK_LEN:   return u.depth == DEPTH_M  ? 2.0f : 5.0f;
    case AK_TEMP:  return 1.0f;
    case AK_PRESS: return u.press == PRESS_PSI ? 1.0f : u.press == PRESS_BAR ? 0.1f : 5.0f;
    case AK_RANGE: return u.dist == DIST_KM ? 0.1f : 0.05f;
    default:       return 0.1f;                  // volts
  }
}
inline int as_decimals(AlarmKind k) {
  const UnitPrefs& u = *as_units;
  switch (k) {
    case AK_DEPTH: return u.depth == DEPTH_FT ? 0 : 1;
    case AK_LEN:   return 0;
    case AK_TEMP:  return 0;
    case AK_PRESS: return u.press == PRESS_BAR ? 1 : 0;
    case AK_RANGE: return 2;
    default:       return 1;
  }
}

// ── refresh ─────────────────────────────────────────────────────────────────
inline void alarmsScreenRefresh() {
  if (!as_alarms || !as_units || !as_val[0]) return;
  for (int i = 0; i < AS_ROW_COUNT; i++) {
    const AlarmRowDef& d = AS_ROWS[i];
    char b[24];
    snprintf(b, sizeof b, "%.*f", as_decimals(d.kind), as_toDisplay(d.kind, as_getSi(i)));
    lv_label_set_text(as_val[i], b);
    lv_label_set_text(as_unit[i], as_unitLbl(d.kind));

    bool on = as_alarms->cfg[d.id].enabled;
    if (on) lv_obj_add_state(as_sw[i], LV_STATE_CHECKED);
    else    lv_obj_clear_state(as_sw[i], LV_STATE_CHECKED);
    // A disabled alarm's number is greyed rather than hidden: you still want to
    // see what it would trip at before you switch it back on.
    lv_obj_set_style_text_color(as_val[i],
        on ? lv_color_white() : lv_palette_main(LV_PALETTE_GREY), 0);
  }
}

// user_data packs the row index and the direction, so one callback serves all.
inline void as_onStep(lv_event_t* e) {
  int packed = (int)(intptr_t)lv_event_get_user_data(e);
  int row = packed >> 1;
  bool up = (packed & 1) != 0;
  const AlarmRowDef& d = AS_ROWS[row];

  // Step in DISPLAY units, then convert back - so pressing + moves the number
  // the user is reading by exactly one step, whatever units they picked.
  float disp = as_toDisplay(d.kind, as_getSi(row));
  disp += up ? as_step(d.kind) : -as_step(d.kind);
  as_setSi(row, as_toSi(d.kind, disp));

  alarmsScreenRefresh();
  if (alarmsOnChanged) alarmsOnChanged();
}

inline void as_onToggle(lv_event_t* e) {
  int row = (int)(intptr_t)lv_event_get_user_data(e);
  lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
  as_alarms->cfg[AS_ROWS[row].id].enabled = lv_obj_has_state(sw, LV_STATE_CHECKED);
  alarmsScreenRefresh();
  if (alarmsOnChanged) alarmsOnChanged();
}

inline lv_obj_t* alarmsScreenCreate() {
  lv_obj_t* scr = lv_obj_create(NULL);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* title = lv_label_create(scr);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
  lv_label_set_text(title, "Alarms");
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 14, 8);

  lv_obj_t* back = lv_btn_create(scr);               // >>> v9: lv_button_create
  lv_obj_set_size(back, 100, 40);
  lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -14, 6);
  lv_obj_add_event_cb(back, as_onBack, LV_EVENT_CLICKED, NULL);
  lv_obj_t* bl = lv_label_create(back); lv_label_set_text(bl, "Back"); lv_obj_center(bl);

  const int rowH = 54, top = 56;
  for (int i = 0; i < AS_ROW_COUNT; i++) {
    int y = top + i * rowH;

    as_sw[i] = lv_switch_create(scr);
    lv_obj_set_size(as_sw[i], 52, 28);
    lv_obj_set_pos(as_sw[i], 14, y + 9);
    lv_obj_add_event_cb(as_sw[i], as_onToggle, LV_EVENT_VALUE_CHANGED,
                        (void*)(intptr_t)i);

    lv_obj_t* nm = lv_label_create(scr);
    lv_obj_set_style_text_font(nm, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(nm, LV_LABEL_LONG_CLIP);
    lv_label_set_text(nm, AS_ROWS[i].name);
    lv_obj_set_pos(nm, 80, y + 12);

    as_val[i] = lv_label_create(scr);
    lv_obj_set_style_text_font(as_val[i], &lv_font_montserrat_24, 0);
    lv_obj_set_width(as_val[i], 130);
    lv_obj_set_style_text_align(as_val[i], LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(as_val[i], LV_LABEL_LONG_CLIP);
    lv_label_set_text(as_val[i], "--");
    lv_obj_set_pos(as_val[i], 386, y + 10);

    as_unit[i] = lv_label_create(scr);
    lv_obj_set_style_text_font(as_unit[i], &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(as_unit[i], lv_palette_main(LV_PALETTE_GREY), 0);
    lv_label_set_text(as_unit[i], "");
    lv_obj_set_pos(as_unit[i], 526, y + 18);

    auto stepBtn = [&](const char* txt, int x, bool up) {
      lv_obj_t* b = lv_btn_create(scr);
      lv_obj_set_size(b, 72, 44);
      lv_obj_set_pos(b, x, y + 2);
      lv_obj_add_event_cb(b, as_onStep, LV_EVENT_CLICKED,
                          (void*)(intptr_t)((i << 1) | (up ? 1 : 0)));
      lv_obj_t* l = lv_label_create(b);
      lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
      lv_label_set_text(l, txt);
      lv_obj_center(l);
    };
    stepBtn(LV_SYMBOL_MINUS, 628, false);
    stepBtn(LV_SYMBOL_PLUS,  708, true);
  }

  alarmsScreenRefresh();
  return scr;
}
