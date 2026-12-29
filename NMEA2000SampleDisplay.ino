/* ============================================================================
 * NMEA2000SampleDisplay.ino  -  NMEA 2000 multifunction display (ESP32-S3)
 *
 * Four tabs on an 800x480 (or 1024x600) touchscreen, fed by a marine NMEA 2000
 * backbone: Environment, Engine, Navigation, Chart.
 *
 * ARCHITECTURE
 * ------------
 *   n2kTask (core 0)  owns the tNMEA2000 instance and does nothing else. It
 *                     calls ParseMessages() in a tight loop; every decoded PGN
 *                     lands in g_state via N2kHandlers.h under g_stateLock.
 *   uiTick (core 1)   an LVGL timer. Takes ONE snapshot of g_state per tick,
 *                     releases the lock, then updates the visible tab from the
 *                     copy. Nothing else crosses between the two.
 *
 * The split matters: LVGL rendering can block for tens of milliseconds on a
 * full-screen redraw, and a backbone at 500 frames/s overflows a 64-frame RX
 * queue in ~130 ms. Parsing on the UI thread would drop messages every time
 * the chart redrew.
 *
 * WHY ONLY THE VISIBLE TAB UPDATES
 * --------------------------------
 * Updating hidden tabs costs LVGL label re-layout for ~40 widgets that nobody
 * can see. The exception is the chart's breadcrumb track, which accumulates
 * regardless of visibility - otherwise switching to the chart after an hour
 * underway would show no history at all.
 *
 * BOARD / WIRING - read this before connecting to a real backbone:
 *   - Waveshare ESP32-S3-Touch-LCD-5 (WROOM-1-N16R8). Build with PSRAM = OPI
 *     and Flash = 16MB, or the frame buffers fail to allocate and it boot-loops
 *     in setupDisplay().
 *   - CAN on dedicated GPIO15 (TX) / GPIO16 (RX). 250 kbit/s, always.
 *   - Leave the board's 120-ohm termination switch OFF. An NMEA 2000 backbone
 *     is terminated at its two ends; a third terminator on a drop cable
 *     unbalances the bus.
 *   - POWER THE DISPLAY FROM THE HOUSE BANK, NOT THE N2K BUS. The bus supply is
 *     budgeted in LEN units (50 mA each) and this display draws several hundred
 *     milliamps with the backlight up. The DC terminal accepts 7-36 V, so 12 V
 *     house power goes straight in.
 *   - The transceiver is NOT galvanically isolated. Bonding house ground to the
 *     backbone shield through the display is a real corrosion path on a metal
 *     boat; use an isolated CAN transceiver on a drop cable if that applies.
 * ============================================================================ */
#include <Arduino.h>
#include <esp_display_panel.hpp>
#include <lvgl.h>
#include "lvgl_v8_port.h"

#include <N2kDeviceList.h>
#include <NMEA2000.h>

#include "AisTargets.h"
#include "Alarms.h"
#include "AlarmsScreen.h"
#include "BusStatus.h"
#include "ChartData.h"
#include "ChartTab.h"
#include "Config.h"
#include "DeviceNames.h"        // WiFi creds in NVS (for NTP -> RTC)
#include "EngineTab.h"
#include "EfficiencyTab.h"
#include "EnvTab.h"
#include "Header.h"
#include "N2kHandlers.h"
#include "N2kLogger.h"
#include "N2kState.h"
#include "N2kTwai.h"
// ── the gateway half, ported from CANLogger-Playback ────────────────────────
#include "GwSettings.h"
#include "Storage.h"
#include "Recorder.h"
#include "Net.h"
#include "AutoLog.h"
#include "WebSrv.h"
#include "RecStrip.h"
#include "NamesScreen.h"
#include "NavTab.h"
#include "RtcClock.h"
#include "Screenshot.h"
#include "VideoRecorder.h"
#include "Settings.h"
#include "SystemsTab.h"
#include "TrackBrowser.h"
#include "TrackFile.h"
#include "TripStats.h"
#include "Units.h"

using namespace esp_panel::drivers;
using namespace esp_panel::board;

static const uint32_t UI_REFRESH_MS = 250;

// ── device identity on the bus ──────────────────────────────────────────────
// A display should claim a real address and answer product-information
// requests: that is how a chartplotter can list it, and how you can tell which
// box is misbehaving from another screen. The unique number is derived from the
// MAC so two of these on one bus do not collide.
static const uint16_t N2K_MANUFACTURER_CODE = 2046;   // "unregistered / development"
static const uint8_t  N2K_DEVICE_FUNCTION   = 130;    // Display
static const uint8_t  N2K_DEVICE_CLASS      = 120;    // Display
static const uint8_t  N2K_INDUSTRY_GROUP    = 4;      // Marine

static tNMEA2000_twai  g_n2k;

// Cross-module liveness for the network watchdog (GwConfig.h), and a note
// that survives a deliberate soft reset to say why it happened.
volatile uint32_t g_netActivityMs = 0;
RTC_NOINIT_ATTR char g_softResetNote[48];

// ── TLS memory: PSRAM, not internal RAM ─────────────────────────────────────
// The Arduino core builds mbedtls with CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC: every
// byte of a TLS session comes from internal RAM. On the DIN-rail box this code
// came from that is fine (~200 KB free). On this display the cloud probe
// measured 53 KB free with a 45 KB largest block, and the handshake - two
// 16 KB record buffers plus certificate parsing - failed 144 ms in, reported
// by HTTPClient as "connection refused".
//
// The prebuilt library still exports the runtime allocator hook, so TLS's
// LARGE allocations go to the 8 MB of PSRAM instead. Small ones (bignum limbs,
// thousands of them per handshake) stay internal where they are fast; either
// kind falls back to the other pool rather than failing.
#include "mbedtls/platform.h"
static void* tlsCalloc(size_t n, size_t size) {
  const size_t bytes = n * size;
  if (bytes >= 512)
    return heap_caps_calloc_prefer(n, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                               MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  return heap_caps_calloc_prefer(n, size, 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// GET /api/screenshot: 1 = asked for, 2 = taken, 3 = could not. Written by the
// web handler (loop task) and by uiTick (LVGL task), one transition each.
static volatile uint8_t g_ssWebReq = 0;

// uiTick decodes these; loop()'s 1 Hz block feeds them to the underway
// detector. Plain volatiles: single writer, single reader, torn floats
// impossible on this core (32-bit aligned stores).
static volatile float g_autoSogMs   = NAN;
static volatile bool  g_autoEngineOn = false;

// Every frame that crosses the controller, either direction, fans out from
// here: into the NMEA2000 library's queue (the display's decode) and into the
// recorder's ring. Runs on the CAN rx task - nothing in it may block.
static void onCanFrame(const CanFrame& f) {
  g_n2k.feed(f);
  recPush(f);
}
static tN2kDeviceList* g_devList = nullptr;

// ── shared UI state ─────────────────────────────────────────────────────────
static AlarmSet  g_alarms;
static UnitPrefs g_units;
static TripStats g_trip;
static DayStats  g_day;
static TripCfg   g_tripCfg;

static lv_obj_t* g_busScr      = nullptr;
static lv_obj_t* g_alarmScr    = nullptr;
static lv_obj_t* g_trackScr    = nullptr;
static lv_obj_t* g_namesScr    = nullptr;
static lv_obj_t* g_settingsScr = nullptr;
static lv_obj_t* g_mainScr     = nullptr;
static lv_obj_t* g_menu        = nullptr;
static lv_obj_t* g_dimOverlay  = nullptr;
static lv_obj_t* g_alarmBanner = nullptr;
static lv_obj_t* g_alarmLabel  = nullptr;
static lv_obj_t* g_statusLbl   = nullptr;
static lv_obj_t* g_logLbl      = nullptr;
static Board*    g_board       = nullptr;
static int       g_brightPct   = 100;

// ── brightness / theme, persisted in NVS ────────────────────────────────────
// The LCD-5's backlight is on/off only (it hangs off the CH422G expander), so
// "dimming" is a translucent black overlay on the top layer. Perceptually it
// works; it does not save power, which is worth knowing on a boat at anchor.
static void applyBrightness(int pct) {
  if (pct < 15)  pct = 15;
  if (pct > 100) pct = 100;
  g_brightPct = pct;
  if (g_dimOverlay)
    lv_obj_set_style_bg_opa(g_dimOverlay, (lv_opa_t)((100 - pct) * 220 / 100), 0);
}
static void brightSave() { Preferences p; p.begin("disp", false); p.putInt("bright", g_brightPct); p.end(); }
static int  brightLoad() { Preferences p; p.begin("disp", true);  int v = p.getInt("bright", 100); p.end(); return v; }

static void unitsSave() {
  Preferences p; p.begin("units", false);
  p.putUChar("depth", g_units.depth); p.putUChar("speed", g_units.speed);
  p.putUChar("dist",  g_units.dist);  p.putUChar("temp",  g_units.temp);
  p.putUChar("press", g_units.press); p.putUChar("vol",   g_units.vol);
  p.putUChar("baro",  g_units.baro);
  p.end();
}
static void unitsLoad() {
  Preferences p; p.begin("units", true);
  g_units.depth = (DepthUnit)p.getUChar("depth", DEPTH_FT);
  g_units.speed = (SpeedUnit)p.getUChar("speed", SPEED_KN);
  g_units.dist  = (DistUnit) p.getUChar("dist",  DIST_NM);
  g_units.temp  = (TempUnit) p.getUChar("temp",  TEMP_F);
  g_units.press = (PressUnit)p.getUChar("press", PRESS_PSI);
  g_units.vol   = (VolUnit)  p.getUChar("vol",   VOL_GAL);
  g_units.baro  = (BaroUnit) p.getUChar("baro",  BARO_INHG);
  p.end();
}

// Anchor thresholds and alarm enables persist too - an anchor watch you have to
// re-arm after every power blip is an anchor watch that will be off when it
// matters.
static void alarmsSave() {
  Preferences p; p.begin("alarm", false);
  for (int i = 0; i < ALM_COUNT; i++) {
    char k[8];
    snprintf(k, sizeof k, "e%d", i); p.putBool(k, g_alarms.cfg[i].enabled);
    snprintf(k, sizeof k, "t%d", i); p.putFloat(k, g_alarms.cfg[i].threshold);
  }
  p.putBool("aset", g_alarms.anchorSet);
  p.putDouble("alat", g_alarms.anchorLat);
  p.putDouble("alon", g_alarms.anchorLon);
  // The AIS guard lives outside cfg[] (the chart reads the same field), so it
  // needs saving explicitly or it would reset to 0.5 nm on every boot.
  p.putFloat("aiscpa",  g_alarms.aisCpaLimitM);
  p.putFloat("aistcpa", g_alarms.aisTcpaLimitS);
  p.end();
}
static void alarmsLoad() {
  alarmsInitDefaults(g_alarms);
  Preferences p; p.begin("alarm", true);
  for (int i = 0; i < ALM_COUNT; i++) {
    char k[8];
    snprintf(k, sizeof k, "e%d", i);
    g_alarms.cfg[i].enabled = p.getBool(k, g_alarms.cfg[i].enabled);
    snprintf(k, sizeof k, "t%d", i);
    g_alarms.cfg[i].threshold = p.getFloat(k, g_alarms.cfg[i].threshold);
  }
  g_alarms.anchorSet = p.getBool("aset", false);
  g_alarms.anchorLat = p.getDouble("alat", NAN);
  g_alarms.anchorLon = p.getDouble("alon", NAN);
  g_alarms.aisCpaLimitM  = p.getFloat("aiscpa",  g_alarms.aisCpaLimitM);
  g_alarms.aisTcpaLimitS = p.getFloat("aistcpa", g_alarms.aisTcpaLimitS);
  p.end();
}

// Today's totals survive a power cycle. A boat's panel gets switched off at
// lunch; coming back to a zeroed day would make the figures useless. Saved on a
// slow cadence (NVS has finite write endurance) and at every trip end.
// The Trips tab's accumulators. Trip (since engines on) is deliberately NOT
// persisted: a reboot with the engines running fires the engine-on edge and
// would reset it anyway. Tank (since fill-up) spans days, so it survives.
static FuelTrip     g_effTrip, g_effTank;
static EngineOnEdge g_engEdge;

static void tankTripSave() {
  Preferences p; p.begin("efftank", false);
  p.putDouble("dist", g_effTank.distanceM);
  p.putDouble("fuel", g_effTank.fuelL);
  p.putDouble("usec", g_effTank.underwaySec);
  p.putUInt("epoch", g_effTank.startEpoch);
  p.end();
}
static void tankTripLoad() {
  Preferences p; p.begin("efftank", true);
  g_effTank.distanceM   = p.getDouble("dist", 0.0);
  g_effTank.fuelL       = p.getDouble("fuel", 0.0);
  g_effTank.underwaySec = p.getDouble("usec", 0.0);
  g_effTank.startEpoch  = p.getUInt("epoch", 0);
  p.end();
}

static void daySave() {
  Preferences p; p.begin("day", false);
  p.putUInt("key",  g_day.dateKey);
  p.putDouble("dist", g_day.distanceM);
  p.putDouble("fuel", g_day.fuelL);
  // "usec" (double), not the old "sec" (uint): an NVS key keeps its type, and
  // there is nothing to migrate - the truncation bug meant every stored "sec"
  // was zero anyway.
  p.putDouble("usec", g_day.underwaySec);
  p.end();
}
static void dayLoad() {
  Preferences p; p.begin("day", true);
  g_day.dateKey     = p.getUInt("key", 0);
  g_day.distanceM   = p.getDouble("dist", 0.0);
  g_day.fuelL       = p.getDouble("fuel", 0.0);
  g_day.underwaySec = p.getDouble("usec", 0.0);
  p.end();
}

// YYYYMMDD in LOCAL time, or 0 while the clock is unset - tripUpdate() treats 0
// as "do not roll over", so an unset clock can never wipe the day's totals.
static uint32_t todayKey() {
  time_t tt = time(nullptr);
  if (tt < 1600000000) return 0;
  struct tm lt;
  if (!localtime_r(&tt, &lt)) return 0;
  return tripDateKey(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
}

// Chart base mode: vector, NOAA, or NOAA handing the close-in ranges to vector.
// Worth remembering across boots because it is a decision about how you want to
// navigate, not a transient view state.
static void chartModeSave() {
  Preferences p; p.begin("chart", false);
  p.putUChar("base", (uint8_t)g_baseMode);
  p.end();
}
static ChartMode chartModeLoad() {
  Preferences p; p.begin("chart", true);
  uint8_t v = p.getUChar("base", (uint8_t)CH_MODE_VECTOR);
  p.end();
  return (v < CH_MODE_COUNT) ? (ChartMode)v : CH_MODE_VECTOR;
}

// Device labels. One NVS key per named device rather than a blob, so adding a
// battery cannot corrupt the names of the others.
static void devNamesSave() {
  Preferences p; p.begin("devnames", false);
  p.clear();                              // entries can be removed, so rewrite

  uint8_t idx[DEV_NAMES_MAX * 3];
  const int n = devNamesIndex(idx, sizeof idx);

  for (int i = 0; i < n; i++) {
    const uint8_t kind = idx[i * 3], src = idx[i * 3 + 1], inst = idx[i * 3 + 2];
    char k[16]; devNameKey(kind, src, inst, k, sizeof k);
    const int e = devNameFind(kind, src, inst);
    if (e < 0) continue;
    // A leading '!' marks the device hidden. One string per device keeps this
    // to a single NVS key rather than two that could disagree.
    char v[DEV_NAME_MAX + 2];
    snprintf(v, sizeof v, "%s%s", g_devNames[e].hidden ? "!" : "", g_devNames[e].name);
    p.putString(k, v);
  }
  // The index is what makes the names findable again - see devNamesIndex().
  // Skipped when empty: a zero-length putBytes is not worth relying on, and an
  // absent index with n == 0 already means "nothing stored".
  if (n > 0) p.putBytes("idx", idx, (size_t)n * 3);
  p.putInt("n", n);
  p.end();
}

// Read one stored entry into the table. Shared by the index path and the
// one-time migration below.
static void devNameLoadOne(Preferences& p, uint8_t kind, uint8_t src, uint8_t inst) {
  char k[16]; devNameKey(kind, src, inst, k, sizeof k);
  if (!p.isKey(k)) return;
  String v = p.getString(k, "");
  if (!v.length()) return;
  const bool hidden = (v[0] == '!');
  devEntrySet(kind, src, inst, hidden ? v.c_str() + 1 : v.c_str(), hidden);
}

static void devNamesLoad() {
  bool migrated = false;
  { Preferences p; p.begin("devnames", true);

    uint8_t idx[DEV_NAMES_MAX * 3];
    const size_t got = p.getBytes("idx", idx, sizeof idx);
    const int n = (int)(got / 3);

    if (n > 0) {
      for (int i = 0; i < n; i++)
        devNameLoadOne(p, idx[i * 3], idx[i * 3 + 1], idx[i * 3 + 2]);
    } else if (p.getInt("n", 0) > 0) {
      // Written by the version that had no index. Only instances 0..7 could
      // ever be read back, and only those were reachable, so probing that same
      // range recovers everything the old build actually managed to restore.
      // Re-saved below so this runs exactly once.
      for (int kind = 0; kind <= 1; kind++)
        for (int src = 0; src < 254; src++)
          for (int inst = 0; inst < 8; inst++)
            devNameLoadOne(p, (uint8_t)kind, (uint8_t)src, (uint8_t)inst);
      migrated = true;
    }
    p.end(); }

  if (migrated) devNamesSave();           // write the index for next boot
}

// ── snapshot ────────────────────────────────────────────────────────────────
// The ONE place the two tasks meet. Copies the whole world under the lock and
// then lets go, so the UI never holds the lock while LVGL is doing layout.
static void snapshot(N2kState& out, AisTable& ais) {
  xSemaphoreTake(g_stateLock, portMAX_DELAY);
  out = g_state;
  ais = g_ais;
  xSemaphoreGive(g_stateLock);
}

// ── the N2K task ────────────────────────────────────────────────────────────
static void n2kTask(void*) {
  // ── fast-packet reassembly slots - MUST be set before Open() ─────────────
  // The library defaults to FIVE. That is nowhere near enough on a real
  // backbone and it is why engine data appeared to "pulse", alternating
  // between port and starboard.
  //
  // Every in-flight fast-packet (multi-frame) message needs its own slot, keyed
  // on (PGN, source, destination). A capture of this boat's bus showed a MEDIAN
  // of 14 and a PEAK of 17 concurrent streams - 126720 from four sources,
  // 127506 from four, 127489 from two, plus 129029, 129284, 129540, 129038/39,
  // 127257 and 130306. With five slots, FindFreeCANMsgIndex() finds nothing
  // free, refuses to evict a slot that has not yet timed out, and the frame is
  // simply DISCARDED. Whichever handful of streams happen to hold slots get
  // through; as they complete, other streams grab the freed slots. The result
  // is values appearing and vanishing in rotation, which is exactly the
  // symptom.
  //
  // 32 slots at ~250 bytes each (tN2kMsg::MaxDataLen is 223) is about 8 KB -
  // nothing, next to what this being broken costs.
  g_n2k.SetN2kCANMsgBufSize(32);

  g_n2k.SetProductInformation("N2KDISP-1",          // model serial code
                              100,                  // product code
                              "N2K Sample Display", // model ID
                              "1.0.0",              // software version
                              "1.0");               // model version
  g_n2k.SetDeviceInformation(ESP.getEfuseMac() & 0x1FFFFF,   // unique number (21 bits)
                             N2K_DEVICE_FUNCTION,
                             N2K_DEVICE_CLASS,
                             N2K_MANUFACTURER_CODE,
                             N2K_INDUSTRY_GROUP);

  // ListenAndNode, not ListenOnly: a node that never ACKs drives every other
  // transmitter on the bus to error-passive and eventually bus-off. Listening
  // "politely" is the single most destructive thing you can do to a CAN bus.
  g_n2k.SetMode(tNMEA2000::N2km_ListenAndNode, 34);
  g_n2k.ExtendReceiveMessages(N2K_RECEIVE_PGNS);
  g_n2k.SetMsgHandler(n2kHandleMsg);
  g_n2k.EnableForward(false);          // no Actisense stream on Serial; it is our log

  // The device list is a tMsgHandler and must be attached before Open().
  g_devList = new tN2kDeviceList(&g_n2k);
  g_deviceList = g_devList;
  g_webDevList = g_devList;          // the web page's Devices table
  busGetBusOffCount = []() -> uint32_t { return g_n2k.busOffCount(); };

  if (!g_n2k.Open()) {
    Serial.println("[n2k] Open() failed - check TWAI pins and transceiver power");
  }

  for (;;) {
    g_n2k.ParseMessages();
    // No poll() anymore: CanBus's rx task owns bus-off detection and recovery.

    // Track our claimed source address and the raw frame count for the
    // diagnostics screen. Written here, read by the UI - word-sized, and the
    // lock is cheap enough at 1 Hz not to bother optimising away.
    static uint32_t lastStat = 0;
    if (millis() - lastStat > 1000) {
      lastStat = millis();
      xSemaphoreTake(g_stateLock, portMAX_DELAY);
      g_state.ownSource = g_n2k.GetN2kSource();
      g_state.rxFrames  = g_n2k.rxFrames();
      xSemaphoreGive(g_stateLock);
    }

    // 2 ms of yield. ParseMessages() drains the whole RX queue each pass, so
    // this is not a polling interval - it is just enough to let the idle task
    // run and feed the watchdog.
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

// ── alarm banner ────────────────────────────────────────────────────────────
static void alarmAck(lv_event_t*) {
  alarmsAckAll(g_alarms);
  if (g_alarmBanner) lv_obj_add_flag(g_alarmBanner, LV_OBJ_FLAG_HIDDEN);
}

static void alarmBannerUpdate(uint32_t now) {
  if (!g_alarmBanner) return;
  int top = alarmsTop(g_alarms);

  // An acknowledged alarm hides the banner but stays latched: the condition is
  // still true and the tab it belongs to still shows the value in red. Hiding
  // is about not blocking the screen, not about pretending it went away.
  if (top < 0 || g_alarms.rt[top].acked) {
    lv_obj_add_flag(g_alarmBanner, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  lv_obj_clear_flag(g_alarmBanner, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text(g_alarmLabel, alarmName(top));

  // Slow blink so it catches peripheral vision without being unreadable.
  bool on = ((now / 500) & 1) != 0;
  lv_obj_set_style_bg_color(g_alarmBanner,
      on ? lv_palette_main(LV_PALETTE_RED) : lv_palette_darken(LV_PALETTE_RED, 3), 0);
}

// ── the UI tick ─────────────────────────────────────────────────────────────
static void uiTick(lv_timer_t*) {
  // The tick's working copies of the bus state: 7 KB that has no need to be
  // internal RAM. Function statics, so they are made on the first tick - by
  // which time PSRAM has joined the heap, which it has not when globals are
  // constructed.
  static N2kState& s   = *psramNew<N2kState>();
  static AisTable& ais = *psramNew<AisTable>();
  uint32_t now = millis();

  snapshot(s, ais);
  aisPrune(ais, now);
  aisComputeAll(ais, s, now);
  alarmsEvaluate(g_alarms, s, ais, now);

  // ── trip detection, track recording and today's totals ───────────────────
  {
    float sog  = s.nav.sogMs.get(now, TTL_FAST);
    float lph  = engTotalFuelLph(s, now);
    float rpm  = NAN;                       // fastest-turning engine
    for (int i = 0; i < N2K_MAX_ENGINES; i++) {
      float r = s.eng[i].rpm.get(now, TTL_FAST);
      if (!isnan(r) && (isnan(rpm) || r > rpm)) rpm = r;
    }
    time_t tt = time(nullptr);
    uint32_t epoch = (tt > 1600000000) ? (uint32_t)tt : 0;

    TripEvent ev = tripUpdate(g_trip, g_day, g_tripCfg, sog, rpm, lph,
                              now, epoch, todayKey());

    // The Trips tab's computers tick on the same inputs, so all three agree
    // with the day stats by construction.
    { static uint32_t effLast = 0;
      double dtS = 0;
      if (effLast) {
        uint32_t d = (uint32_t)(now - effLast);
        if (d > TRIP_MAX_DT_MS) d = TRIP_MAX_DT_MS;
        dtS = d / 1000.0;
      }
      effLast = now ? now : 1;
      const bool moving = (!isnan(sog) && sog > g_tripCfg.startSogMs) ||
                          (!isnan(rpm) && rpm > g_tripCfg.startRpm);
      if (engineOnEdge(g_engEdge, rpm, now)) {
        fuelTripReset(g_effTrip, epoch);
        Serial.println("[trips] engines on - trip computer reset");
      }
      fuelTripTick(g_effTrip, sog, lph, moving, dtS, g_tripCfg.minSogForDistMs);
      fuelTripTick(g_effTank, sog, lph, moving, dtS, g_tripCfg.minSogForDistMs); }
    if (ev == TE_STARTED) {
      trackRecordStart(g_trip.startedEpoch);
      Serial.println("[trip] started");
    } else if (ev == TE_ENDED) {
      trackRecordStop(g_trip);
      daySave();
      Serial.printf("[trip] ended: %.2f nm, %.1f L, %u s\n",
                    g_trip.distanceM / 1852.0, g_trip.fuelL,
                    (unsigned)(uint32_t)g_trip.underwaySec);
    }
    if (g_trkOpen)
      trackRecordPoint(s.nav.lat.get(now, TTL_FAST),
                       s.nav.lon.get(now, TTL_FAST), sog, now);

    // Hand the underway detector its two numbers. It runs from loop(), not
    // here: stopping a recording blocks while the writer drains (up to ~3 s
    // worst case), and this is the LVGL thread.
    g_autoSogMs = sog;
    g_autoEngineOn = !isnan(rpm) && rpm > 300.0f;

    // Periodic day save, so an unexpected power cut costs minutes, not the day.
    static uint32_t lastDaySave = 0;
    if ((uint32_t)(now - lastDaySave) > 120000) {
      lastDaySave = now; daySave(); tankTripSave();
    }
  }

  // Only the visible tab is repainted - see the file header for why. The chart
  // is called unconditionally because its track must keep accumulating; it
  // returns early on its own when not visible.
  uint16_t tab = g_tabview ? lv_tabview_get_tab_act(g_tabview) : 0;
  switch (tab) {
    case TAB_ENV:
      envTabUpdate(s, g_units, now, g_alarms.cfg[ALM_SHALLOW].threshold);
      break;
    case TAB_ENGINE:
      engineTabUpdate(s, g_units, now,
                      g_alarms.cfg[ALM_ENG_TEMP].threshold,
                      g_alarms.cfg[ALM_OIL_PRESS].threshold);
      break;
    case TAB_NAV:
      navTabUpdate(s, g_alarms, g_units, now);
      break;
    case TAB_SYSTEMS:
      systemsTabUpdate(s, g_units, now, g_alarms.cfg[ALM_LOW_VOLT].threshold);
      break;
    case TAB_TRIPS:
      efficiencyTabUpdate(s, g_units, now, g_effTrip, g_day, g_effTank);
      break;
    default: break;
  }
  chartTabUpdate(s, ais, g_alarms, g_day, g_units, now, tab == TAB_CHART);
  nm_state = &s;      // the naming screen lists whatever has actually reported

  alarmBannerUpdate(now);
  busStatusUpdate(s, now);

  // NOTE: the CSV log is deliberately NOT written here. An SD write over SPI
  // can block for tens of milliseconds, and this function runs inside the LVGL
  // task - stalling it there holds off the frame-buffer swap while the RGB
  // panel keeps scanning, which shows up as tearing. loop() does it instead,
  // at a lower priority where LVGL preempts it. See loop().
  //
  // Video capture is the unavoidable exception: it must read LVGL's draw buffer
  // from the LVGL thread, and the JPEG encode is in software because the S3 has
  // no hardware encoder. Recording therefore visibly slows the UI - acceptable
  // for a diagnostic capture, which is why the status line turns red while it
  // runs so it is hard to leave on by accident.
  videoRecordTick(now);
  recStripUpdate();

  // A screenshot asked for over the network (GET /api/screenshot). It has to
  // be taken here: LVGL's buffers belong to this thread.
  if (g_ssWebReq == 1) g_ssWebReq = screenshotTake() ? 2 : 3;

  // ── status footer, only while the Menu is actually on screen ─────────────
  // Skipping it when hidden is not just a micro-optimisation: with
  // LVGL_PORT_FULL_REFRESH any invalidation redraws the entire panel, so every
  // needless label write costs a full-screen composite.
  if (g_menu && !lv_obj_has_flag(g_menu, LV_OBJ_FLAG_HIDDEN)) {
    if (g_statusLbl) {
      bool busAlive = s.lastRxMs != 0 && (uint32_t)(now - s.lastRxMs) < 3000;
      // The clock is appended only once it is actually set. A placeholder
      // "--:--" claims there is a reading when there is simply no clock yet.
      char t[16] = "";
      { time_t tt = time(nullptr); struct tm lt;
        if (tt > 1600000000 && localtime_r(&tt, &lt)) strftime(t, sizeof t, "    %H:%M", &lt); }
      if (busAlive)
        lv_label_set_text_fmt(g_statusLbl, "Bus OK    %u AIS targets%s",
                              (unsigned)ais.count, t);
      else
        lv_label_set_text_fmt(g_statusLbl, "No bus data%s", t);
      lv_obj_set_style_text_color(g_statusLbl,
          lv_palette_main(busAlive ? LV_PALETTE_GREEN : LV_PALETTE_RED), 0);
    }
    // One line, shared: an active screen recording takes precedence, because it
    // is the state you are most likely to forget you left running.
    if (g_logLbl) {
      char b[80];
      if (g_vidRecording) videoStatus(b, sizeof b);
      else                loggerStatus(b, sizeof b);
      lv_label_set_text(g_logLbl, b);
      lv_obj_set_style_text_color(g_logLbl,
          g_vidRecording ? lv_palette_main(LV_PALETTE_RED)
                         : lv_palette_main(LV_PALETTE_GREY), 0);
    }
  }
}

// ── display bring-up ────────────────────────────────────────────────────────
static void setupDisplay() {
  Board* board = new Board();
  g_board = board;
  board->init();

#if LVGL_PORT_AVOID_TEARING_MODE
  auto lcd = board->getLCD();
  lcd->configFrameBufferNumber(LVGL_PORT_DISP_BUFFER_NUM);
  // No bounce-buffer call here, on purpose. The vendor example sets it to
  // "width * 10" at this point, and this sketch did too - which overrode
  // esp_panel_board_custom_conf.h and quietly undid the doubling that file
  // describes: the panel has been on the small buffer all along. The board
  // config is now the one place the size is set. It is internal RAM, twice
  // over (the driver keeps two), which is why the worker-task stacks moved to
  // PSRAM in the same change - there was not 32 KB to spare before.
#endif

  assert(board->begin());
  lvgl_port_init(board->getLCD(), board->getTouch());
}

// ── UI construction ─────────────────────────────────────────────────────────
static void buildUi() {
  g_mainScr = lv_obj_create(NULL);
  lv_obj_clear_flag(g_mainScr, LV_OBJ_FLAG_SCROLLABLE);

  g_tabview = lv_tabview_create(g_mainScr, LV_DIR_TOP, HDR_TAB_H);
  lv_obj_set_size(g_tabview, hdrW(), hdrH() - HDR_FOOT_H);     // the recording strip has the bottom 28 px
  lv_obj_set_style_pad_all(lv_tabview_get_content(g_tabview), 0, 0);
  recStripCreate(g_mainScr);

  // Shrink the tab-button row so the status strip and Menu button have a home
  // on the right. Without this the button matrix spans the full width and the
  // status text sits on top of the Chart tab's label.
  lv_obj_t* btns = lv_tabview_get_tab_btns(g_tabview);
  lv_obj_set_width(btns, hdrW() - HDR_RIGHT_W);
  // 18 pt, not 20: five tabs share 700 px, and "Environment" needs ~127 px of
  // the 140 each gets once padding is counted. Measured, not guessed - the last
  // time this was eyeballed it clipped the E off "Environment".
  lv_obj_set_style_text_font(btns, &lv_font_montserrat_18, 0);

  lv_obj_t* pEnv   = lv_tabview_add_tab(g_tabview, "Environment");
  lv_obj_t* pEng   = lv_tabview_add_tab(g_tabview, "Engine");
  lv_obj_t* pNav   = lv_tabview_add_tab(g_tabview, "Navigation");
  lv_obj_t* pChart = lv_tabview_add_tab(g_tabview, "Chart");
  lv_obj_t* pSys   = lv_tabview_add_tab(g_tabview, "Systems");
  lv_obj_t* pTrips = lv_tabview_add_tab(g_tabview, "Trips");

  // Six tabs no longer fit equal-width: "Environment" needs ~147 px at 18 pt
  // and an equal share is 116. Weighted widths, from measuring every label in
  // the font's own advance tables (tools - not eyeballed), keep 18 pt for all
  // six. Units are relative; ~14 px each at 800 wide.
  { lv_obj_t* b = lv_tabview_get_tab_btns(g_tabview);
    static const uint8_t w[TAB_COUNT] = { 13, 8, 11, 6, 7, 5 };
    for (int i = 0; i < TAB_COUNT; i++) lv_btnmatrix_set_btn_width(b, i, w[i]); }

  envTabBuild(pEnv);
  engineTabBuild(pEng);
  navTabBuild(pNav);
  chartTabBuild(pChart);
  systemsTabBuild(pSys);
  efficiencyTabBuild(pTrips);

  // Bus health, AIS count, clock and logging state used to sit up here. They
  // are housekeeping, not navigation data - they told you nothing you need
  // while steering, and they cost the tab bar the room it needed. They now live
  // at the bottom of the Menu; see buildOverlays().
  { lv_obj_t* b = lv_btn_create(g_mainScr);            // >>> v9: lv_button_create
    lv_obj_set_size(b, 84, 42);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -6, 6);
    lv_obj_add_event_cb(b, [](lv_event_t*) {
      if (g_menu) lv_obj_clear_flag(g_menu, LV_OBJ_FLAG_HIDDEN);
    }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b); lv_label_set_text(l, "Menu"); lv_obj_center(l); }
}

static void buildOverlays() {
  // Night dimmer FIRST, so everything added to the top layer afterwards stacks
  // above it and stays readable while the screen is dimmed.
  g_dimOverlay = lv_obj_create(lv_layer_top());
  lv_obj_set_size(g_dimOverlay, hdrW(), hdrH());
  lv_obj_set_pos(g_dimOverlay, 0, 0);
  lv_obj_set_style_bg_color(g_dimOverlay, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(g_dimOverlay, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(g_dimOverlay, 0, 0);
  lv_obj_set_style_radius(g_dimOverlay, 0, 0);
  lv_obj_clear_flag(g_dimOverlay, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(g_dimOverlay, LV_OBJ_FLAG_SCROLLABLE);

  // ── alarm banner ─────────────────────────────────────────────────────────
  // Across the top, above everything, with the Ack button inside it. It covers
  // the tab bar deliberately: an unacknowledged shallow-water alarm should be
  // harder to ignore than it is to dismiss.
  g_alarmBanner = lv_obj_create(lv_layer_top());
  lv_obj_set_size(g_alarmBanner, hdrW(), 64);
  lv_obj_set_pos(g_alarmBanner, 0, 0);
  lv_obj_add_flag(g_alarmBanner, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(g_alarmBanner, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_radius(g_alarmBanner, 0, 0);
  lv_obj_set_style_border_width(g_alarmBanner, 0, 0);

  g_alarmLabel = lv_label_create(g_alarmBanner);
  lv_obj_set_style_text_font(g_alarmLabel, &lv_font_montserrat_28, 0);
  lv_obj_set_style_text_color(g_alarmLabel, lv_color_white(), 0);
  lv_label_set_text(g_alarmLabel, "ALARM");
  lv_obj_align(g_alarmLabel, LV_ALIGN_LEFT_MID, 8, 0);

  { lv_obj_t* b = lv_btn_create(g_alarmBanner);
    lv_obj_set_size(b, 130, 46);
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(b, alarmAck, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b); lv_label_set_text(l, "Acknowledge"); lv_obj_center(l); }

  // ── menu ─────────────────────────────────────────────────────────────────
  // Two columns: the list outgrew a single column once screenshots were added,
  // and a menu taller than 480 px would run off the bottom of the panel.
  g_menu = lv_obj_create(lv_layer_top());
  lv_obj_set_size(g_menu, 640, 430);
  lv_obj_center(g_menu);
  lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(g_menu, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_pad_all(g_menu, 8, 0);   // explicit, so the layout math holds

  lv_obj_t* mt = lv_label_create(g_menu);
  lv_obj_set_style_text_font(mt, &lv_font_montserrat_24, 0);
  lv_label_set_text(mt, "Menu");
  lv_obj_align(mt, LV_ALIGN_TOP_MID, 0, 0);

  // col 0 = left, col 1 = right; row 0..3
  auto item = [](const char* txt, int col, int row, lv_event_cb_t cb) -> lv_obj_t* {
    lv_obj_t* b = lv_btn_create(g_menu);
    lv_obj_set_size(b, 290, 46);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, col * 306, 38 + row * 54);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b); lv_label_set_text(l, txt); lv_obj_center(l);
    return l;
  };

  item("Bus Diagnostics", 0, 0, [](lv_event_t*) {
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN); lv_scr_load(g_busScr); });
  item("Settings (WiFi, Units)", 0, 1, [](lv_event_t*) {
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN); lv_scr_load(g_settingsScr); });
  item("Alarms", 0, 2, [](lv_event_t*) {
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN);
    alarmsScreenRefresh();          // units may have changed since it was built
    lv_scr_load(g_alarmScr); });
  item("Clear Breadcrumb", 0, 3, [](lv_event_t*) {
    chartCrumbClear();
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN); });
  item("Name Tanks / Batteries", 1, 4, [](lv_event_t*) {
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN);
    namesScreenRefresh();
    lv_scr_load(g_namesScr); });
  item("Reload Chart", 0, 4, [](lv_event_t*) {
    uint32_t now = millis();
    double lat = NAN, lon = NAN;
    xSemaphoreTake(g_stateLock, portMAX_DELAY);
    lat = g_state.nav.lat.get(now, TTL_FAST);
    lon = g_state.nav.lon.get(now, TTL_FAST);
    xSemaphoreGive(g_stateLock);
    chartAutoLoad(lat, lon);
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN); });

  static lv_obj_t* dataLbl = nullptr;
  dataLbl = item("Start Data Log", 1, 0, [](lv_event_t*) {
    if (g_dataLogOn) loggerStopData(); else loggerStartData();
    lv_label_set_text(dataLbl, g_dataLogOn ? "Stop Data Log" : "Start Data Log");
  });
  static lv_obj_t* rawLbl = nullptr;
  rawLbl = item("Start Raw Capture", 1, 1, [](lv_event_t*) {
    if (g_rawLogOn) loggerStopRaw(); else loggerStartRaw();
    lv_label_set_text(rawLbl, g_rawLogOn ? "Stop Raw Capture" : "Start Raw Capture");
  });

  // Taking the shot straight from this callback would capture the menu sitting
  // on top of the screen you actually wanted. So: hide the menu, then fire a
  // one-shot timer so the next render lands before the capture.
  item("Screenshot", 1, 2, [](lv_event_t*) {
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN);
    // repeat_count 1 makes LVGL delete the timer after it fires; deleting it
    // inside the callback as well would be a double free.
    lv_timer_t* t = lv_timer_create([](lv_timer_t*) { screenshotTake(); }, 200, NULL);
    lv_timer_set_repeat_count(t, 1);
  });

  static lv_obj_t* recLbl = nullptr;
  recLbl = item("Record Video", 1, 3, [](lv_event_t*) {
    if (g_vidRecording) videoRecordStop(); else videoRecordStart();
    lv_label_set_text(recLbl, g_vidRecording ? "Stop Recording" : "Record Video");
    lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN);
  });

  { lv_obj_t* bl = lv_label_create(g_menu);
    lv_obj_set_style_text_font(bl, &lv_font_montserrat_16, 0);
    lv_label_set_text(bl, "Brightness");
    lv_obj_align(bl, LV_ALIGN_TOP_LEFT, 0, 308);
    lv_obj_t* sl = lv_slider_create(g_menu);
    lv_obj_set_width(sl, 606);
    lv_obj_align(sl, LV_ALIGN_TOP_LEFT, 0, 332);
    lv_slider_set_range(sl, 15, 100);
    lv_slider_set_value(sl, g_brightPct, LV_ANIM_OFF);
    lv_obj_add_event_cb(sl, [](lv_event_t* e) {
      applyBrightness(lv_slider_get_value((lv_obj_t*)lv_event_get_target(e))); },
      LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl, [](lv_event_t*) { brightSave(); }, LV_EVENT_RELEASED, NULL); }

  // ── status footer ────────────────────────────────────────────────────────
  // Bus health, AIS count, clock and SD/logging state, relocated from the top
  // of the main screen. Anchored to the BOTTOM of the menu rather than placed
  // at a fixed y, so it stays put if the item list above it ever grows.
  g_statusLbl = lv_label_create(g_menu);
  lv_obj_set_style_text_font(g_statusLbl, &lv_font_montserrat_16, 0);
  lv_label_set_text(g_statusLbl, "No bus data");
  lv_obj_align(g_statusLbl, LV_ALIGN_BOTTOM_LEFT, 0, -22);

  g_logLbl = lv_label_create(g_menu);
  lv_obj_set_style_text_font(g_logLbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(g_logLbl, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_label_set_text(g_logLbl, "");
  lv_obj_align(g_logLbl, LV_ALIGN_BOTTOM_LEFT, 0, 0);

  { lv_obj_t* b = lv_btn_create(g_menu);
    lv_obj_set_size(b, 200, 46);
    lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(b, [](lv_event_t*) {
      lv_obj_add_flag(g_menu, LV_OBJ_FLAG_HIDDEN); }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b); lv_label_set_text(l, "Close"); lv_obj_center(l); }
}

// ── the microSD card, and everything that waits for it ──────────────────────
// Returns true once the card is mounted and the recorder, uploader, metadata
// scanner and chart have been started on it. Safe to call again until then;
// loop() does, because one attempt at boot is not enough on a boat:
//
//   The card is not power-cycled by a restart. If the restart catches it in
//   the middle of a read (an upload was running when new firmware was
//   installed) it is still clocking that data out when the next boot says
//   hello, and the mount fails. The display then ran a whole passage with
//   "No card" - no recording, no chart cache - until someone restarted it.
//
// So each attempt first deselects the card and clocks it idle, a failed
// attempt is fully torn down before the next, and loop() keeps trying.
static bool cardBringUp() {
  auto* exp = g_board->getIO_Expander()->getBase();
  bool up = false;
  for (int attempt = 0; attempt < 3 && !up; attempt++) {
    exp->digitalWrite(SD_CS_EXIO, HIGH);        // deselected, and 160 clocks to let it finish whatever it was doing
    SPI.begin(SD_PIN_SCK, SD_PIN_MISO, SD_PIN_MOSI, SD_DUMMY_CS);
    SPI.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
    for (int i = 0; i < 20; i++) SPI.transfer(0xFF);
    SPI.endTransaction();
    exp->digitalWrite(SD_CS_EXIO, LOW);         // EXIO4 low = card selected
    delay(20);
    up = loggerBegin();
    if (!up) { SD.end(); delay(250); }
  }
  if (!up) return false;
  {
    {
      // The old raw candump capture is gone: the recorder writes .CAN files
      // (YDVR format, replayable, uploadable), which is that log, done better.
      // The decoded CSV log stays - different question, different file.
      chartAutoLoad(NAN, NAN);                  // no fix yet: load whatever is there
      lvgl_port_lock(-1);                       // this can run long after boot now
      if (ch_status) lv_label_set_text(ch_status, g_chartStatus);
      lvgl_port_unlock();

      storageBegin();                 // /rec and /meta on the card
      recorderBegin();                // PSRAM ring + writer task
      cloudBegin();                   // uploads closed trip parts as they appear
      storageStartMetaTask();

      // Restore the saved base mode now that the card is up - a raster mode
      // needs the tile cache, and asking for it before the card mounts would
      // fall back to vector every boot. Falls back anyway if the tiles are not
      // there, rather than showing a mode the card cannot honour.
      { const ChartMode want = chartModeLoad();
        if (want != CH_MODE_VECTOR) {
          rasterScanLevels();
          if (!rasterInit()) {
            Serial.println("[raster] saved mode unavailable - using the vector chart");
          } else {
            lvgl_port_lock(-1);
            g_baseMode = want;
            if (ch_baseLbl) lv_label_set_text(ch_baseLbl, ch_modeName(g_baseMode));
            ch_setRange(g_rangeNm);
            ch_invalidate();
            lvgl_port_unlock();
          }
        } }
    }
  }
  return true;
}

static bool g_cardUp = false;

static void handleScreenshot() {
  if (!g_sdReady) { server.send(503, "text/plain", "no card"); return; }
  g_ssWebReq = 1;
  for (int i = 0; i < 400 && g_ssWebReq == 1; i++) delay(20);      // up to 8 s; the capture itself is about 1 s
  if (g_ssWebReq != 2) { g_ssWebReq = 0; server.send(500, "text/plain", "capture failed"); return; }
  g_ssWebReq = 0;
  File f = SD.open(g_ssLast, FILE_READ);
  if (!f) { server.send(500, "text/plain", "capture not found"); return; }
  server.streamFile(f, "image/bmp");
  f.close();
}

// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("NMEA 2000 display starting");

  g_stateLock = xSemaphoreCreateMutex();

  // Before WiFi or anything else can open a TLS session - see tlsCalloc().
  mbedtls_platform_set_calloc_free(tlsCalloc, free);

  unitsLoad();
  alarmsLoad();
  dayLoad();
  tankTripLoad();
  devNamesLoad();
  settingsLoad();                    // gateway settings; WiFi creds shared with "net"
  netBegin();                        // STA with AP fallback + mDNS; NTP on connect

  setupDisplay();

#ifdef N2K_CAN_SEL_EXIO
  // LCD-7: hand GPIO19/20 to the CAN transceiver before the N2K task ever
  // touches the driver. Power-on leaves the mux on USB, so without this the
  // bus would be silent with a perfectly healthy transceiver an inch away.
  g_board->getIO_Expander()->getBase()->digitalWrite(N2K_CAN_SEL_EXIO, HIGH);
  Serial.println("[can] LCD-7 mux: GPIO19/20 routed to CAN transceiver");
#endif

  rtcBegin();
  rtcSyncNtp();

  lvgl_port_lock(-1);
  // Dark theme, always. A marine display runs at night and a light theme
  // destroys night vision; the OBD build's light/dark toggle is deliberately
  // gone. Brightness is the control that matters here.
  { lv_disp_t* d = lv_disp_get_default();
    lv_disp_set_theme(d, lv_theme_default_init(d,
        lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_CYAN),
        true, LV_FONT_DEFAULT)); }

  buildUi();
  // The settings screen edits g_units in place, so point it at them BEFORE it
  // is built - the dropdowns read their initial selection during construction.
  s_units = &g_units;
  settingsOnUnitsChanged = []() { unitsSave(); };
  g_settingsScr = settingsScreenCreate();
  g_busScr      = busStatusScreenCreate();
  // The alarms screen edits g_alarms in place and needs the unit prefs to show
  // thresholds in the same units as the gauges.
  as_alarms = &g_alarms;
  as_units  = &g_units;
  alarmsOnChanged = []() { alarmsSave(); };
  g_alarmScr = alarmsScreenCreate();
  tb_units   = &g_units;
  g_trackScr = trackBrowserCreate();
  namesOnChanged = []() { devNamesSave(); };
  effOnTankReset = []() {
    time_t tt = time(nullptr);
    fuelTripReset(g_effTank, tt > 1600000000 ? (uint32_t)tt : 0);
    tankTripSave();
    Serial.println("[trips] tank computer reset at fill-up");
  };
  chartOnModeChanged = []() { chartModeSave(); };
  // The device list is built from address claims and product information the
  // library requests on its own, so this is already populated by the time the
  // naming screen is opened.
  namesLookupModel = [](uint8_t source) -> const char* {
    if (!g_devList) return nullptr;
    const tNMEA2000::tDevice* d = g_devList->FindDeviceBySource(source);
    return d ? d->GetModelID() : nullptr;
  };
  g_namesScr = namesScreenCreate();

  settingsOnBack    = []() { lv_scr_load(g_mainScr); };
  busStatusOnBack   = []() { lv_scr_load(g_mainScr); };
  alarmsOnBack      = []() { lv_scr_load(g_mainScr); };
  trackBrowserOnBack     = []() { lv_scr_load(g_mainScr); };
  namesOnBack            = []() { lv_scr_load(g_mainScr); };
  trackBrowserOnSelected = []() { ch_invalidate(); };
  chartOnOpenTracks = []() { trackBrowserRefresh(); lv_scr_load(g_trackScr); };
  navOnAnchorToggle = []() {
    if (g_alarms.anchorSet) {
      g_alarms.anchorSet = false;
    } else {
      // Drop the hook where the boat is NOW. Refuse if there is no fix rather
      // than anchoring on a stale position - a watch circle centred on where
      // you were ten minutes ago is worse than no watch at all.
      uint32_t now = millis();
      xSemaphoreTake(g_stateLock, portMAX_DELAY);
      double lat = g_state.nav.lat.get(now, TTL_FAST);
      double lon = g_state.nav.lon.get(now, TTL_FAST);
      xSemaphoreGive(g_stateLock);
      if (isnan(lat) || isnan(lon)) { Serial.println("[anchor] no fix - not setting"); return; }
      g_alarms.anchorLat = lat; g_alarms.anchorLon = lon;
      g_alarms.anchorSet = true;
      g_alarms.cfg[ALM_ANCHOR].enabled = true;
    }
    alarmsSave();
  };

  buildOverlays();
  g_brightPct = brightLoad();
  applyBrightness(g_brightPct);

  lv_scr_load(g_mainScr);
  lv_timer_create(uiTick, UI_REFRESH_MS, NULL);
  lvgl_port_unlock();

  Serial.printf("[mem] after UI build: heap %u, largest %u, psram %u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                (unsigned)ESP.getFreePsram());

  // The CAN driver first - CanBus owns it now, and both the n2k task and the
  // recorder are its clients through the frame fan-out above.
  g_canRxHook = onCanFrame;
  g_canTxHook = onCanFrame;
  canBegin(250, 0);                  // NMEA 2000: 250 kbit/s, NORMAL mode

  // N2K next, so the bus starts filling while the card spins up.
  xTaskCreatePinnedToCore(n2kTask, "n2k", 8192, NULL, 5, NULL, 0);

  webBegin();                        // status, recordings, OTA - needs no card

  // microSD last: non-fatal, and a bad card must not stall boot. If it does
  // not mount now, loop() keeps trying.
  g_cardUp = cardBringUp();

  // The display's own screen over the network, for checking a layout without
  // standing at the helm: takes a screenshot to the card and sends it.
  server.on("/api/screenshot", HTTP_GET, handleScreenshot);
}

void loop() {
  static uint32_t t = 0, r = 0, g = 0;

  webHandle();                         // HTTP + pending reboot
  netPoll();                           // joins and scans asked for by the touch screen

  // No card yet: keep trying (see cardBringUp). Every 20 s at first, then
  // once a minute - a slot with no card in it should not cost much.
  if (!g_cardUp) {
    static uint32_t lastTry = 0, tries = 0;
    if (millis() - lastTry > (tries < 6 ? 20000UL : 60000UL)) {
      lastTry = millis(); tries++;
      g_cardUp = cardBringUp();
      if (g_cardUp) Serial.printf("[card] mounted on retry %lu\n", (unsigned long)tries);
    }
  }

  // 1 Hz gateway housekeeping: CAN stats windows, recorder rates, network
  // state machine. The underway detector ticks from uiTick, where the decoded
  // SOG and RPM already live.
  if (millis() - g >= 1000) {
    g = millis();
    canTick();
    recTick();
    netTick();
    autoTick(g_autoSogMs, g_autoEngineOn);
  }

  // CSV logging lives here, not in uiTick: loop() runs at priority 1 on the
  // same core as the LVGL task at priority 2, so a slow SD write gets preempted
  // by rendering rather than blocking it. loggerWriteRow() rate-limits itself.
  if (g_dataLogOn) {
    static N2kState& ls   = *psramNew<N2kState>();
    static AisTable& lais = *psramNew<AisTable>();
    snapshot(ls, lais);
    loggerWriteRow(ls, millis());
  }

  if (millis() - t > 60000) {
    t = millis();
    uint32_t msgs, frames;
    xSemaphoreTake(g_stateLock, portMAX_DELAY);
    msgs = g_state.rxMsgs; frames = g_state.rxFrames;
    xSemaphoreGive(g_stateLock);
    Serial.printf("[stat] n2k %u msgs / %u frames | ais %u | heap %u | psram %u | up %lus\n",
                  (unsigned)msgs, (unsigned)frames, (unsigned)g_ais.count,
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
                  (unsigned long)(millis() / 1000));
  }
  if (millis() - r > 3600000UL) { r = millis(); rtcSyncNtp(); }
  delay(10);
}
