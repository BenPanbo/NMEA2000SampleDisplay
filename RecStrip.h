/* ============================================================================
 * RecStrip.h  -  the recording strip along the bottom of the main screen
 *
 * One line, always there: whether the bus is being recorded, and the few
 * numbers that say it is going well - how long, how big, which part, how
 * fast, and whether the parts are getting uploaded.
 *
 * It is permanent rather than appearing with a recording for two reasons.
 * A strip that comes and goes moves every tab's layout under the skipper's
 * eyes. And the states that matter most are the ones where nothing is being
 * recorded: the day the card failed to mount, the only sign at the helm was
 * the absence of something. "NO CARD" in red now has somewhere to be.
 *
 * It lives on the main screen, not the top layer, so screenshots include it.
 * The tabs make room through hdrContentH() (Header.h, HDR_FOOT_H).
 *
 * Text is only set when it has changed: with LVGL_PORT_FULL_REFRESH any
 * invalidation redraws the whole panel.
 * ============================================================================ */
#pragma once
#include <lvgl.h>
#include <WiFi.h>
#include "Header.h"
#include "Recorder.h"
#include "AutoLog.h"
#include "Cloud.h"
#include "Storage.h"

inline lv_obj_t* rs_strip = nullptr;
inline lv_obj_t* rs_dot   = nullptr;
inline lv_obj_t* rs_left  = nullptr;
inline lv_obj_t* rs_right = nullptr;

inline void recStripCreate(lv_obj_t* parent) {
  rs_strip = lv_obj_create(parent);
  lv_obj_set_size(rs_strip, hdrW(), HDR_FOOT_H);
  lv_obj_set_pos(rs_strip, 0, hdrH() - HDR_FOOT_H);
  lv_obj_clear_flag(rs_strip, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(rs_strip, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_radius(rs_strip, 0, 0);
  lv_obj_set_style_border_width(rs_strip, 0, 0);
  lv_obj_set_style_pad_all(rs_strip, 0, 0);
  lv_obj_set_style_bg_color(rs_strip, lv_color_hex(0x10151c), 0);
  lv_obj_set_style_bg_opa(rs_strip, LV_OPA_COVER, 0);

  rs_dot = lv_obj_create(rs_strip);
  lv_obj_set_size(rs_dot, 14, 14);
  lv_obj_align(rs_dot, LV_ALIGN_LEFT_MID, 10, 0);
  lv_obj_set_style_radius(rs_dot, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(rs_dot, 0, 0);
  lv_obj_clear_flag(rs_dot, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(rs_dot, lv_palette_main(LV_PALETTE_GREY), 0);

  rs_left = lv_label_create(rs_strip);
  lv_obj_set_style_text_font(rs_left, &lv_font_montserrat_18, 0);
  lv_obj_align(rs_left, LV_ALIGN_LEFT_MID, 32, 0);
  lv_label_set_text(rs_left, "");

  rs_right = lv_label_create(rs_strip);
  lv_obj_set_style_text_font(rs_right, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(rs_right, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_obj_align(rs_right, LV_ALIGN_RIGHT_MID, -10, 0);
  lv_label_set_text(rs_right, "");
}

// m:ss below an hour, h:mm:ss above.
inline void rs_hms(char* out, size_t n, uint32_t s) {
  if (s >= 3600) snprintf(out, n, "%lu:%02lu:%02lu", (unsigned long)(s / 3600), (unsigned long)(s % 3600 / 60), (unsigned long)(s % 60));
  else           snprintf(out, n, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

inline void rs_size(char* out, size_t n, uint64_t b) {
  if (b >= 1048576ULL) snprintf(out, n, "%.1f MB", (double)b / 1048576.0);
  else                 snprintf(out, n, "%lu KB", (unsigned long)(b / 1024));
}

// tone: 0 quiet (grey), 1 recording (red dot, white text), 2 trouble (red), 3 about to change (amber)
inline void recStripUpdate() {
  if (!rs_strip) return;
  char left[96], right[40];
  int tone = 0;
  const char* as = g_auto.state;

  if (g_rec.active) {
    char t[16], z[16];
    rs_hms(t, sizeof(t), (uint32_t)((esp_timer_get_time() - g_rec.startUs) / 1000000));
    rs_size(z, sizeof(z), g_rec.bytes);
    tone = 1;
    if (g_rec.autoTrip) {
      if (!strcmp(as, "stopping") && g_auto.countdownS)
        snprintf(left, sizeof(left), "REC  %s   %s   part %lu   boat stopped, closes in %lus",
                 t, z, (unsigned long)g_rec.part, (unsigned long)g_auto.countdownS);
      else
        snprintf(left, sizeof(left), "REC  %s   %s   part %lu   %lu msg/s",
                 t, z, (unsigned long)g_rec.part, (unsigned long)g_rec.fps);
    } else {
      snprintf(left, sizeof(left), "REC manual  %s   %s   %lu msg/s", t, z, (unsigned long)g_rec.fps);
    }
    if (g_rec.drops) { size_t l = strlen(left); snprintf(left + l, sizeof(left) - l, "   %lu dropped", (unsigned long)g_rec.drops); }
  } else if (!g_fsReady) {
    snprintf(left, sizeof(left), "NO CARD - not recording"); tone = 2;
  } else if (!strcmp(as, "retrying")) {
    snprintf(left, sizeof(left), "Recorder fault - trying again in %lus", (unsigned long)g_auto.countdownS); tone = 2;
  } else if (g_rec.lastError[0] && strcmp(as, "waiting")) {
    snprintf(left, sizeof(left), "Not recording - %.60s", g_rec.lastError); tone = 2;
  } else if (!strcmp(as, "starting")) {
    snprintf(left, sizeof(left), "Under way - recording starts in %lus", (unsigned long)g_auto.countdownS); tone = 3;
  } else if (!strcmp(as, "held")) {
    snprintf(left, sizeof(left), "Not recording - held after a manual stop");
  } else if (!strcmp(as, "off")) {
    snprintf(left, sizeof(left), "Not recording - automatic recording is off");
  } else {
    snprintf(left, sizeof(left), "Not recording - waiting for the boat to move");
  }

  if (!g_fsReady)                                 right[0] = 0;
  else if (WiFi.status() != WL_CONNECTED)         snprintf(right, sizeof(right), g_cloud.pending ? "No WiFi - %lu to upload" : "No WiFi", (unsigned long)g_cloud.pending);
  else if (!strcmp(g_cloud.state, "uploading"))   snprintf(right, sizeof(right), "Uploading %lu%%", (unsigned long)(g_cloud.chunks ? 100UL * g_cloud.chunk / g_cloud.chunks : 0));
  else if (!strcmp(g_cloud.state, "error"))       snprintf(right, sizeof(right), "Upload failed - will retry");
  else if (g_cloud.pending)                       snprintf(right, sizeof(right), "%lu to upload", (unsigned long)g_cloud.pending);
  else                                            snprintf(right, sizeof(right), "Uploads up to date");

  static char lastL[96] = "\x01", lastR[40] = "\x01";
  static int  lastTone = -1;
  if (strcmp(left, lastL))  { strlcpy(lastL, left, sizeof(lastL));  lv_label_set_text(rs_left, left); }
  if (strcmp(right, lastR)) { strlcpy(lastR, right, sizeof(lastR)); lv_label_set_text(rs_right, right); lv_obj_align(rs_right, LV_ALIGN_RIGHT_MID, -10, 0); }
  if (tone != lastTone) {
    lastTone = tone;
    lv_color_t dot = tone == 1 || tone == 2 ? lv_palette_main(LV_PALETTE_RED)
                   : tone == 3 ? lv_palette_main(LV_PALETTE_AMBER) : lv_palette_main(LV_PALETTE_GREY);
    lv_color_t txt = tone == 1 ? lv_color_white()
                   : tone == 2 ? lv_palette_lighten(LV_PALETTE_RED, 1)
                   : tone == 3 ? lv_palette_main(LV_PALETTE_AMBER) : lv_palette_lighten(LV_PALETTE_GREY, 1);
    lv_obj_set_style_bg_color(rs_dot, dot, 0);
    lv_obj_set_style_text_color(rs_left, txt, 0);
  }
}
