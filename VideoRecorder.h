/* ============================================================================
 * VideoRecorder.h  -  real MJPEG/AVI screen recording to the microSD
 *
 * Replaces the time-lapse BMP sequence. That was honest about its limits but it
 * was not video: a raw 800x480 frame is 1.15 MB, and pushing that over SPI to an
 * SD card takes about a second, so anything near a frame rate was impossible.
 *
 * WHY MJPEG, AND WHY THIS IS THE ONLY OPTION THAT WORKS HERE
 * ---------------------------------------------------------
 * Compressing each frame to JPEG takes a 1.15 MB frame down to roughly 40-70 KB
 * - a 20-30x reduction - which turns the SD write from the bottleneck into
 * nothing. MJPEG is simply a sequence of complete JPEG frames, so there are no
 * inter-frame dependencies to track, no bitrate control, and a recording that
 * loses power mid-file still plays up to the last whole frame.
 *
 * The catch, stated plainly: the ESP32-S3 has NO hardware JPEG encoder (the P4
 * does). This is a software encode, and it runs on the LVGL thread because that
 * is where the frame buffer can safely be read. Recording therefore visibly
 * slows the UI. That is an acceptable trade for a diagnostic capture and a bad
 * one for leaving on all day, which is why the status line turns red while it
 * runs.
 *
 * Frames are fed to the encoder as RGB565 straight from LVGL's draw buffer -
 * JPEGENC takes that format natively, so there is no colour conversion pass and
 * no second full-screen buffer.
 *
 * ── AVI CONTAINER ───────────────────────────────────────────────────────────
 * Plain uncompressed-index AVI, which every player opens:
 *
 *   RIFF....AVI
 *     LIST....hdrl
 *       avih  (56)   main header   - total frames patched on close
 *       LIST....strl
 *         strh (56)  stream header - length patched on close
 *         strf (40)  BITMAPINFOHEADER, biCompression 'MJPG'
 *     LIST....movi
 *       00dc <len> <jpeg>   ... one chunk per frame, padded to even
 *     idx1 <len>   index: one 16-byte entry per frame
 *
 * Four fields are only knowable at the end (RIFF size, movi size, frame count,
 * stream length) so they are patched by seeking back on close - the same
 * approach as TrackFile.h, and with the same consequence: a recording cut short
 * by a power failure has a zero frame count. Unlike a track there is no way to
 * recover that from file size alone, so `--` a truncated AVI may need a repair
 * pass in a desktop tool. The index is what most players actually use, and it
 * is written last.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <JPEGENC.h>
#include <SD.h>
#include <esp_heap_caps.h>
#include <lvgl.h>
#include "N2kLogger.h"      // g_sdReady, loggerNextName()

#if LV_COLOR_DEPTH != 16
#error "VideoRecorder.h feeds LVGL's buffer to the encoder as RGB565."
#endif

// Target interval between frames. 200 ms (5 fps) is a realistic starting point:
// software JPEG of 800x480 on an S3 lands in the low hundreds of milliseconds,
// so asking for much more just means every frame is late. The recorder measures
// the real rate and writes THAT into the AVI header, so playback speed matches
// what actually happened rather than what was requested.
#ifndef VID_INTERVAL_MS
#define VID_INTERVAL_MS 200
#endif

// Encoded-frame scratch. 800x480 at medium quality is well under 100 KB; 192 KB
// leaves room for a busy chart frame at high quality. Lives in PSRAM.
// Encode quality. This is the main lever on frame rate: measured on hardware,
// 800x480 at JPEGE_Q_MED costs roughly 0.7 s per frame on the S3, giving about
// 1.1 fps. JPEGE_Q_LOW is materially faster for a modest loss of detail, which
// is usually the right trade for a screen recording of flat UI panels.
#ifndef VID_QUALITY
#define VID_QUALITY JPEGE_Q_MED
#endif

#ifndef VID_JPEG_BUF
#define VID_JPEG_BUF (192 * 1024)
#endif

// Bounds both a runaway recording and the in-memory index (8 bytes per frame).
// 3000 frames is ~10 minutes at 5 fps for 24 KB - long enough for any
// diagnostic clip, and it keeps PSRAM free for the chart pools.
#ifndef VID_MAX_FRAMES
#define VID_MAX_FRAMES 3000
#endif

inline bool     g_vidRecording = false;
inline File     g_vidFile;
inline char     g_vidName[32] = "";
inline uint32_t g_vidFrames   = 0;
inline uint32_t g_vidNextMs   = 0;
inline uint32_t g_vidStartMs  = 0;
inline uint32_t g_vidBytes    = 0;
inline uint32_t g_vidLastEncMs = 0;     // last frame's encode time, for the UI
inline uint32_t g_vidMaxFrame  = 0;     // largest encoded frame, for the header
inline uint8_t* g_vidJpegBuf  = nullptr;
inline uint32_t* g_vidIndex   = nullptr;   // per-frame (offset,size) pairs
inline int      g_vidW = 0, g_vidH = 0;

// ── little-endian helpers ───────────────────────────────────────────────────
inline void vidU32(uint8_t* p, uint32_t v) {
  p[0]=v&0xFF; p[1]=(v>>8)&0xFF; p[2]=(v>>16)&0xFF; p[3]=(v>>24)&0xFF;
}
inline void vidU16(uint8_t* p, uint16_t v) { p[0]=v&0xFF; p[1]=(v>>8)&0xFF; }

// Byte offsets of the fields patched on close, measured from the file start.
//
// These were hand-counted first and three of the six were wrong: dwRate landed
// on dwScale (playback at 1 fps), the movi size patched into the middle of the
// LIST tag, and the header buffer was eight bytes too long, so eight zero bytes
// were written between the header and the first frame - an AVI no player opens.
// They are now verified against a byte-by-byte model of the writer below, and
// vidWriteHeader() asserts at runtime that it emitted exactly VID_MOVI_DATA
// bytes, so editing the layout without updating these fails loudly.
static const uint32_t VID_OFF_RIFF_SIZE   = 4;
static const uint32_t VID_OFF_USEC_FRAME  = 32;   // avih dwMicroSecPerFrame
static const uint32_t VID_OFF_TOTALFRAMES = 48;   // avih dwTotalFrames
static const uint32_t VID_OFF_AVIH_BUFSIZE = 60;  // avih dwSuggestedBufferSize
static const uint32_t VID_OFF_STRH_SCALE  = 128;  // strh dwScale
static const uint32_t VID_OFF_STRH_RATE   = 132;  // strh dwRate
static const uint32_t VID_OFF_STRH_BUFSIZE = 144; // strh dwSuggestedBufferSize
static const uint32_t VID_OFF_STRH_LENGTH = 140;  // strh dwLength
static const uint32_t VID_OFF_MOVI_SIZE   = 216;  // LIST size of movi
static const uint32_t VID_MOVI_DATA       = 224;  // first frame chunk starts here

inline void vidWriteHeader(File& f, int w, int h, uint32_t usecPerFrame,
                           uint32_t totalFrames, uint32_t moviBytes) {
  uint8_t hdr[VID_MOVI_DATA];
  memset(hdr, 0, sizeof hdr);
  uint8_t* p = hdr;
  auto tag = [&](const char* s) { memcpy(p, s, 4); p += 4; };
  auto u32 = [&](uint32_t v) { vidU32(p, v); p += 4; };

  // 216 = "AVI " + the whole hdrl LIST + the movi LIST header. Patched again on
  // close from the real file size, but correct here so a truncated recording is
  // still approximately right.
  tag("RIFF"); u32(216 + moviBytes);
  tag("AVI ");

  tag("LIST"); u32(4 + 8 + 56 + 8 + 4 + 8 + 56 + 8 + 40);   // hdrl
  tag("hdrl");
  tag("avih"); u32(56);
    u32(usecPerFrame);      // dwMicroSecPerFrame          <- offset 32
    u32(0);                 // dwMaxBytesPerSec
    u32(0);                 // dwPaddingGranularity
    u32(0x10);              // dwFlags: AVIF_HASINDEX
    u32(totalFrames);       // dwTotalFrames               <- offset 48
    u32(0);                 // dwInitialFrames
    u32(1);                 // dwStreams
    u32(0);                 // dwSuggestedBufferSize
    u32((uint32_t)w); u32((uint32_t)h);
    u32(0); u32(0); u32(0); u32(0);

  tag("LIST"); u32(4 + 8 + 56 + 8 + 40);            // strl
  tag("strl");
  tag("strh"); u32(56);
    tag("vids"); tag("MJPG");
    u32(0);                 // dwFlags
    vidU16(p, 0); p += 2;   // wPriority
    vidU16(p, 0); p += 2;   // wLanguage
    u32(0);                 // dwInitialFrames
    u32(1);                 // dwScale                     <- rate/scale = fps
    u32(usecPerFrame ? (1000000u / usecPerFrame) : 5);     // dwRate  <- offset 132
    u32(0);                 // dwStart
    u32(totalFrames);       // dwLength                    <- offset 140
    u32(0);                 // dwSuggestedBufferSize
    u32(0xFFFFFFFF);        // dwQuality
    u32(0);                 // dwSampleSize
    vidU16(p, 0); p += 2; vidU16(p, 0); p += 2;            // rcFrame left/top
    vidU16(p, (uint16_t)w); p += 2; vidU16(p, (uint16_t)h); p += 2;

  tag("strf"); u32(40);
    u32(40);                                   // biSize
    u32((uint32_t)w); u32((uint32_t)h);
    vidU16(p, 1); p += 2;                      // biPlanes
    vidU16(p, 24); p += 2;                     // biBitCount
    tag("MJPG");                               // biCompression
    u32((uint32_t)(w * h * 3));                // biSizeImage
    u32(0); u32(0); u32(0); u32(0);

  tag("LIST"); u32(4 + moviBytes);             // movi size     <- offset 216
  tag("movi");

  // The header must be exactly VID_MOVI_DATA bytes. If a field is ever added or
  // removed above without updating the constants, this catches it immediately
  // instead of producing a file that is silently unplayable.
  size_t written = (size_t)(p - hdr);
  if (written != VID_MOVI_DATA) {
    Serial.printf("[vid] BUG: header is %u bytes, expected %u - offsets stale\n",
                  (unsigned)written, (unsigned)VID_MOVI_DATA);
  }
  f.write(hdr, written);
}

// ── start / stop ────────────────────────────────────────────────────────────
inline bool videoRecordStart() {
  if (!g_sdReady || g_vidRecording) return g_vidRecording;

  lv_disp_t* disp = lv_disp_get_default();
  if (!disp || !disp->driver) return false;
  g_vidW = lv_disp_get_hor_res(disp);
  g_vidH = lv_disp_get_ver_res(disp);

  if (!g_vidJpegBuf)
    g_vidJpegBuf = (uint8_t*)heap_caps_malloc(VID_JPEG_BUF, MALLOC_CAP_SPIRAM);
  if (!g_vidIndex)
    g_vidIndex = (uint32_t*)heap_caps_malloc(VID_MAX_FRAMES * 2 * sizeof(uint32_t),
                                             MALLOC_CAP_SPIRAM);
  if (!g_vidJpegBuf || !g_vidIndex) {
    Serial.println("[vid] no PSRAM for encode buffer / index");
    return false;
  }

  loggerNextName("/video", "avi", g_vidName, sizeof g_vidName);
  g_vidFile = SD.open(g_vidName, FILE_WRITE);
  if (!g_vidFile) { Serial.printf("[vid] cannot create %s\n", g_vidName); return false; }

  vidWriteHeader(g_vidFile, g_vidW, g_vidH, VID_INTERVAL_MS * 1000u, 0, 0);
  g_vidFrames   = 0;
  g_vidBytes    = 0;
  g_vidMaxFrame = 0;
  g_vidStartMs  = millis();
  g_vidNextMs   = g_vidStartMs;
  g_vidRecording = true;
  Serial.printf("[vid] recording -> %s (%dx%d MJPEG)\n", g_vidName, g_vidW, g_vidH);
  return true;
}

inline void videoRecordStop() {
  if (!g_vidRecording) return;
  g_vidRecording = false;

  // ── index ────────────────────────────────────────────────────────────────
  // Written last because it needs every frame's offset. Most players seek with
  // it; without it they must scan the whole file.
  { uint8_t e[16];
    uint32_t idxBytes = g_vidFrames * 16;
    uint8_t t[8]; memcpy(t, "idx1", 4); vidU32(t + 4, idxBytes);
    g_vidFile.write(t, 8);
    for (uint32_t i = 0; i < g_vidFrames; i++) {
      memcpy(e, "00dc", 4);
      vidU32(e + 4, 0x10);                       // AVIIF_KEYFRAME - all of them are
      vidU32(e + 8, g_vidIndex[i * 2]);          // offset from the movi LIST
      vidU32(e + 12, g_vidIndex[i * 2 + 1]);     // size
      g_vidFile.write(e, 16);
    }
    g_vidBytes += 0;                             // idx1 sits outside movi
  }

  // ── patch the four fields only knowable now ──────────────────────────────
  // The real frame rate is measured, not assumed: if the encoder could only
  // manage 3 fps, writing 5 fps into the header would play the recording back
  // 1.7x too fast and make every judgement from it wrong.
  uint32_t elapsedMs = millis() - g_vidStartMs;
  uint32_t usecPerFrame = (g_vidFrames > 1 && elapsedMs > 0)
                        ? (uint32_t)((uint64_t)elapsedMs * 1000ull / g_vidFrames)
                        : VID_INTERVAL_MS * 1000u;

  // FLUSH BEFORE ASKING FOR THE SIZE. File::size() reports what has reached the
  // card, and frames are only flushed every 25th - so this returned a value
  // short by up to a batch of frames, and the RIFF size went into the file too
  // small. ffmpeg and VLC ignore that field and scan the chunks anyway; strict
  // players (QuickTime/AVFoundation) read it as a truncated file and refuse.
  g_vidFile.flush();
  uint32_t fileSize = g_vidFile.size();

  uint8_t v[4];
  auto patch = [&](uint32_t off, uint32_t val) {
    if (g_vidFile.seek(off)) { vidU32(v, val); g_vidFile.write(v, 4); }
  };
  patch(VID_OFF_RIFF_SIZE,   fileSize - 8);
  patch(VID_OFF_USEC_FRAME,  usecPerFrame);
  patch(VID_OFF_TOTALFRAMES, g_vidFrames);
  patch(VID_OFF_STRH_LENGTH, g_vidFrames);
  patch(VID_OFF_MOVI_SIZE,   4 + g_vidBytes);

  // Frame rate is the RATIO dwRate/dwScale, which is exactly why AVI stores two
  // numbers. Setting dwRate = 1000000/usecPerFrame with integer division threw
  // the fraction away: a real 1.10 fps recording became dwRate=1, dwScale=1,
  // i.e. 1 fps, and played back 10% slow. Scale in microseconds against a rate
  // of one million keeps the measured value intact.
  if (usecPerFrame) {
    patch(VID_OFF_STRH_SCALE, usecPerFrame);
    patch(VID_OFF_STRH_RATE,  1000000u);
  }

  // Largest frame seen. Strict demuxers use this to size their read buffer, and
  // some refuse a stream that declares zero.
  patch(VID_OFF_AVIH_BUFSIZE, g_vidMaxFrame);
  patch(VID_OFF_STRH_BUFSIZE, g_vidMaxFrame);

  g_vidFile.flush();
  g_vidFile.close();
  Serial.printf("[vid] closed %s: %u frames, %.1f fps, %u KB\n",
                g_vidName, (unsigned)g_vidFrames,
                usecPerFrame ? 1000000.0 / usecPerFrame : 0.0,
                (unsigned)(fileSize / 1024));
}

// ── one frame ───────────────────────────────────────────────────────────────
// MUST run on the LVGL thread: it forces a synchronous composite and then reads
// LVGL's draw buffer. Same mechanism as the still screenshot, and the same
// reason it captures overlays (alarm banner, menu) that lv_snapshot would miss.
inline bool videoCaptureFrame() {
  lv_disp_t* disp = lv_disp_get_default();
  if (!disp || !disp->driver || !disp->driver->draw_buf) return false;

  lv_obj_invalidate(lv_scr_act());
  lv_obj_invalidate(lv_layer_top());
  lv_refr_now(disp);

  const uint16_t* fb = (const uint16_t*)disp->driver->draw_buf->buf_act;
  if (!fb) return false;
  if (disp->driver->draw_buf->size < (uint32_t)(g_vidW * g_vidH)) {
    Serial.println("[vid] partial draw buffer - needs LVGL_PORT_FULL_REFRESH");
    return false;
  }

  uint32_t t0 = millis();

  // STATIC, not on the stack. sizeof(JPEGENC) is 3264 bytes and this runs on
  // the LVGL task, whose stack is 6 KB total (LVGL_PORT_TASK_STACK_SIZE) and
  // already carries LVGL's renderer and the chart draw callback. Declaring the
  // encoder as a local overflowed that stack and rebooted the board the instant
  // recording started. Static storage is safe here because capture only ever
  // runs on the LVGL thread, one frame at a time.
  static JPEGENC   enc;
  JPEGENCODE jpe;                      // only 16 bytes, fine as a local

  if (enc.open(g_vidJpegBuf, VID_JPEG_BUF) != JPEGE_SUCCESS) return false;
  if (enc.encodeBegin(&jpe, g_vidW, g_vidH, JPEGE_PIXEL_RGB565,
                      JPEGE_SUBSAMPLE_420, VID_QUALITY) != JPEGE_SUCCESS) {
    enc.close();
    return false;
  }
  // Pitch is in BYTES per line, and RGB565 is two per pixel. Passing the pixel
  // count here yields a sheared image that still encodes without error.
  if (enc.addFrame(&jpe, (uint8_t*)fb, g_vidW * 2) != JPEGE_SUCCESS) {
    enc.close();
    return false;
  }
  int jpegSize = enc.close();
  g_vidLastEncMs = millis() - t0;
  if (jpegSize <= 0) return false;

  // AVI chunks must start on even boundaries.
  uint32_t pad = (jpegSize & 1) ? 1 : 0;
  uint8_t ch[8];
  memcpy(ch, "00dc", 4);
  vidU32(ch + 4, (uint32_t)jpegSize);

  // Offsets in idx1 are relative to the movi LIST's own size field.
  uint32_t offsetInMovi = 4 + g_vidBytes;
  if (g_vidFile.write(ch, 8) != 8) return false;
  if (g_vidFile.write(g_vidJpegBuf, jpegSize) != (size_t)jpegSize) return false;
  if (pad) { uint8_t z = 0; g_vidFile.write(&z, 1); }

  g_vidIndex[g_vidFrames * 2]     = offsetInMovi;
  g_vidIndex[g_vidFrames * 2 + 1] = (uint32_t)jpegSize;
  g_vidBytes += 8 + jpegSize + pad;
  if ((uint32_t)jpegSize > g_vidMaxFrame) g_vidMaxFrame = (uint32_t)jpegSize;
  g_vidFrames++;

  if (g_vidFrames % 25 == 0) g_vidFile.flush();
  return true;
}

// Called from the UI tick. Stops cleanly at the frame cap or on repeated
// failure, rather than filling the card or spinning on a dead write.
inline void videoRecordTick(uint32_t now) {
  if (!g_vidRecording) return;
  if ((int32_t)(now - g_vidNextMs) < 0) return;

  if (g_vidFrames >= VID_MAX_FRAMES) {
    Serial.println("[vid] frame cap reached");
    videoRecordStop();
    return;
  }

  static uint8_t fails = 0;
  if (videoCaptureFrame()) fails = 0;
  else if (++fails >= 3) {
    Serial.println("[vid] three consecutive frame failures - stopping");
    fails = 0;
    videoRecordStop();
    return;
  }

  // Schedule from NOW. Encoding can take longer than the interval, and adding
  // the interval to the previous deadline would then queue frames back to back
  // and starve the UI completely.
  g_vidNextMs = millis() + VID_INTERVAL_MS;
}

inline void videoStatus(char* out, size_t n) {
  if (!g_vidRecording) { out[0] = 0; return; }
  uint32_t sec = (millis() - g_vidStartMs) / 1000;
  snprintf(out, n, "REC %s  %u frames  %lus  %ums/frame",
           g_vidName, (unsigned)g_vidFrames, (unsigned long)sec,
           (unsigned)g_vidLastEncMs);
}
