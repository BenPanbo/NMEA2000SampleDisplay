/* ============================================================================
 * TrackBrowser.h  -  pick a saved trip to draw on the chart
 *
 * A scrolling list of everything in /tracks, newest first, each row showing
 * when the trip started, how far it ran and how long it took. Tapping a row
 * TOGGLES that trip on the chart - up to TRACK_DISP_SLOTS at once, each in its
 * own colour - and the screen stays put so several can be picked in one visit.
 * Back returns to the chart.
 *
 * Newest first because that is the one you want: "where did we go this
 * afternoon" is asked far more often than "where did we go in June".
 *
 * The list is rebuilt from the card each time the screen opens rather than
 * cached, so a trip that ended two minutes ago is present without a restart.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "TrackFile.h"
#include "Units.h"

inline void (*trackBrowserOnBack)()     = nullptr;   // return to the chart
inline void (*trackBrowserOnSelected)() = nullptr;   // a track was loaded/cleared

inline UnitPrefs* tb_units = nullptr;
inline lv_obj_t*  tb_list  = nullptr;
inline lv_obj_t*  tb_info  = nullptr;

inline void tb_onBack(lv_event_t*) { if (trackBrowserOnBack) trackBrowserOnBack(); }

inline void tb_updateInfo() {
  if (!tb_info) return;
  if (!g_sdReady)         { lv_label_set_text(tb_info, "No SD card - tracks are not being recorded."); return; }
  if (!g_trackCount)      { lv_label_set_text(tb_info,
      "No saved tracks yet. One is written automatically for each trip."); return; }
  int on = trackDisplayCount();
  if (on) lv_label_set_text_fmt(tb_info, "%d saved track%s - %d on the chart",
                                g_trackCount, g_trackCount == 1 ? "" : "s", on);
  else    lv_label_set_text_fmt(tb_info, "%d saved track%s", g_trackCount,
                                g_trackCount == 1 ? "" : "s");
}

// Highlight = shown on the chart. Restyled in place rather than rebuilding the
// list: a rebuild is a burst of PSRAM allocation mid-frame, which is exactly
// what tore the naming dialog.
inline void tb_styleRow(lv_obj_t* btn, bool shown) {
  if (shown) lv_obj_set_style_bg_color(btn, lv_palette_darken(LV_PALETTE_BLUE, 2), 0);
  else       lv_obj_remove_local_style_prop(btn, LV_STYLE_BG_COLOR, 0);
}

inline void tb_onPick(lv_event_t* e) {
  int idx = (int)(intptr_t)lv_event_get_user_data(e);
  lv_obj_t* btn = lv_event_get_target(e);

  if (idx < 0) {                       // the "Show none" row
    trackDisplayClear();
    // Un-highlight every row; child 0 is "Show none" itself.
    for (uint32_t i = 1; i < lv_obj_get_child_cnt(tb_list); i++)
      tb_styleRow(lv_obj_get_child(tb_list, i), false);
  } else if (idx < g_trackCount) {
    int r = trackDisplayToggle(g_trackList[idx]);
    if (r < 0) {
      lv_label_set_text_fmt(tb_info, "%d tracks is the limit - hide one first",
                            TRACK_DISP_SLOTS);
      return;
    }
    tb_styleRow(btn, r == 1);
  }
  tb_updateInfo();
  if (trackBrowserOnSelected) trackBrowserOnSelected();
  // Deliberately no auto-back: picking several tracks is the point.
}

// Rebuild the visible list from the card. Called every time the screen opens.
inline void trackBrowserRefresh() {
  if (!tb_list) return;
  lv_obj_clean(tb_list);

  trackScan();

  tb_updateInfo();

  { lv_obj_t* b = lv_list_add_btn(tb_list, LV_SYMBOL_CLOSE, "Hide all");
    lv_obj_add_event_cb(b, tb_onPick, LV_EVENT_CLICKED, (void*)(intptr_t)-1);
    lv_obj_set_style_text_font(b, &lv_font_montserrat_18, 0); }

  // Newest last on the card (names are sequential), so walk backwards.
  for (int i = g_trackCount - 1; i >= 0; i--) {
    char label[80];
    trackLabel(g_trackList[i], label, sizeof label, *tb_units);
    lv_obj_t* b = lv_list_add_btn(tb_list, LV_SYMBOL_GPS, label);
    lv_obj_add_event_cb(b, tb_onPick, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_set_style_text_font(b, &lv_font_montserrat_18, 0);
    tb_styleRow(b, trackDisplaySlotOf(g_trackList[i].path) >= 0);
  }
}

inline lv_obj_t* trackBrowserCreate() {
  lv_obj_t* scr = lv_obj_create(NULL);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* title = lv_label_create(scr);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
  lv_label_set_text(title, "Saved Tracks");
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 14, 8);

  lv_obj_t* back = lv_btn_create(scr);               // >>> v9: lv_button_create
  lv_obj_set_size(back, 100, 40);
  lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -14, 6);
  lv_obj_add_event_cb(back, tb_onBack, LV_EVENT_CLICKED, NULL);
  lv_obj_t* bl = lv_label_create(back); lv_label_set_text(bl, "Back"); lv_obj_center(bl);

  tb_info = lv_label_create(scr);
  lv_obj_set_style_text_font(tb_info, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(tb_info, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_label_set_text(tb_info, "");
  lv_obj_align(tb_info, LV_ALIGN_TOP_LEFT, 14, 44);

  tb_list = lv_list_create(scr);
  lv_obj_set_size(tb_list, lv_disp_get_hor_res(NULL) - 28,
                           lv_disp_get_ver_res(NULL) - 80);
  lv_obj_align(tb_list, LV_ALIGN_TOP_LEFT, 14, 70);
  return scr;
}
