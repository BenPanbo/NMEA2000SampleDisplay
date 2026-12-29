/* ============================================================================
 * Settings.h  -  LVGL v8 settings screen: WiFi and display units
 *
 * WiFi: SSID dropdown (Scan to refresh), password field with an on-screen
 * keyboard, Connect button, live status line that says WHY a join failed.
 * The screen never touches the radio: it leaves requests with Net.h, which
 * saves the credentials once - and only once - they have actually worked.
 *
 * Units: one dropdown per quantity, editing the .ino's UnitPrefs in place.
 *
 * API expected by the .ino:  settingsScreenCreate() -> lv_obj_t*, the
 * settingsOnBack() callback pointer, s_units (pointed at the .ino's UnitPrefs
 * BEFORE settingsScreenCreate() is called), and settingsOnUnitsChanged().
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * v9 notes: lv_btn_create -> lv_button_create.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include <WiFi.h>
#include "Config.h"
#include "Net.h"
#include "Units.h"

inline void (*settingsOnBack)() = nullptr;   // set by main to leave Settings

inline lv_obj_t* s_ssid  = nullptr;   // dropdown
inline lv_obj_t* s_pass  = nullptr;   // textarea
inline lv_obj_t* s_kb    = nullptr;   // keyboard (hidden until password focused)
inline lv_obj_t* s_stat  = nullptr;   // status label

inline void s_onBack(lv_event_t*) { if (settingsOnBack) settingsOnBack(); }

// Everything WiFi goes through Net.h, which does the work on the loop() task.
// This screen only asks (netJoinRequest / netScanRequest) and shows the answer,
// so no touch here ever waits on the radio. s_wifiPoll() below picks up scan
// results and status changes twice a second while the screen is showing.
inline lv_obj_t* s_scr = nullptr;
inline bool      s_haveScan = false;          // the dropdown holds real network names
inline uint32_t  s_scanGenSeen = 0;

inline void s_refreshStatus() {
  if (!s_stat) return;
  static char last[96] = "";
  static int  lastTone = -1;
  char buf[96];
  int tone = netStatusText(buf, sizeof(buf));
  if (tone == lastTone && !strcmp(buf, last)) return;     // full-refresh panel: do not redraw for nothing
  strlcpy(last, buf, sizeof(last)); lastTone = tone;
  lv_label_set_text(s_stat, buf);
  lv_obj_set_style_text_color(s_stat, lv_palette_main(
    tone == 1 ? LV_PALETTE_GREEN : tone == 2 ? LV_PALETTE_RED : tone == 3 ? LV_PALETTE_AMBER : LV_PALETTE_GREY), 0);
}

inline void s_populateScan() {
  String list = netScanList();
  s_haveScan = list.length() > 0;
  lv_dropdown_set_options(s_ssid, s_haveScan ? list.c_str() : "(no networks found - Scan again)");
  // preselect the saved SSID if present in the list
  if (g_settings.staSsid[0]) {
    int idx = 0, line = 0;
    while (idx < (int)list.length()) {
      int nl = list.indexOf('\n', idx); if (nl < 0) nl = list.length();
      if (list.substring(idx, nl) == g_settings.staSsid) { lv_dropdown_set_selected(s_ssid, line); break; }
      idx = nl + 1; line++;
    }
  }
}

inline void s_onScan(lv_event_t*) {
  s_haveScan = false;
  lv_dropdown_set_options(s_ssid, "Scanning ...");
  netScanRequest();
}

inline void s_onConnect(lv_event_t*) {
  if (!s_haveScan) {                      // the dropdown still holds a placeholder, not a network
    lv_dropdown_set_options(s_ssid, "Scanning ...");
    netScanRequest();
    return;
  }
  char ssid[64]; lv_dropdown_get_selected_str(s_ssid, ssid, sizeof(ssid));
  netJoinRequest(ssid, lv_textarea_get_text(s_pass));
  s_refreshStatus();
}

inline void s_wifiPoll(lv_timer_t*) {
  if (lv_scr_act() != s_scr) return;
  uint32_t gen = g_netScanGen.load();
  if (gen != s_scanGenSeen) { s_scanGenSeen = gen; s_populateScan(); }
  s_refreshStatus();
}

inline void s_onPassFocus(lv_event_t* e) {
  lv_event_code_t code = lv_event_get_code(e);
  if (code == LV_EVENT_FOCUSED)  { lv_obj_clear_flag(s_kb, LV_OBJ_FLAG_HIDDEN); lv_keyboard_set_textarea(s_kb, s_pass); }
  if (code == LV_EVENT_DEFOCUSED) lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

inline void s_onKbReady(lv_event_t*) { lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN); }

// ── unit preferences ────────────────────────────────────────────────────────
// The screen edits the .ino's UnitPrefs in place through a pointer, so a change
// takes effect on the very next UI tick with no copy-back step to forget.
// The option strings must stay in the same order as the enums in Units.h - the
// dropdown index IS the enum value, which is why they are declared next to each
// other here rather than in two distant places.
#define S_UNIT_ROWS 7

inline UnitPrefs* s_units = nullptr;                  // set by the .ino before use
inline void (*settingsOnUnitsChanged)() = nullptr;    // .ino persists to NVS

inline lv_obj_t* s_unitDd[S_UNIT_ROWS] = { nullptr };

inline const char* s_unitLabel[S_UNIT_ROWS] = {
  "Depth", "Speed", "Distance", "Temperature", "Pressure", "Volume", "Barometer"
};
inline const char* s_unitOpts[S_UNIT_ROWS] = {
  "Feet\nMetres\nFathoms",                       // DepthUnit
  "Knots\nmph\nkm/h\nm/s",                       // SpeedUnit
  "Nautical miles\nStatute miles\nKilometres",   // DistUnit
  "Fahrenheit\nCelsius",                         // TempUnit
  "psi\nbar\nkPa",                               // PressUnit
  "US gallons\nLitres\nImperial gallons",        // VolUnit
  "inHg\nMillibar"                               // BaroUnit
};

// Pull the current value out of UnitPrefs by row index.
inline uint8_t s_unitGet(int row) {
  if (!s_units) return 0;
  switch (row) {
    case 0: return s_units->depth; case 1: return s_units->speed;
    case 2: return s_units->dist;  case 3: return s_units->temp;
    case 4: return s_units->press; case 5: return s_units->vol;
    default: return s_units->baro;
  }
}
inline void s_unitSet(int row, uint8_t v) {
  if (!s_units) return;
  switch (row) {
    case 0: s_units->depth = (DepthUnit)v; break;
    case 1: s_units->speed = (SpeedUnit)v; break;
    case 2: s_units->dist  = (DistUnit)v;  break;
    case 3: s_units->temp  = (TempUnit)v;  break;
    case 4: s_units->press = (PressUnit)v; break;
    case 5: s_units->vol   = (VolUnit)v;   break;
    default: s_units->baro = (BaroUnit)v;  break;
  }
}

inline void s_syncUnitDropdowns() {
  for (int i = 0; i < S_UNIT_ROWS; i++)
    if (s_unitDd[i]) lv_dropdown_set_selected(s_unitDd[i], s_unitGet(i));
}

inline void s_onUnitChanged(lv_event_t* e) {
  int row = (int)(intptr_t)lv_event_get_user_data(e);
  lv_obj_t* dd = (lv_obj_t*)lv_event_get_target(e);
  s_unitSet(row, (uint8_t)lv_dropdown_get_selected(dd));
  if (settingsOnUnitsChanged) settingsOnUnitsChanged();
}

inline lv_obj_t* settingsScreenCreate() {
  lv_obj_t* scr = lv_obj_create(NULL);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* title = lv_label_create(scr);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
  lv_label_set_text(title, "Settings");
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 10);

  lv_obj_t* back = lv_btn_create(scr);               // >>> v9: lv_button_create
  lv_obj_set_size(back, 90, 36);
  lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -12, 6);
  lv_obj_add_event_cb(back, s_onBack, LV_EVENT_CLICKED, NULL);
  lv_obj_t* bl = lv_label_create(back); lv_label_set_text(bl, "Back"); lv_obj_center(bl);

  // SSID row
  lv_obj_t* sl = lv_label_create(scr);
  lv_obj_set_style_text_font(sl, &lv_font_montserrat_20, 0);
  lv_label_set_text(sl, "Network"); lv_obj_align(sl, LV_ALIGN_TOP_LEFT, 14, 70);
  s_ssid = lv_dropdown_create(scr);
  lv_obj_set_width(s_ssid, 470);
  lv_obj_align(s_ssid, LV_ALIGN_TOP_LEFT, 130, 62);
  lv_dropdown_set_options(s_ssid, "(scan)");

  lv_obj_t* scan = lv_btn_create(scr);
  lv_obj_set_size(scan, 120, 44);
  lv_obj_align(scan, LV_ALIGN_TOP_LEFT, 620, 62);
  lv_obj_add_event_cb(scan, s_onScan, LV_EVENT_CLICKED, NULL);
  lv_obj_t* scl = lv_label_create(scan); lv_label_set_text(scl, "Scan"); lv_obj_center(scl);

  // Password row
  lv_obj_t* pl = lv_label_create(scr);
  lv_obj_set_style_text_font(pl, &lv_font_montserrat_20, 0);
  lv_label_set_text(pl, "Password"); lv_obj_align(pl, LV_ALIGN_TOP_LEFT, 14, 128);
  s_pass = lv_textarea_create(scr);
  lv_textarea_set_one_line(s_pass, true);
  lv_textarea_set_password_mode(s_pass, true);
  lv_obj_set_width(s_pass, 380);
  lv_obj_align(s_pass, LV_ALIGN_TOP_LEFT, 130, 120);
  lv_textarea_set_text(s_pass, g_settings.staPass);
  lv_obj_add_event_cb(s_pass, s_onPassFocus, LV_EVENT_ALL, NULL);

  // A password typed blind on a touch keyboard is the likeliest thing to be
  // wrong on this whole screen, so let it be looked at. Hidden by default.
  lv_obj_t* show = lv_checkbox_create(scr);
  lv_checkbox_set_text(show, "Show");
  lv_obj_set_style_text_font(show, &lv_font_montserrat_20, 0);
  lv_obj_align(show, LV_ALIGN_TOP_LEFT, 522, 128);
  lv_obj_add_event_cb(show, [](lv_event_t* e) {
    lv_obj_t* cb = (lv_obj_t*)lv_event_get_target(e);
    lv_textarea_set_password_mode(s_pass, !lv_obj_has_state(cb, LV_STATE_CHECKED));
  }, LV_EVENT_VALUE_CHANGED, NULL);

  lv_obj_t* conn = lv_btn_create(scr);
  lv_obj_set_size(conn, 120, 44);
  lv_obj_align(conn, LV_ALIGN_TOP_LEFT, 620, 120);
  lv_obj_add_event_cb(conn, s_onConnect, LV_EVENT_CLICKED, NULL);
  lv_obj_t* ccl = lv_label_create(conn); lv_label_set_text(ccl, "Connect"); lv_obj_center(ccl);

  // status line
  s_stat = lv_label_create(scr);
  lv_obj_set_style_text_font(s_stat, &lv_font_montserrat_20, 0);
  lv_obj_align(s_stat, LV_ALIGN_TOP_LEFT, 14, 184);
  lv_obj_set_width(s_stat, 772);
  s_refreshStatus();
  s_scr = scr;
  lv_timer_create(s_wifiPoll, 500, NULL);

  // ── units ────────────────────────────────────────────────────────────────
  // One dropdown per QUANTITY rather than a single metric/imperial switch,
  // because the combination a US skipper actually wants - feet of depth, knots
  // of speed, nautical miles of distance, Fahrenheit, US gallons - is neither
  // system. See Units.h.
  {
    lv_obj_t* ut = lv_label_create(scr);
    lv_obj_set_style_text_font(ut, &lv_font_montserrat_24, 0);
    lv_label_set_text(ut, "Units");
    lv_obj_align(ut, LV_ALIGN_TOP_LEFT, 14, 236);

    static const int UX[4] = { 14, 214, 414, 614 };

    // The .ino points these at its UnitPrefs before the screen is shown.
    for (int i = 0; i < S_UNIT_ROWS; i++) {
      int col = i % 4, row = i / 4;
      int x = UX[col], y = 274 + row * 76;

      lv_obj_t* l = lv_label_create(scr);
      lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
      lv_obj_set_style_text_color(l, lv_palette_main(LV_PALETTE_GREY), 0);
      lv_label_set_text(l, s_unitLabel[i]);
      lv_obj_align(l, LV_ALIGN_TOP_LEFT, x, y);

      s_unitDd[i] = lv_dropdown_create(scr);
      lv_obj_set_width(s_unitDd[i], 176);
      lv_obj_align(s_unitDd[i], LV_ALIGN_TOP_LEFT, x, y + 22);
      lv_dropdown_set_options(s_unitDd[i], s_unitOpts[i]);
      // The row index travels in user_data so one callback serves all seven.
      lv_obj_add_event_cb(s_unitDd[i], s_onUnitChanged, LV_EVENT_VALUE_CHANGED,
                          (void*)(intptr_t)i);
    }
    s_syncUnitDropdowns();
  }

  // on-screen keyboard (hidden until the password field is focused). Created
  // LAST so it renders above the unit dropdowns rather than behind them.
  s_kb = lv_keyboard_create(scr);
  lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_event_cb(s_kb, s_onKbReady, LV_EVENT_READY, NULL);
  lv_obj_add_event_cb(s_kb, s_onKbReady, LV_EVENT_CANCEL, NULL);

  return scr;
}
