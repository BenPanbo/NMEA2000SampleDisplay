/* ============================================================================
 * NamesScreen.h  -  name and hide the discovered tanks and DC sources
 *
 * Lists only what the bus has ACTUALLY reported, rather than offering a form of
 * empty slots. You cannot name a battery that is not there, and a list that
 * mirrors the boat is also a quick answer to "is the thruster bank even on the
 * network?".
 *
 * Each row carries its (source, instance) identity next to the name, because
 * that is what distinguishes two devices which both claimed instance 0 - the
 * situation this whole feature exists to make readable.
 *
 * HIDE
 * ----
 * Not every DC source on a bus is a battery you care about. A charger output,
 * an inverter's own rail, or a stray instance parked at 11.5 V will otherwise
 * sit in the list and hold the low-voltage alarm on permanently - and an alarm
 * that is always on is an alarm nobody reads. Hiding removes a device from the
 * tabs AND from alarm evaluation (see Alarms.h); it is not merely cosmetic.
 *
 * WHY THE ROWS ARE BUILT ONCE
 * ---------------------------
 * The first version called lv_obj_clean() and rebuilt the list on every open.
 * LVGL allocates widgets from PSRAM here (LV_MEM_CUSTOM_ALLOC in lv_conf.h), so
 * that was a burst of PSRAM allocation and widget construction at exactly the
 * moment the RGB panel is streaming its framebuffer out of the same PSRAM - the
 * bounce buffer ran dry and the screen tore. Rows are now created once and only
 * their text and visibility change, so opening the screen allocates nothing.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include "DeviceNames.h"
#include "N2kState.h"

#define NM_MAX_ROWS (N2K_MAX_BATTERIES + N2K_MAX_TANKS)

inline void (*namesOnBack)()    = nullptr;
inline void (*namesOnChanged)() = nullptr;   // .ino persists to NVS

// Model ID for a source address, from the address-claim/product-information
// the NMEA2000 device list already collects. A function pointer rather than a
// direct call so this screen keeps no dependency on the N2K library; the .ino
// wires it to the tN2kDeviceList it owns.
//
// Worth having because the device usually knows its own name better than you
// do at 0200: "Orion XS 12/12-50a Charger" beats squinting at SA 46 and
// guessing which of three chargers it is.
inline const char* (*namesLookupModel)(uint8_t source) = nullptr;

inline const char* nm_model(uint8_t source) {
  if (!namesLookupModel) return nullptr;
  const char* m = namesLookupModel(source);
  return (m && m[0]) ? m : nullptr;
}

inline const N2kState* nm_state = nullptr;   // pointed at the .ino's snapshot

struct NmRow {
  lv_obj_t* btn  = nullptr;
  lv_obj_t* text = nullptr;
  uint8_t   kind = DEV_BATTERY, source = 255, instance = 0;
};
inline NmRow     nm_rows[NM_MAX_ROWS];
inline lv_obj_t* nm_cont  = nullptr;
inline lv_obj_t* nm_edit  = nullptr;
inline lv_obj_t* nm_ta    = nullptr;
inline lv_obj_t* nm_kb    = nullptr;
inline lv_obj_t* nm_who   = nullptr;
inline lv_obj_t* nm_info  = nullptr;
inline lv_obj_t* nm_hide  = nullptr;         // the hide switch
inline uint8_t   nm_kind = DEV_BATTERY, nm_src = 255, nm_inst = 0;

inline void nm_onBack(lv_event_t*) { if (namesOnBack) namesOnBack(); }

inline void namesScreenRefresh();

inline void nm_closeEditor() {
  if (nm_edit) lv_obj_add_flag(nm_edit, LV_OBJ_FLAG_HIDDEN);
  if (nm_kb)   lv_obj_add_flag(nm_kb, LV_OBJ_FLAG_HIDDEN);
}

inline void nm_onSave(lv_event_t*) {
  if (!nm_ta) return;
  devEntrySet(nm_kind, nm_src, nm_inst, lv_textarea_get_text(nm_ta),
              nm_hide && lv_obj_has_state(nm_hide, LV_STATE_CHECKED));
  if (namesOnChanged) namesOnChanged();
  nm_closeEditor();
  namesScreenRefresh();
}
inline void nm_onCancel(lv_event_t*) { nm_closeEditor(); }

// The row index travels in user_data; identity comes from the row itself.
inline void nm_onPick(lv_event_t* e) {
  int idx = (int)(intptr_t)lv_event_get_user_data(e);
  if (idx < 0 || idx >= NM_MAX_ROWS) return;
  const NmRow& r = nm_rows[idx];
  nm_kind = r.kind; nm_src = r.source; nm_inst = r.instance;

  // Pre-fill with the device's own model ID when it has no name yet, so naming
  // is usually a matter of accepting or shortening rather than typing on a
  // touchscreen. An existing name is never overwritten.
  const char* cur = devNameGet(nm_kind, nm_src, nm_inst);
  if (cur && cur[0]) {
    lv_textarea_set_text(nm_ta, cur);
  } else {
    const char* model = nm_model(nm_src);
    lv_textarea_set_text(nm_ta, model ? model : "");
  }
  if (devHidden(nm_kind, nm_src, nm_inst)) lv_obj_add_state(nm_hide, LV_STATE_CHECKED);
  else                                     lv_obj_clear_state(nm_hide, LV_STATE_CHECKED);

  { const char* model = nm_model(nm_src);
    if (model) lv_label_set_text_fmt(nm_who, "%s   source %u, instance %u   -  %s",
                                     nm_kind == DEV_BATTERY ? "DC source" : "Tank",
                                     (unsigned)nm_src, (unsigned)nm_inst, model);
    else       lv_label_set_text_fmt(nm_who, "%s   source %u, instance %u",
                                     nm_kind == DEV_BATTERY ? "DC source" : "Tank",
                                     (unsigned)nm_src, (unsigned)nm_inst); }
  lv_obj_clear_flag(nm_edit, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(nm_kb, LV_OBJ_FLAG_HIDDEN);
  lv_keyboard_set_textarea(nm_kb, nm_ta);
}

inline void namesScreenRefresh() {
  if (!nm_cont || !nm_state) return;

  int n = 0;
  auto fill = [&](uint8_t kind, uint8_t src, uint8_t inst, const char* detail) {
    if (n >= NM_MAX_ROWS) return;
    NmRow& r = nm_rows[n];
    r.kind = kind; r.source = src; r.instance = inst;

    const char* nm = devNameGet(kind, src, inst);
    bool hid = devHidden(kind, src, inst);
    // Unnamed rows show what the device calls itself, so the list is readable
    // before anything has been named at all.
    const char* model = nm_model(src);
    char shown[DEV_NAME_MAX + 8];
    if (nm)          snprintf(shown, sizeof shown, "%s", nm);
    else if (model)  snprintf(shown, sizeof shown, "%s", model);
    else             snprintf(shown, sizeof shown, "(unnamed)");
    lv_label_set_text_fmt(r.text, "%s%-24s  %s",
                          hid ? "[hidden] " : "", shown, detail);
    lv_obj_set_style_text_color(r.text,
        hid ? lv_palette_darken(LV_PALETTE_GREY, 1)
            : nm ? lv_color_white() : lv_palette_main(LV_PALETTE_GREY), 0);
    lv_obj_clear_flag(r.btn, LV_OBJ_FLAG_HIDDEN);
    n++;
  };

  for (int i = 0; i < N2K_MAX_BATTERIES; i++) {
    const BatteryState& b = nm_state->batt[i];
    if (!b.seen) continue;
    char d[48];
    snprintf(d, sizeof d, "%s  SA %u/DC %u", dcTypeName(b.dcType),
             (unsigned)b.source, (unsigned)b.instance);
    fill(DEV_BATTERY, b.source, b.instance, d);
  }
  for (int i = 0; i < N2K_MAX_TANKS; i++) {
    const TankState& t = nm_state->tank[i];
    if (!t.seen) continue;
    char d[48];
    snprintf(d, sizeof d, "%s  SA %u/#%u", tankFluidName(t.fluidType),
             (unsigned)t.source, (unsigned)t.instance);
    fill(DEV_TANK, t.source, t.instance, d);
  }

  for (int i = n; i < NM_MAX_ROWS; i++)
    if (nm_rows[i].btn) lv_obj_add_flag(nm_rows[i].btn, LV_OBJ_FLAG_HIDDEN);

  if (nm_info)
    lv_label_set_text(nm_info, n
        ? "Tap a row to name or hide it. Hidden devices are left out of alarms too."
        : "Nothing has reported a tank or DC status yet.");
}

inline lv_obj_t* namesScreenCreate() {
  lv_obj_t* scr = lv_obj_create(NULL);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* title = lv_label_create(scr);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
  lv_label_set_text(title, "Name Tanks & Batteries");
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 14, 8);

  lv_obj_t* back = lv_btn_create(scr);               // >>> v9: lv_button_create
  lv_obj_set_size(back, 100, 40);
  lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -14, 6);
  lv_obj_add_event_cb(back, nm_onBack, LV_EVENT_CLICKED, NULL);
  lv_obj_t* bl = lv_label_create(back); lv_label_set_text(bl, "Back"); lv_obj_center(bl);

  nm_info = lv_label_create(scr);
  lv_obj_set_style_text_font(nm_info, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(nm_info, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_label_set_text(nm_info, "");
  lv_obj_align(nm_info, LV_ALIGN_TOP_LEFT, 14, 44);

  // Scrolling container of pre-built rows. Everything below is allocated ONCE.
  const int W = lv_disp_get_hor_res(NULL) - 28;
  const int H = lv_disp_get_ver_res(NULL) - 76;
  nm_cont = lv_obj_create(scr);
  lv_obj_set_size(nm_cont, W, H);
  lv_obj_align(nm_cont, LV_ALIGN_TOP_LEFT, 14, 66);
  lv_obj_set_style_pad_all(nm_cont, 4, 0);

  const int rowH = 38;
  for (int i = 0; i < NM_MAX_ROWS; i++) {
    lv_obj_t* b = lv_btn_create(nm_cont);
    lv_obj_set_size(b, W - 24, rowH);
    lv_obj_set_pos(b, 0, i * (rowH + 4));
    lv_obj_set_style_bg_color(b, lv_palette_darken(LV_PALETTE_GREY, 4), 0);
    lv_obj_add_event_cb(b, nm_onPick, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* t = lv_label_create(b);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(t, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(t, W - 40);
    lv_label_set_text(t, "");
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);

    nm_rows[i].btn = b;
    nm_rows[i].text = t;
  }

  // ── editor, over the list ────────────────────────────────────────────────
  nm_edit = lv_obj_create(scr);
  lv_obj_set_size(nm_edit, lv_disp_get_hor_res(NULL) - 60, 130);
  lv_obj_align(nm_edit, LV_ALIGN_TOP_MID, 0, 68);
  lv_obj_add_flag(nm_edit, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(nm_edit, LV_OBJ_FLAG_SCROLLABLE);

  nm_who = lv_label_create(nm_edit);
  lv_obj_set_style_text_font(nm_who, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(nm_who, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_label_set_text(nm_who, "");
  lv_obj_align(nm_who, LV_ALIGN_TOP_LEFT, 0, 0);

  { lv_obj_t* l = lv_label_create(nm_edit);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_label_set_text(l, "Hide (also silences its alarms)");
    lv_obj_align(l, LV_ALIGN_TOP_RIGHT, -70, 0); }
  nm_hide = lv_switch_create(nm_edit);
  lv_obj_set_size(nm_hide, 56, 28);
  lv_obj_align(nm_hide, LV_ALIGN_TOP_RIGHT, 0, -2);

  nm_ta = lv_textarea_create(nm_edit);
  lv_textarea_set_one_line(nm_ta, true);
  lv_textarea_set_max_length(nm_ta, DEV_NAME_MAX - 1);
  lv_obj_set_width(nm_ta, lv_disp_get_hor_res(NULL) - 320);
  lv_obj_align(nm_ta, LV_ALIGN_BOTTOM_LEFT, 0, 0);

  { lv_obj_t* b = lv_btn_create(nm_edit);
    lv_obj_set_size(b, 110, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, -120, 0);
    lv_obj_add_event_cb(b, nm_onSave, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b); lv_label_set_text(l, "Save"); lv_obj_center(l); }
  { lv_obj_t* b = lv_btn_create(nm_edit);
    lv_obj_set_size(b, 110, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(b, nm_onCancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b); lv_label_set_text(l, "Cancel"); lv_obj_center(l); }

  // Created last so it renders above the list and the editor panel.
  nm_kb = lv_keyboard_create(scr);
  lv_obj_add_flag(nm_kb, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_event_cb(nm_kb, nm_onSave,   LV_EVENT_READY,  NULL);
  lv_obj_add_event_cb(nm_kb, nm_onCancel, LV_EVENT_CANCEL, NULL);
  return scr;
}
