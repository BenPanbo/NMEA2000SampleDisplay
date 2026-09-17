/* ============================================================================
 * Screenshot.h  -  capture the screen to the microSD card as BMP
 *
 * WHERE THE PIXELS COME FROM
 * --------------------------
 * The obvious tool is lv_snapshot_take(), and it is the wrong one here. It
 * re-renders one object tree into a fresh buffer, which means (a) it needs
 * another 768 KB on top of the frame buffers we already have, and (b) it
 * captures lv_scr_act() ONLY - not lv_layer_top(), where the alarm banner, the
 * menu and the night dimmer live. A screenshot taken to document a shallow-water
 * alarm that does not contain the alarm banner is worthless.
 *
 * This board's LVGL port runs LVGL_PORT_AVOID_TEARING_MODE = 2, i.e. full-
 * refresh with triple buffering. In full-refresh mode LVGL composites the ENTIRE
 * screen - every layer, in final z-order - into its draw buffer each render.
 * So the composited frame we want already exists, costs no extra memory, and is
 * exactly what the user is looking at.
 *
 * The capture therefore forces a synchronous full redraw and then reads the
 * draw buffer:
 *
 *     lv_obj_invalidate(lv_scr_act());   // and the top layer
 *     lv_refr_now(disp);                 // render, synchronously, on this thread
 *     read disp->driver->draw_buf->buf_act
 *
 * >>> ON-HARDWARE VERIFY: with triple buffering, buf_act may already have been
 *     advanced to the NEXT buffer by the time lv_refr_now() returns, which would
 *     show up as a screenshot that is one frame stale (or, on the very first
 *     capture, mostly blank). If you see that, capture buf_act BEFORE the
 *     lv_refr_now() call instead of after - the pointer to grab is the one that
 *     was just rendered into. Everything else in this file is unaffected.
 *
 * MUST be called from the LVGL thread (a button callback qualifies, and the
 * screenshot button is the only caller). Calling it from another task would
 * race the renderer.
 *
 * WHY 24-BIT BMP
 * --------------
 * Uncompressed 24-bit BGR is the one raster format that every operating system,
 * image viewer and scripting library opens without argument. A 16-bit
 * BI_BITFIELDS BMP would halve the file (768 KB vs 1.15 MB) and some tools
 * render it wrong. PNG would be a quarter the size and needs a compressor we do
 * not have. For a file you pull off a card a handful of times, correctness
 * beats size. Conversion is done one row at a time, so no second full-screen
 * buffer is ever allocated.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <SD.h>
#include <lvgl.h>
#include "N2kLogger.h"      // g_sdReady, loggerNextName()

#if LV_COLOR_DEPTH != 16
#error "Screenshot.h assumes LV_COLOR_DEPTH 16 (RGB565); adjust ss_rowToBgr()."
#endif

inline char     g_ssLast[40]  = "";      // path of the most recent capture
inline uint32_t g_ssCount     = 0;

// ── time-lapse recording ────────────────────────────────────────────────────
// Deliberately NOT called "video". A 1.15 MB frame over SPI to an SD card takes
// on the order of a second, so anything approaching a real frame rate is off the
// table - this is a periodic still capture, and naming it honestly stops anyone
// expecting motion. Useful for showing an intermittent fault to someone who is
// not on the boat.
inline bool     g_ssRecording   = false;
inline uint32_t g_ssIntervalMs  = 5000;
inline uint32_t g_ssNextMs      = 0;
inline uint32_t g_ssRecFrames   = 0;
inline char     g_ssRecDir[24]  = "";

// ── BMP headers ─────────────────────────────────────────────────────────────
// Written byte-by-byte in little-endian rather than by dumping a packed struct:
// BMP's 14-byte file header leaves every following field misaligned, and a
// struct would need packing pragmas to be correct anyway.
inline void ss_u16(uint8_t* p, uint16_t v) { p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; }
inline void ss_u32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}

// One RGB565 row -> BGR888, which is the byte order BMP stores.
inline void ss_rowToBgr(const uint16_t* src, uint8_t* dst, int w) {
  for (int x = 0; x < w; x++) {
    uint16_t c = src[x];
#if LV_COLOR_16_SWAP
    c = (uint16_t)((c >> 8) | (c << 8));
#endif
    uint8_t r5 = (c >> 11) & 0x1F, g6 = (c >> 5) & 0x3F, b5 = c & 0x1F;
    // Replicate the high bits into the low ones so full-scale stays full-scale:
    // (v << 3) alone would cap white at 248 and tint every screenshot.
    dst[x * 3 + 0] = (uint8_t)((b5 << 3) | (b5 >> 2));
    dst[x * 3 + 1] = (uint8_t)((g6 << 2) | (g6 >> 4));
    dst[x * 3 + 2] = (uint8_t)((r5 << 3) | (r5 >> 2));
  }
}

// ── the capture ─────────────────────────────────────────────────────────────
// `path` is written to; returns false and leaves a reason in the serial log on
// any failure. Never partially succeeds: a truncated BMP is deleted rather than
// left on the card looking like a valid capture.
inline bool screenshotToFile(const char* path) {
  if (!g_sdReady) { Serial.println("[shot] no SD card"); return false; }

  lv_disp_t* disp = lv_disp_get_default();
  if (!disp || !disp->driver || !disp->driver->draw_buf) {
    Serial.println("[shot] no display driver");
    return false;
  }

  const int w = lv_disp_get_hor_res(disp);
  const int h = lv_disp_get_ver_res(disp);

  // Force a synchronous full-screen composite. Invalidating the top layer as
  // well as the screen is what pulls the menu, the alarm banner and the night
  // dimmer into the capture.
  lv_obj_invalidate(lv_scr_act());
  lv_obj_invalidate(lv_layer_top());
  lv_refr_now(disp);

  const uint16_t* fb = (const uint16_t*)disp->driver->draw_buf->buf_act;
  if (!fb) { Serial.println("[shot] draw buffer is null"); return false; }
  // In full-refresh mode the draw buffer is the whole screen. If the port is
  // ever reconfigured to a partial buffer this assumption breaks, and a partial
  // buffer would be silently captured as garbage - so check rather than trust.
  if (disp->driver->draw_buf->size < (uint32_t)(w * h)) {
    Serial.printf("[shot] draw buffer is partial (%u px < %d) - needs LVGL_PORT_FULL_REFRESH\n",
                  (unsigned)disp->driver->draw_buf->size, w * h);
    return false;
  }

  const uint32_t rowBytes = (uint32_t)w * 3;
  const uint32_t padBytes = (4 - (rowBytes % 4)) % 4;       // BMP rows are 4-byte aligned
  const uint32_t imgBytes = (rowBytes + padBytes) * (uint32_t)h;

  File f = SD.open(path, FILE_WRITE);
  if (!f) { Serial.printf("[shot] cannot create %s\n", path); return false; }

  uint8_t hdr[54] = { 0 };
  hdr[0] = 'B'; hdr[1] = 'M';
  ss_u32(hdr + 2,  54 + imgBytes);      // file size
  ss_u32(hdr + 10, 54);                 // pixel data offset
  ss_u32(hdr + 14, 40);                 // DIB header size (BITMAPINFOHEADER)
  ss_u32(hdr + 18, (uint32_t)w);
  ss_u32(hdr + 22, (uint32_t)h);        // positive = bottom-up rows
  ss_u16(hdr + 26, 1);                  // planes
  ss_u16(hdr + 28, 24);                 // bits per pixel
  ss_u32(hdr + 34, imgBytes);
  ss_u32(hdr + 38, 2835);               // 72 DPI, in pixels/metre
  ss_u32(hdr + 42, 2835);
  if (f.write(hdr, sizeof hdr) != sizeof hdr) {
    Serial.println("[shot] header write failed");
    f.close(); SD.remove(path); return false;
  }

  // Rows are converted bottom-up into a PSRAM staging buffer and flushed in
  // large blocks. The first version wrote each 2400-byte row straight to the
  // card - 480 separate File::write() calls per frame, each carrying VFS and
  // FatFs overhead, which made a capture slow enough to visibly stall the UI.
  // Batching cuts that to about 36 writes. The buffer is allocated per call and
  // released immediately, so it costs nothing when not capturing.
  const uint32_t stride = rowBytes + padBytes;
  uint32_t chunkRows = 32768 / stride;                 // ~32 KB per write
  if (chunkRows < 1) chunkRows = 1;
  uint8_t* buf = (uint8_t*)heap_caps_malloc(stride * chunkRows, MALLOC_CAP_SPIRAM);
  if (!buf) {                                          // fall back to one row
    chunkRows = 1;
    buf = (uint8_t*)malloc(stride);
  }
  if (!buf) { Serial.println("[shot] no memory for row buffer"); f.close(); SD.remove(path); return false; }

  bool ok = true;
  uint32_t inBuf = 0;
  for (int y = h - 1; y >= 0 && ok; y--) {
    uint8_t* dst = buf + inBuf * stride;
    ss_rowToBgr(fb + (uint32_t)y * w, dst, w);
    if (padBytes) memset(dst + rowBytes, 0, padBytes);
    if (++inBuf == chunkRows) {
      if (f.write(buf, stride * inBuf) != stride * inBuf) ok = false;
      inBuf = 0;
    }
  }
  if (ok && inBuf) {                                   // trailing partial block
    if (f.write(buf, stride * inBuf) != stride * inBuf) ok = false;
  }
  heap_caps_free(buf);

  if (!ok) {
    Serial.printf("[shot] write failed (card full?) - removing %s\n", path);
    f.close(); SD.remove(path);
    return false;
  }
  f.flush();
  f.close();
  Serial.printf("[shot] saved %s (%dx%d, %u bytes)\n", path, w, h, (unsigned)(54 + imgBytes));
  return true;
}

// One-shot capture into /shots, auto-numbered.
inline bool screenshotTake() {
  if (!g_sdReady) return false;
  char path[40];
  loggerNextName("/shots", "bmp", path, sizeof path);
  if (!screenshotToFile(path)) return false;
  snprintf(g_ssLast, sizeof g_ssLast, "%s", path);
  g_ssCount++;
  return true;
}

// ── time-lapse ──────────────────────────────────────────────────────────────
// Each run gets its own numbered directory so sequences never interleave.
inline bool screenshotRecordStart(uint32_t intervalMs = 5000) {
  if (!g_sdReady || g_ssRecording) return g_ssRecording;
  if (!SD.exists("/shots")) SD.mkdir("/shots");
  for (int i = 1; i < 1000; i++) {
    snprintf(g_ssRecDir, sizeof g_ssRecDir, "/shots/rec%03d", i);
    if (!SD.exists(g_ssRecDir)) break;
  }
  if (!SD.mkdir(g_ssRecDir)) { Serial.printf("[shot] cannot mkdir %s\n", g_ssRecDir); return false; }

  g_ssIntervalMs = intervalMs < 1000 ? 1000 : intervalMs;   // see the note above on rate
  g_ssRecFrames  = 0;
  g_ssNextMs     = millis();
  g_ssRecording  = true;
  Serial.printf("[shot] recording -> %s every %u ms\n", g_ssRecDir, (unsigned)g_ssIntervalMs);
  return true;
}

inline void screenshotRecordStop() {
  if (!g_ssRecording) return;
  g_ssRecording = false;
  Serial.printf("[shot] recording stopped: %s, %u frames\n", g_ssRecDir, (unsigned)g_ssRecFrames);
}

// Called from the UI tick - LVGL thread, which is where capture must happen.
inline void screenshotRecordTick(uint32_t now) {
  if (!g_ssRecording) return;
  if ((int32_t)(now - g_ssNextMs) < 0) return;

  char path[64];
  snprintf(path, sizeof path, "%s/%04u.bmp", g_ssRecDir, (unsigned)g_ssRecFrames);

  // Tolerate transient failures. Stopping the whole recording on the FIRST bad
  // frame is why a session could end after a couple of images: one slow or
  // busy write ended it silently. A card that is genuinely full or removed will
  // fail every time and trip the counter almost immediately anyway.
  static uint8_t consecutiveFails = 0;
  if (screenshotToFile(path)) {
    g_ssRecFrames++;
    consecutiveFails = 0;
  } else if (++consecutiveFails >= 3) {
    Serial.println("[shot] three consecutive capture failures - stopping recording");
    consecutiveFails = 0;
    screenshotRecordStop();
    return;
  }

  // Schedule from NOW rather than by adding the interval to the previous
  // deadline. A capture can take longer than the interval on a slow card, and
  // deadline-stacking would then queue captures back-to-back forever and starve
  // the UI. Drifting slightly is the right trade here.
  g_ssNextMs = millis() + g_ssIntervalMs;
}

inline void screenshotStatus(char* out, size_t n) {
  if (!g_sdReady)          snprintf(out, n, "no SD card");
  else if (g_ssRecording)  snprintf(out, n, "REC %s  %u frames", g_ssRecDir, (unsigned)g_ssRecFrames);
  else if (g_ssLast[0])    snprintf(out, n, "%s", g_ssLast);
  else                     snprintf(out, n, "");
}
