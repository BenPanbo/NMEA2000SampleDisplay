/* ============================================================================
 * CanBus.h  -  ESP-IDF TWAI driver wrapper: receive task, transmit, recovery
 *
 * Structure mirrors N2kTwai.h in NMEA2000SampleDisplay, which is proven on
 * the S3's TWAI peripheral: NORMAL mode by default (a silent node never ACKs
 * and drives every other transmitter towards bus-off), explicit bus-off
 * recovery (the controller will NOT come back on its own), and a dedicated
 * receive task so the driver queue never overflows because the web server was
 * busy serving a page.
 *
 * Every received frame is handed to g_canRxHook, every transmitted frame to
 * g_canTxHook (the .ino fans those out to the recorder and the raw link).
 * Hooks run on the caller's task and must not block.
 * ============================================================================ */
#pragma once
#include "driver/twai.h"
#include "esp_timer.h"
#include "GwConfig.h"
#include "LogFormat.h"

enum CanState : uint8_t { CAN_STOPPED, CAN_RUNNING, CAN_ERR_PASSIVE, CAN_BUS_OFF, CAN_RECOVERING };

struct CanStats {
  uint32_t rxFrames = 0, txFrames = 0, txFailed = 0;
  uint32_t rxMissed = 0, rxOverrun = 0, busErrors = 0, busOffCount = 0;
  uint32_t txErrCnt = 0, rxErrCnt = 0;         // controller TEC / REC
  uint32_t rxWin = 0, txWin = 0, bitsWin = 0;  // per-second accumulators
  uint32_t rxFps = 0, txFps = 0, loadPct = 0;
  volatile CanState state = CAN_STOPPED;
  uint32_t txStalls = 0;                                // times the stuck TX path was flushed
  uint32_t kbps = 250;
  uint8_t  mode = 0;                                    // 0 normal, 1 listen-only, 2 no-ACK
  bool     silent = false;                              // mode == 1
  char     lastError[48] = "";
};
inline CanStats g_can;

typedef void (*CanFrameHook)(const CanFrame&);
inline CanFrameHook g_canRxHook = nullptr;
inline CanFrameHook g_canTxHook = nullptr;

inline bool          g_canOpen = false;
inline volatile bool s_canPause = false, s_canParked = true;
inline bool          s_canRecovering = false;
inline uint32_t      s_canRecoverMs = 0;
inline TaskHandle_t  s_canRxTask = nullptr;

inline const char* canModeName(uint8_t m) { return m == 1 ? "listen-only" : m == 2 ? "no-ack" : "normal"; }

inline const char* canStateName(CanState s) {
  switch (s) {
    case CAN_RUNNING:     return "running";
    case CAN_ERR_PASSIVE: return "error-passive";
    case CAN_BUS_OFF:     return "bus-off";
    case CAN_RECOVERING:  return "recovering";
    default:              return "stopped";
  }
}

// Approximate bits on the wire including stuffing, for the bus-load figure.
inline uint32_t canFrameBits(const CanFrame& f) {
  return ((f.ext ? 67 : 47) + 8 * f.dlc) * 11 / 10;
}

// An interrupt belongs to the core that installed its driver. The display's
// RGB panel is driven from an interrupt on core 1 that has about half a
// millisecond to refill a buffer, or the picture tears; this driver's
// interrupt is not in IRAM and fires once per frame on the bus (hundreds a
// second on a real boat). Installed from setup() it landed on core 1 beside
// the panel's. It goes on CORE_RT, where the rx task already lives, whichever
// task asks.
struct CanInstallJob {
  const twai_general_config_t* g; const twai_timing_config_t* t; const twai_filter_config_t* f;
  esp_err_t result; SemaphoreHandle_t done;
};
static void canInstallTask(void* p) {
  CanInstallJob* j = (CanInstallJob*)p;
  j->result = twai_driver_install(j->g, j->t, j->f);
  xSemaphoreGive(j->done);
  vTaskDelete(nullptr);
}
static esp_err_t canInstallOnRtCore(const twai_general_config_t* g, const twai_timing_config_t* t, const twai_filter_config_t* f) {
  if (xPortGetCoreID() == CORE_RT) return twai_driver_install(g, t, f);
  CanInstallJob j = { g, t, f, ESP_FAIL, xSemaphoreCreateBinary() };
  if (!j.done) return twai_driver_install(g, t, f);
  if (xTaskCreatePinnedToCore(canInstallTask, "canInst", 4096, &j, 10, nullptr, CORE_RT) != pdPASS) {
    vSemaphoreDelete(j.done);
    return twai_driver_install(g, t, f);
  }
  xSemaphoreTake(j.done, portMAX_DELAY);       // j lives on this stack: wait for it, however long
  vSemaphoreDelete(j.done);
  return j.result;
}

static bool canInstall(uint32_t kbps, uint8_t mode) {
  // NO_ACK: the controller treats a transmission as successful without an
  // acknowledgement. Other nodes still receive the frames normally. This is
  // the mode for a bench where the only listener is a sniffer (a CANable in
  // listen-only mode, n2k-scanner's default) - in NORMAL mode such a bus can
  // never ACK, the controller goes error-passive and every transmit stalls.
  twai_mode_t tm = mode == 1 ? TWAI_MODE_LISTEN_ONLY : mode == 2 ? TWAI_MODE_NO_ACK : TWAI_MODE_NORMAL;
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(CAN_TX_PIN, CAN_RX_PIN, tm);
  g.rx_queue_len = CAN_RX_QUEUE;
  g.tx_queue_len = CAN_TX_QUEUE;
  twai_timing_config_t t;
  switch (kbps) {
    case 125:  t = TWAI_TIMING_CONFIG_125KBITS(); break;
    case 500:  t = TWAI_TIMING_CONFIG_500KBITS(); break;
    case 1000: t = TWAI_TIMING_CONFIG_1MBITS();   break;
    default:   kbps = 250; t = TWAI_TIMING_CONFIG_250KBITS(); break;
  }
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  esp_err_t e = canInstallOnRtCore(&g, &t, &f);
  if (e != ESP_OK) {
    snprintf(g_can.lastError, sizeof(g_can.lastError), "install: %s", esp_err_to_name(e));
    return false;
  }
  e = twai_start();
  if (e != ESP_OK) {
    snprintf(g_can.lastError, sizeof(g_can.lastError), "start: %s", esp_err_to_name(e));
    twai_driver_uninstall();
    return false;
  }
  g_can.kbps = kbps;
  g_can.mode = mode;
  g_can.silent = mode == 1;
  g_can.state = CAN_RUNNING;
  g_can.lastError[0] = 0;
  s_canRecovering = false;
  Serial.printf("[can] up: %lu kbps, %s, TX=%d RX=%d\n", (unsigned long)kbps,
                canModeName(mode), (int)CAN_TX_PIN, (int)CAN_RX_PIN);
  return true;
}

// A frame that nobody acknowledges is retried forever by the controller: the
// TX queue fills, every twai_transmit() times out, and the player stalls 20 ms
// per frame while the bus fills with error frames. After a second of that we
// stop/start the driver, which discards the queue, so playback keeps its
// timing (dropping frames) and the bus gets a breather.
static uint8_t s_txStuckPolls = 0;

static void canPollStatus() {
  twai_status_info_t st;
  if (twai_get_status_info(&st) != ESP_OK) return;
  if (st.state == TWAI_STATE_RUNNING && st.msgs_to_tx >= CAN_TX_QUEUE - 1 && st.tx_error_counter >= 96) {
    if (++s_txStuckPolls >= 4) {
      s_txStuckPolls = 0;
      twai_stop();
      twai_start();
      g_can.txStalls++;
      Serial.printf("[can] TX stuck (TEC %lu, nobody ACKing?) - queue flushed (#%lu)\n",
                    (unsigned long)st.tx_error_counter, (unsigned long)g_can.txStalls);
      return;
    }
  } else {
    s_txStuckPolls = 0;
  }
  g_can.txErrCnt  = st.tx_error_counter;
  g_can.rxErrCnt  = st.rx_error_counter;
  g_can.rxMissed  = st.rx_missed_count;
  g_can.rxOverrun = st.rx_overrun_count;
  g_can.busErrors = st.bus_error_count;

  if (st.state == TWAI_STATE_BUS_OFF) {
    g_can.state = CAN_BUS_OFF;
    if (!s_canRecovering && twai_initiate_recovery() == ESP_OK) {
      s_canRecovering = true;
      s_canRecoverMs = millis();
      g_can.state = CAN_RECOVERING;
      Serial.println("[can] BUS_OFF - recovery started");
    }
  } else if (st.state == TWAI_STATE_STOPPED) {
    if (s_canRecovering) {
      if (twai_start() == ESP_OK) {
        s_canRecovering = false;
        g_can.busOffCount++;
        g_can.state = CAN_RUNNING;
        Serial.printf("[can] recovered after %lu ms (bus-off #%lu)\n",
                      (unsigned long)(millis() - s_canRecoverMs), (unsigned long)g_can.busOffCount);
      }
    } else {
      g_can.state = CAN_STOPPED;
    }
  } else if (st.state == TWAI_STATE_RECOVERING) {
    g_can.state = CAN_RECOVERING;
  } else {
    s_canRecovering = false;
    g_can.state = (st.tx_error_counter >= 128 || st.rx_error_counter >= 128) ? CAN_ERR_PASSIVE : CAN_RUNNING;
  }
}

static void canRxTask(void*) {
  twai_message_t m;
  int64_t lastStatus = 0;
  for (;;) {
    if (s_canPause || !g_canOpen) {
      s_canParked = true;
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    s_canParked = false;
    if (twai_receive(&m, pdMS_TO_TICKS(50)) == ESP_OK && !m.rtr) {
      CanFrame f;
      f.tUs = esp_timer_get_time();
      f.id  = m.identifier;
      f.ext = m.extd ? 1 : 0;
      f.dlc = m.data_length_code > 8 ? 8 : m.data_length_code;
      f.dir = 0;
      memcpy(f.data, m.data, 8);
      g_can.rxFrames++;
      g_can.rxWin++;
      g_can.bitsWin += canFrameBits(f);
      if (g_canRxHook) g_canRxHook(f);
    }
    int64_t now = esp_timer_get_time();
    if (now - lastStatus > 250000) {
      lastStatus = now;
      canPollStatus();
    }
  }
}

inline bool canBegin(uint32_t kbps, uint8_t mode) {
  g_canOpen = canInstall(kbps, mode);
  if (!s_canRxTask)
    xTaskCreatePinnedToCore(canRxTask, "canRx", 4096, nullptr, 6, &s_canRxTask, CORE_RT);
  return g_canOpen;
}

// Tear down and re-install with new parameters. Parks the rx task first so
// nothing is inside twai_receive() while the driver is uninstalled.
inline bool canReconfigure(uint32_t kbps, uint8_t mode) {
  s_canPause = true;
  for (int i = 0; i < 50 && !s_canParked; i++) vTaskDelay(pdMS_TO_TICKS(10));
  if (g_canOpen) {
    twai_stop();
    twai_driver_uninstall();
    g_canOpen = false;
    g_can.state = CAN_STOPPED;
  }
  g_canOpen = canInstall(kbps, mode);
  s_canPause = false;
  return g_canOpen;
}

// Queue a frame. Returns false if the bus is down, in listen-only mode, or
// the tx queue stayed full for timeoutMs. Successful queueing fires the tx hook.
inline bool canTransmit(const CanFrame& fin, uint32_t timeoutMs) {
  if (!g_canOpen || g_can.silent || s_canPause) return false;
  if (g_can.state != CAN_RUNNING && g_can.state != CAN_ERR_PASSIVE) { g_can.txFailed++; return false; }
  twai_message_t m = {};
  m.identifier       = fin.ext ? (fin.id & 0x1FFFFFFF) : (fin.id & 0x7FF);
  m.extd             = fin.ext ? 1 : 0;
  m.data_length_code = fin.dlc > 8 ? 8 : fin.dlc;
  memcpy(m.data, fin.data, 8);
  if (twai_transmit(&m, pdMS_TO_TICKS(timeoutMs)) != ESP_OK) {
    g_can.txFailed++;
    return false;
  }
  g_can.txFrames++;
  g_can.txWin++;
  g_can.bitsWin += canFrameBits(fin);
  if (g_canTxHook) {
    CanFrame f = fin;
    f.dir = 1;
    f.tUs = esp_timer_get_time();
    g_canTxHook(f);
  }
  return true;
}

// 1 Hz from loop(): turn the accumulators into rates.
inline void canTick() {
  g_can.rxFps = g_can.rxWin;   g_can.rxWin = 0;
  g_can.txFps = g_can.txWin;   g_can.txWin = 0;
  uint32_t bits = g_can.bitsWin; g_can.bitsWin = 0;
  uint32_t pct = g_can.kbps ? bits / (g_can.kbps * 10) : 0;
  g_can.loadPct = pct > 100 ? 100 : pct;
}
