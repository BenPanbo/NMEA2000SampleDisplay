/* ============================================================================
 * BusStatus.h  -  NMEA 2000 bus diagnostics screen
 *
 * Descendant of the OBD build's CanStatus.h, but the questions are different.
 * On OBD the only question was "is the ECU answering". On a backbone the
 * questions are "who is on this bus", "is anyone sending what I need", and "is
 * the wiring healthy" - and they have different answers and different fixes.
 *
 * Three sections, in the order you actually diagnose:
 *
 *   LINK    - TWAI driver state and the error counters. This is the layer that
 *             fails when a terminator is missing or a drop cable is crushed.
 *   TRAFFIC - raw frames vs successfully decoded messages, and our claimed
 *             source address. Frames arriving but nothing decoding means the
 *             wiring is fine and the problem is upstream.
 *   DEVICES - the device list the NMEA2000 library builds from address claims,
 *             so you can see the engine gateway is present but silent, which is
 *             a completely different problem from it not being there at all.
 *
 * The hint line at the bottom interprets the common combinations, because the
 * whole point of a diagnostics screen is to shorten the distance between a
 * symptom and the right cable.
 *
 * Cannot be compiled here; idiomatic LVGL v8 for on-hardware verification.
 * ============================================================================ */
#pragma once
#include <N2kDeviceList.h>
#include <lvgl.h>
#include "N2kState.h"
#include "driver/twai.h"

inline void (*busStatusOnBack)() = nullptr;
inline void bs_onBack(lv_event_t*) { if (busStatusOnBack) busStatusOnBack(); }

inline lv_obj_t* bs_link    = nullptr;
inline lv_obj_t* bs_err     = nullptr;
inline lv_obj_t* bs_traffic = nullptr;
inline lv_obj_t* bs_devices = nullptr;
inline lv_obj_t* bs_hint    = nullptr;

// Filled by the .ino, which owns the tNMEA2000 instance.
inline tN2kDeviceList* g_deviceList = nullptr;
inline uint32_t (*busGetBusOffCount)() = nullptr;

inline const char* bs_stateName(twai_state_t s) {
  switch (s) {
    case TWAI_STATE_STOPPED:    return "STOPPED";
    case TWAI_STATE_RUNNING:    return "RUNNING";
    case TWAI_STATE_BUS_OFF:    return "BUS_OFF";
    case TWAI_STATE_RECOVERING: return "RECOVERING";
    default:                    return "?";
  }
}

inline lv_obj_t* bs_line(lv_obj_t* scr, int y, const lv_font_t* f = &lv_font_montserrat_16) {
  lv_obj_t* l = lv_label_create(scr);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_width(l, lv_disp_get_hor_res(NULL) - 28);
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_align(l, LV_ALIGN_TOP_LEFT, 14, y);
  lv_label_set_text(l, "--");
  return l;
}

inline lv_obj_t* busStatusScreenCreate() {
  lv_obj_t* scr = lv_obj_create(NULL);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* title = lv_label_create(scr);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
  lv_label_set_text(title, "NMEA 2000 Bus");
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 14, 8);

  lv_obj_t* back = lv_btn_create(scr);                 // >>> v9: lv_button_create
  lv_obj_set_size(back, 100, 40);
  lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -14, 6);
  lv_obj_add_event_cb(back, bs_onBack, LV_EVENT_CLICKED, NULL);
  lv_obj_t* bl = lv_label_create(back); lv_label_set_text(bl, "Back"); lv_obj_center(bl);

  bs_link    = bs_line(scr, 56, &lv_font_montserrat_20);
  bs_err     = bs_line(scr, 84);
  bs_traffic = bs_line(scr, 112, &lv_font_montserrat_20);

  lv_obj_t* dh = lv_label_create(scr);
  lv_obj_set_style_text_font(dh, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(dh, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_label_set_text(dh, "DEVICES ON THE BUS");
  lv_obj_align(dh, LV_ALIGN_TOP_LEFT, 14, 148);

  bs_devices = bs_line(scr, 170);
  bs_hint    = bs_line(scr, 170 + 160);
  lv_obj_set_style_text_color(bs_hint, lv_palette_main(LV_PALETTE_GREY), 0);
  return scr;
}

inline void busStatusUpdate(const N2kState& s, uint32_t now) {
  if (!bs_link) return;

  twai_status_info_t st;
  bool ok = (twai_get_status_info(&st) == ESP_OK);

  // ── LINK ─────────────────────────────────────────────────────────────────
  if (ok) {
    uint32_t bo = busGetBusOffCount ? busGetBusOffCount() : 0;
    lv_label_set_text_fmt(bs_link, "Link: %s @ 250k    rxq %u  txq %u    bus-off events %u",
                          bs_stateName(st.state),
                          (unsigned)st.msgs_to_rx, (unsigned)st.msgs_to_tx, (unsigned)bo);
    lv_obj_set_style_text_color(bs_link,
        lv_palette_main(st.state == TWAI_STATE_RUNNING ? LV_PALETTE_GREEN : LV_PALETTE_RED), 0);

    lv_label_set_text_fmt(bs_err,
        "Errors  rx %u  tx %u  bus %u  missed %u  overrun %u  arb-lost %u",
        (unsigned)st.rx_error_counter, (unsigned)st.tx_error_counter,
        (unsigned)st.bus_error_count,  (unsigned)st.rx_missed_count,
        (unsigned)st.rx_overrun_count, (unsigned)st.arb_lost_count);
  } else {
    lv_label_set_text(bs_link, "Link: TWAI driver not installed");
    lv_obj_set_style_text_color(bs_link, lv_palette_main(LV_PALETTE_RED), 0);
    lv_label_set_text(bs_err, "");
  }

  // ── TRAFFIC ──────────────────────────────────────────────────────────────
  // Frames and decoded messages are shown separately on purpose: the ratio is
  // the single most diagnostic number on this screen.
  {
    const char* age;
    static char ageBuf[24];
    if (s.lastRxMs == 0) age = "never";
    else { snprintf(ageBuf, sizeof(ageBuf), "%.1f s ago",
                    (uint32_t)(now - s.lastRxMs) / 1000.0f); age = ageBuf; }

    if (s.ownSource == 255)
      lv_label_set_text_fmt(bs_traffic, "Traffic: %u frames, %u decoded    last %s    addr: claiming",
                            (unsigned)s.rxFrames, (unsigned)s.rxMsgs, age);
    else
      lv_label_set_text_fmt(bs_traffic, "Traffic: %u frames, %u decoded    last %s    our addr %u",
                            (unsigned)s.rxFrames, (unsigned)s.rxMsgs, age, (unsigned)s.ownSource);
    lv_obj_set_style_text_color(bs_traffic,
        lv_palette_main(s.rxMsgs > 0 ? LV_PALETTE_GREEN : LV_PALETTE_AMBER), 0);
  }

  // ── DEVICES ──────────────────────────────────────────────────────────────
  {
    char buf[512]; buf[0] = 0;
    int n = 0;
    if (g_deviceList) {
      for (uint8_t src = 0; src < 254 && n < 8; src++) {
        const tNMEA2000::tDevice* d = g_deviceList->FindDeviceBySource(src);
        if (!d) continue;
        const char* model = d->GetModelID();
        const char* mfg   = d->GetManufacturerInformation();
        char line[80];
        snprintf(line, sizeof(line), "%3u  %s%s%s\n", (unsigned)src,
                 model && model[0] ? model : "(unnamed)",
                 (mfg && mfg[0]) ? "  ~ " : "", (mfg && mfg[0]) ? mfg : "");
        strncat(buf, line, sizeof(buf) - strlen(buf) - 1);
        n++;
      }
    }
    if (!n) strncpy(buf, "(none seen yet - devices appear as they claim addresses)", sizeof(buf) - 1);
    lv_label_set_text(bs_devices, buf);
  }

  // ── hint ─────────────────────────────────────────────────────────────────
  const char* hint;
  if (!ok)
    hint = "Driver not installed: N2K bring-up failed at boot. Check the serial log.";
  else if (st.state == TWAI_STATE_BUS_OFF)
    hint = "BUS_OFF: the controller faulted off the bus. Usually a short between "
           "CAN-H and CAN-L, or a backbone with no terminators. Recovery retries "
           "automatically once the fault clears.";
  else if (s.rxFrames == 0 && st.bus_error_count == 0)
    hint = "No frames and no errors: the transceiver is not hearing anything. "
           "Check CAN-H/CAN-L are not swapped, that the drop cable is seated, and "
           "that the backbone has 120-ohm terminators at BOTH ends.";
  else if (s.rxFrames == 0 && st.bus_error_count > 0)
    hint = "Bus errors but no valid frames: wiring noise, or this is not a 250k "
           "bus. NMEA 2000 is always 250k; an engine J1939 bus at 250k will "
           "decode partially, a 500k bus not at all.";
  else if (s.rxMsgs == 0 && s.rxFrames > 0)
    hint = "Frames arriving but nothing decoding: the link is healthy and the "
           "traffic is not NMEA 2000 (proprietary J1939, most likely).";
  else if (st.rx_missed_count > 100)
    hint = "Frames are being dropped: the RX queue is overflowing. Raise "
           "N2K_TWAI_RX_QUEUE or check that the N2K task is not being starved.";
  else
    hint = "Bus healthy. If a value is missing, the sender for it is not "
           "transmitting: check DEVICES above for whether it is even present.";
  lv_label_set_text(bs_hint, hint);
}
