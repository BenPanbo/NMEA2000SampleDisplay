/* ============================================================================
 * GwConfig.h  -  constants for the gateway side (recorder / cloud / web)
 *
 * Ported from CANLogger-Playback's Config.h. That box recorded into a 9.9 MB
 * flash partition; this one records onto the display's microSD, so the free-
 * space floor and the part-size cap are measured in tens of megabytes instead
 * of tens of kilobytes. Parts normally close at the top of each wall-clock
 * hour (Recorder.h) - these caps are the fallbacks for a unit with no clock
 * yet and the safety net against a runaway bus.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include "driver/gpio.h"
#include "Config.h"                     // the display's board switch (N2K_BOARD_LCD7)

#define FW_NAME     "NMEA2000SampleDisplay"
#define FW_VERSION  "1.2.6"

// ── CAN pins: one source of truth with the display's board switch ──────────
#ifndef N2K_TWAI_TX_PIN
#define N2K_TWAI_TX_PIN GPIO_NUM_15     // LCD-5 dedicated CANTX
#endif
#ifndef N2K_TWAI_RX_PIN
#define N2K_TWAI_RX_PIN GPIO_NUM_16     // LCD-5 dedicated CANRX
#endif
#define CAN_TX_PIN   N2K_TWAI_TX_PIN
#define CAN_RX_PIN   N2K_TWAI_RX_PIN
#define CAN_RX_QUEUE 128
#define CAN_TX_QUEUE 64

// ── storage: directories on the microSD, beside /charts and /tracks ────────
#define REC_DIR            "/rec"
#define META_DIR           "/meta"
#define REC_MIN_FREE_BYTES (64ULL * 1024 * 1024)   // auto-stop recording below this
#define TRIP_PREFIX        "trip_"                 // automatic underway recordings
#define TRIP_SEG_BYTES     (64 * 1024 * 1024)      // size safety net per part
#define TRIP_SEG_US        (30 * 60 * 1000000LL)   // duration cap while the clock is unset

// ── buffers (PSRAM) ─────────────────────────────────────────────────────────
#define REC_RING_BYTES   (1024 * 1024)             // write-behind; power of 2

// ── tasks ────────────────────────────────────────────────────────────────────
// Core 0: CAN rx and the N2K node. Core 1: LVGL, loop(), flash writer, cloud.
#define CORE_RT   0
#define CORE_APP  1

// Raw-link / NMEA 0183 ports: the servers themselves are not ported yet, but
// the settings struct carries their numbers so a box and a display share one
// settings dialect (and so porting the servers later is wiring, not plumbing).
#define LINK_DEFAULT_PORT 1457             // YDWG-02 RAW convention
#define NMEA_DEFAULT_PORT 1456

extern volatile uint32_t g_netActivityMs;
extern char g_softResetNote[48];
