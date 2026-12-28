/* ============================================================================
 * LogFormat.h  -  frame types, the on-flash recording format, and log readers
 *
 * NATIVE RECORDING FORMAT: ".CAN", 16-byte records, Yacht Devices YDVR-style.
 * ------------------------------------------------------------------------
 * Chosen because the n2k-scanner project already parses it (replay.py) and
 * because it is 2.5x denser than candump text - on a board with no SD slot,
 * 9.9 MB of flash has to go a long way. Layout per record, little-endian:
 *
 *     u32 ts      YD convention: the UPPER 16 bits are a millisecond clock
 *                 that wraps every 65.536 s; readers unwrap it.
 *     u32 id      29-bit CAN identifier. 0xFFFFFF00..0xFFFFFFFF = service record.
 *     u8  data[8]
 *
 * Timestamp word: high 16 bits = milliseconds within the minute (0-59999);
 * low word = minute counter in its bottom 11 bits (wraps at 2048 minutes) with
 * flag bits above, which real YDVR exports set and the repository's own files
 * leave at zero. The reader returns absolute file time from that, so a file
 * stitched from several sessions can jump backwards or hours ahead - the
 * player, not the reader, decides what to do with that. A file whose low
 * word does not behave like a minute counter falls back to the classic 65536
 * ms unwrap. Files written by firmware 0.5.x and earlier carry a "CLPB0001"
 * service record and their own encoding; still read.
 *
 * LogRec.tMs values are offset by STAMP_BASE so backward jumps below the
 * first record stay positive; only differences between them mean anything.
 *
 * ALSO READ: candump text ("(sec.usec) can0 ID#DATA") - what J1939Display
 * and NMEA2000SampleDisplay write to SD, and what SavvyCAN / can-utils emit.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <FS.h>
#include <SD.h>
#include <ctype.h>
#include "esp_heap_caps.h"

struct CanFrame {
  int64_t  tUs;       // esp_timer time of rx/tx
  uint32_t id;
  uint8_t  ext;       // 1 = 29-bit identifier
  uint8_t  dlc;       // 0..8
  uint8_t  dir;       // 0 = received from bus, 1 = transmitted by us
  uint8_t  data[8];
};

struct LogRec {
  uint32_t tMs;       // cumulative ms (file-relative origin is the reader's business)
  uint32_t id;
  uint8_t  ext;
  uint8_t  dlc;
  uint8_t  data[8];
};

#define YDVR_SERVICE_ID 0xFFFFFF00u
#define STAMP_BASE      0x40000000u      // added to every binary timestamp; see the header comment
#define SCAN_GAP_CAP_MS 2000u            // silences longer than this count as this much in a file's duration
#define YDVR_SIG        "YDVR v05"
#define CLPB_SIG        "CLPB0001"

inline uint32_t pgnOfId(uint32_t id) {
  uint8_t pf = (id >> 16) & 0xFF, ps = (id >> 8) & 0xFF;
  uint32_t hi = (id >> 24) & 3;                      // DP + EDP
  return pf < 240 ? (hi << 16) | (pf << 8) : (hi << 16) | (pf << 8) | ps;
}

// +1 = looks like NMEA 2000, -1 = looks like J1939, 0 = shared/unknown.
// N2K application PGNs sit at 126208..130847; J1939 SAE PGNs at 0xE000..0xFEFF.
// 59904/60928/65240 (request, address claim, commanded address) are shared.
inline int protoClass(uint32_t id, bool ext) {
  if (!ext) return 0;
  uint32_t pgn = pgnOfId(id);
  if (pgn >= 126208 && pgn <= 130847) return 1;
  if (pgn >= 57344 && pgn <= 65279 && pgn != 65240 && pgn != 61184) return -1;
  return 0;
}

inline void logRecEncode(uint8_t out[16], uint32_t tMs, uint32_t id, bool ext, uint8_t dlc, const uint8_t* data) {
  // YDVR v05 layout as specified by the recordings repository: high word =
  // milliseconds within the minute, low word = minute counter. Short frames are
  // padded with 0xFF. An 11-bit frame is simply an ID <= 0x7FF (SmartCraft).
  if (dlc > 8) dlc = 8;
  uint32_t ts  = ((tMs % 60000u) << 16) | ((tMs / 60000u) & 0xFFFF);
  uint32_t mid = ext ? (id & 0x1FFFFFFF) : (id & 0x7FF);
  memcpy(out, &ts, 4);
  memcpy(out + 4, &mid, 4);
  memset(out + 8, 0xFF, 8);
  memcpy(out + 8, data, dlc);
}

inline void logServiceEncode(uint8_t out[16], const char sig[8]) {
  uint32_t ts = 0, mid = 0xFFFFFFFFu;
  memcpy(out, &ts, 4);
  memcpy(out + 4, &mid, 4);
  memcpy(out + 8, sig, 8);
}

inline bool isLogName(const char* n) {
  const char* dot = strrchr(n, '.');
  if (!dot) return false;
  return !strcasecmp(dot, ".can") || !strcasecmp(dot, ".log") || !strcasecmp(dot, ".txt");
}

// Where the bytes come from: a file on the flash, or (Cloud.h) a recording
// streamed from the repository with a prefetch task behind it.
struct ByteSource {
  virtual ~ByteSource() {}
  virtual bool   seek(size_t pos) = 0;
  virtual int    read(uint8_t* buf, size_t n) = 0;   // 0 = end (or stalled, see waiting())
  virtual size_t size() = 0;
  virtual bool   waiting() { return false; }         // true while a network source has no data yet
  virtual const char* name() { return ""; }
};

class FileSource : public ByteSource {
public:
  bool open(const char* path) {
    f_ = SD.open(path, FILE_READ);
    if (!f_ || f_.isDirectory()) { f_ = File(); return false; }
    return true;
  }
  ~FileSource() { if (f_) f_.close(); }
  bool   seek(size_t pos) override { return f_ ? f_.seek(pos) : false; }
  int    read(uint8_t* buf, size_t n) override { return f_ ? (int)f_.read(buf, n) : 0; }
  size_t size() override { return f_ ? f_.size() : 0; }
private:
  File f_;
};

class LogReader {
public:
  ~LogReader() { close(); }

  bool open(const char* path) {
    FileSource* fs = new FileSource();
    if (!fs->open(path)) { delete fs; return false; }
    const char* dot = strrchr(path, '.');
    bool text = dot && (!strcasecmp(dot, ".log") || !strcasecmp(dot, ".txt"));
    return open(fs, text);
  }
  // Takes ownership of src.
  bool open(ByteSource* src, bool text) {
    close();
    if (!buf_) {
      buf_ = (uint8_t*)heap_caps_malloc(BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!buf_) buf_ = (uint8_t*)malloc(BUF);
      if (!buf_) { delete src; return false; }
    }
    src_ = src;
    size_ = src_->size();
    text_ = text;
    rewind();
    return true;
  }
  bool   isOpen() const { return src_ != nullptr; }
  bool   isText() const { return text_; }
  bool   isOurs() const { return ours_; }
  bool   waiting() const { return src_ && src_->waiting(); }
  size_t position() const { return pos_; }
  size_t size() const { return size_; }

  void rewind() {
    if (src_) src_->seek(0);
    pos_ = 0; bufLen_ = bufPos_ = 0;
    ours_ = false; first_ = true; prevHi_ = prevMin_ = 0; mins_ = 0; legacy_ = false; legCum_ = lastV_ = 0; t0s_ = 0; lastMs_ = 0;
  }
  void close() {
    if (src_) { delete src_; src_ = nullptr; }
  }
  bool next(LogRec& r) { return text_ ? nextText(r) : nextBinary(r); }

  // Jump to a byte offset (record-aligned for binary, next line for text). The
  // timestamp counter restarts at the first record read afterwards; the player
  // re-bases its clock there. The CLPB flag is kept: that header is at offset 0.
  bool seekTo(size_t pos) {
    if (!src_) return false;
    if (!text_) pos -= pos % 16;
    if (size_ && pos >= size_) pos = size_ - (text_ ? 1 : 16);
    if (!src_->seek(pos)) return false;
    pos_ = pos; bufLen_ = bufPos_ = 0;
    first_ = true; prevHi_ = prevMin_ = 0; mins_ = 0; legacy_ = false; legCum_ = lastV_ = 0; lastMs_ = 0; t0s_ = 0;
    if (text_ && pos) { char tmp[192]; readLine(tmp, sizeof(tmp)); }   // discard the partial line
    return true;
  }

private:
  static const size_t BUF = 8192;
  ByteSource* src_ = nullptr;
  uint8_t* buf_ = nullptr;
  size_t   bufLen_ = 0, bufPos_ = 0, pos_ = 0, size_ = 0;
  bool     text_ = false, ours_ = false, first_ = true;
  uint32_t lastMs_ = 0;
  uint16_t prevHi_ = 0, prevMin_ = 0;
  int32_t  mins_ = 0;                  // minutes relative to the first record (11-bit counter unwrapped)
  bool     legacy_ = false;            // low word is not a minute counter: 65536 ms unwrap instead
  int64_t  legCum_ = 0, lastV_ = 0;
  double   t0s_ = 0;

  bool fill() {
    if (bufPos_ < bufLen_) return true;
    int n = src_ ? src_->read(buf_, BUF) : 0;
    bufLen_ = n > 0 ? (size_t)n : 0;
    bufPos_ = 0;
    return bufLen_ > 0;
  }
  bool readBytes(uint8_t* out, size_t n) {
    while (n) {
      if (!fill()) return false;
      size_t k = bufLen_ - bufPos_;
      if (k > n) k = n;
      memcpy(out, buf_ + bufPos_, k);
      bufPos_ += k; pos_ += k; out += k; n -= k;
    }
    return true;
  }
  bool readLine(char* out, size_t n) {
    size_t i = 0; bool any = false;
    for (;;) {
      if (!fill()) break;
      any = true;
      uint8_t c = buf_[bufPos_++]; pos_++;
      if (c == '\n') break;
      if (c != '\r' && i < n - 1) out[i++] = (char)c;
    }
    out[i] = 0;
    return any;
  }
  static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  // Absolute file time in ms (plus STAMP_BASE) from the two halves.
  uint32_t stamp(uint32_t ts) {
    uint16_t hi = ts >> 16, mn = ts & 0x7FF;
    int64_t v;
    if (first_) {
      first_ = false; mins_ = 0; legacy_ = false; legCum_ = hi;
      v = hi;
    } else {
      uint16_t dm = (uint16_t)((mn - prevMin_) & 0x7FF);
      if (!legacy_) {
        bool bigDrop = hi < prevHi_ && (uint16_t)(prevHi_ - hi) > 30000;
        if (bigDrop && dm == 0) {                       // rollover without a minute step: not a minute counter
          legacy_ = true;
          legCum_ = lastV_ + 65536 - prevHi_ + hi;
          v = legCum_;
        } else {
          if (dm) mins_ += dm < 1024 ? (int32_t)dm : -(int32_t)(2048 - dm);
          v = (int64_t)mins_ * 60000 + hi;
        }
      } else {
        if (hi >= prevHi_) legCum_ += hi - prevHi_;
        else if ((uint16_t)(prevHi_ - hi) > 30000) legCum_ += 65536 - prevHi_ + hi;
        v = legCum_;                                    // small backward step: hold
      }
    }
    prevHi_ = hi; prevMin_ = mn; lastV_ = v;
    return (uint32_t)(v + (int64_t)STAMP_BASE);
  }

  bool nextBinary(LogRec& r) {
    uint8_t rec[16];
    for (;;) {
      if (!readBytes(rec, 16)) return false;
      uint32_t ts, mid;
      memcpy(&ts, rec, 4);
      memcpy(&mid, rec + 4, 4);
      if (mid >= YDVR_SERVICE_ID) {
        if (!memcmp(rec + 8, CLPB_SIG, 8)) ours_ = true;
        continue;
      }
      if (ours_) {                                       // firmware <= 0.5.x private encoding
        r.tMs = ((ts >> 16) | ((ts & 0x7FFF) << 16)) + STAMP_BASE;
        r.ext = (ts & 0x8000) ? 0 : 1;
        uint8_t code = (mid >> 29) & 7;
        r.dlc = code ? (uint8_t)(8 - code) : 8;
        r.id  = r.ext ? (mid & 0x1FFFFFFF) : (mid & 0x7FF);
      } else {
        r.tMs = stamp(ts);
        r.id  = mid & 0x1FFFFFFF;
        r.ext = r.id > 0x7FF;
        r.dlc = 8;
      }
      memcpy(r.data, rec + 8, 8);
      return true;
    }
  }

  bool nextText(LogRec& r) {
    char line[192];
    for (;;) {
      if (!readLine(line, sizeof(line))) return false;
      char* p = line;
      while (*p == ' ' || *p == '\t') p++;
      if (*p != '(') continue;                          // comments, blank lines
      p++;
      char* e;
      double sec = strtod(p, &e);
      if (e == p || *e != ')') continue;
      p = e + 1;
      while (*p == ' ') p++;
      while (*p && *p != ' ') p++;                      // interface name (can0)
      while (*p == ' ') p++;
      uint32_t id = 0; int idLen = 0;
      while (hexv(*p) >= 0) { id = (id << 4) | hexv(*p); p++; idLen++; }
      if (!idLen || *p != '#') continue;
      p++;
      if (*p == 'R' || *p == '#') continue;             // RTR or CAN FD: not replayable here
      uint8_t dlc = 0;
      while (dlc < 8) {
        while (*p == '.' || *p == ' ') p++;
        if (hexv(p[0]) < 0 || hexv(p[1]) < 0) break;
        r.data[dlc++] = (uint8_t)(hexv(p[0]) * 16 + hexv(p[1]));
        p += 2;
      }
      for (int i = dlc; i < 8; i++) r.data[i] = 0;
      if (t0s_ == 0 && first_) { t0s_ = sec; first_ = false; }
      double rel = (sec - t0s_) * 1000.0;
      uint32_t ms = rel > 0 ? (uint32_t)(rel + 0.5) : 0;
      if (ms < lastMs_) ms = lastMs_;                   // never run backwards
      lastMs_ = ms;
      r.tMs = ms + STAMP_BASE; r.id = id; r.ext = idLen > 3; r.dlc = dlc;
      return true;
    }
  }
};

// One pass over a file: frame count, duration, protocol guess. Seconds for a
// full 9.9 MB file, so callers run it from a background task.
struct LogMeta {
  bool     valid = false;
  uint32_t frames = 0;
  uint32_t durationMs = 0;
  char     proto[12] = "?";
  char     cloudId[28] = "";       // repository id once uploaded
  char     uploadId[28] = "";      // repository session of an upload still in progress
};

inline const char* protoName(int32_t n2k, int32_t j1939, uint32_t frames, uint32_t stdFrames = 0) {
  if (stdFrames > frames / 2) return "SmartCraft/11-bit";
  if (n2k > j1939) return "NMEA 2000";
  if (j1939 > n2k) return "J1939";
  return frames ? "CAN" : "?";
}

inline bool logScan(const char* path, LogMeta& m) {
  LogReader rd;
  if (!rd.open(path)) return false;
  LogRec r;
  uint32_t n = 0, last = 0; uint64_t total = 0;
  int32_t n2k = 0, j1939 = 0; uint32_t stdN = 0;
  while (rd.next(r)) {
    // Duration = playback time with the default silence cap: a stitched export
    // can span hours of wall time for minutes of frames, and backward jumps
    // between sessions count as nothing.
    if (n) { int64_t d = (int64_t)r.tMs - (int64_t)last; if (d < 0) d = 0; if (d > (int64_t)SCAN_GAP_CAP_MS) d = SCAN_GAP_CAP_MS; total += d; }
    last = r.tMs;
    if (!r.ext) stdN++;
    int c = protoClass(r.id, r.ext);
    if (c > 0) n2k++; else if (c < 0) j1939++;
    if ((++n & 0x3FF) == 0) vTaskDelay(1);            // stay polite to the web server
  }
  m.frames = n;
  m.durationMs = (uint32_t)total;
  strlcpy(m.proto, protoName(n2k, j1939, n, stdN), sizeof(m.proto));
  m.valid = true;
  return true;
}
