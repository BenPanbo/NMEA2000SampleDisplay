/* ============================================================================
 * N2kTwai.h  -  tNMEA2000 transport over the ESP-IDF TWAI driver (ESP32-S3)
 *
 * WHY THIS FILE EXISTS AT ALL
 * ---------------------------
 * The obvious choice is Timo Lappalainen's NMEA2000_esp32 library, and on an
 * original ESP32 it is the right one. It cannot work here: it drives the CAN
 * peripheral through hardcoded register pokes at base address 0x3ff6b000
 * (see its ESP32_CAN_def.h). On the ESP32-S3 the controller is TWAI and lives
 * at a different address with a different layout, so that library compiles and
 * then reads garbage or faults. There is no S3 support in it.
 *
 * The fix is small: tNMEA2000 only demands three virtuals - open the link, send
 * a frame, get a frame. Everything hard about NMEA 2000 (fast-packet
 * reassembly, address claiming, product information, group functions) is in the
 * portable core library above this. So rather than take on a third-party S3
 * fork, this file implements those three against the official IDF TWAI driver -
 * the same driver the rest of this project already uses.
 *
 * BUS PARAMETERS ARE NOT NEGOTIABLE
 * ---------------------------------
 * NMEA 2000 is 250 kbit/s, 29-bit extended IDs, always. Unlike the OBD build
 * that preceded this project there is no auto-baud step and no need for one:
 * a marine backbone that is not 250k is not an NMEA 2000 backbone.
 *
 * NORMAL mode, not LISTEN_ONLY, even though this is "just a display". A silent
 * node never ACKs, and a bus whose frames go unacknowledged drives every
 * transmitter into error-passive and then bus-off. Listening politely is
 * actively harmful on CAN. We also want a real address claim so chartplotters
 * and engine gateways can see the display in their device lists.
 *
 * >>> ON-HARDWARE VERIFY: the LCD-5's CAN transceiver is NOT galvanically
 *     isolated and the board is not powered from the N2k bus. See README for
 *     the wiring that keeps that safe.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <NMEA2000.h>
#include "driver/twai.h"

#ifndef N2K_TWAI_TX_PIN
#define N2K_TWAI_TX_PIN GPIO_NUM_15      // LCD-5 dedicated CANTX
#endif
#ifndef N2K_TWAI_RX_PIN
#define N2K_TWAI_RX_PIN GPIO_NUM_16      // LCD-5 dedicated CANRX
#endif

// A busy backbone (engine gateway at 10 Hz + AIS + GNSS) runs well over 500
// frames/s. The RX queue only has to cover the gap between ParseMessages()
// calls; 64 frames is ~120 ms of headroom at that rate, comfortably more than
// one UI tick, and costs 1 KB.
#ifndef N2K_TWAI_RX_QUEUE
#define N2K_TWAI_RX_QUEUE 64
#endif
#ifndef N2K_TWAI_TX_QUEUE
#define N2K_TWAI_TX_QUEUE 16
#endif

class tNMEA2000_twai : public tNMEA2000 {
public:
  tNMEA2000_twai(gpio_num_t txPin = N2K_TWAI_TX_PIN, gpio_num_t rxPin = N2K_TWAI_RX_PIN)
    : txPin_(txPin), rxPin_(rxPin) {}

  bool isOpen() const { return open_; }

  // Bus-off recovery. The TWAI controller takes itself off the bus after 256
  // transmit errors - a shorted backbone, a disconnected terminator, someone
  // hot-plugging a drop cable. It will NOT come back on its own; recovery has
  // to be initiated, and then the driver must be restarted once it completes.
  // Called from the N2K task loop, so a bus fault heals when the cable does
  // instead of needing a power cycle.
  void poll() {
    twai_status_info_t st;
    if (!open_ || twai_get_status_info(&st) != ESP_OK) return;

    if (st.state == TWAI_STATE_BUS_OFF && !recovering_) {
      Serial.println("[n2k] BUS_OFF - initiating recovery");
      if (twai_initiate_recovery() == ESP_OK) { recovering_ = true; recoverMs_ = millis(); }
    } else if (st.state == TWAI_STATE_STOPPED && recovering_) {
      // Recovery finished; the driver parks in STOPPED and must be restarted.
      if (twai_start() == ESP_OK) {
        recovering_ = false;
        busOffCount_++;
        Serial.printf("[n2k] recovered after %lu ms (bus-off #%lu)\n",
                      (unsigned long)(millis() - recoverMs_), (unsigned long)busOffCount_);
      }
    } else if (st.state == TWAI_STATE_RUNNING) {
      recovering_ = false;
    }
  }

  uint32_t busOffCount() const { return busOffCount_; }
  uint32_t rxFrames()    const { return rxFrames_; }

  // Raw-frame observer. tNMEA2000 owns the receive path, so nothing else can
  // read the bus without stealing frames from the reassembler. This hook hands
  // every accepted frame to a listener (N2kLogger's candump recorder) on the
  // way past, which is the only safe way to tap raw traffic here.
  // Called on the N2K task; the callback must not block.
  void setFrameObserver(void (*cb)(uint32_t id, uint8_t len, const uint8_t* data)) {
    observer_ = cb;
  }

protected:
  // ── tNMEA2000 transport contract ─────────────────────────────────────────
  bool CANOpen() override {
    if (open_) return true;

    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(txPin_, rxPin_, TWAI_MODE_NORMAL);
    g.rx_queue_len = N2K_TWAI_RX_QUEUE;
    g.tx_queue_len = N2K_TWAI_TX_QUEUE;

    twai_timing_config_t t = TWAI_TIMING_CONFIG_250KBITS();     // NMEA 2000, fixed
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();   // we decode selectively

    esp_err_t e = twai_driver_install(&g, &t, &f);
    if (e != ESP_OK) { Serial.printf("[n2k] twai_driver_install failed: %s\n", esp_err_to_name(e)); return false; }
    e = twai_start();
    if (e != ESP_OK) {
      Serial.printf("[n2k] twai_start failed: %s\n", esp_err_to_name(e));
      twai_driver_uninstall();
      return false;
    }
    open_ = true;
    Serial.printf("[n2k] TWAI up: 250k, TX=%d RX=%d\n", (int)txPin_, (int)rxPin_);
    return true;
  }

  bool CANSendFrame(unsigned long id, unsigned char len, const unsigned char* buf,
                    bool wait_sent) override {
    if (!open_ || len > 8) return false;

    twai_message_t m = {};
    m.identifier       = id;
    m.extd             = 1;          // NMEA 2000 is always 29-bit
    m.data_length_code = len;
    memcpy(m.data, buf, len);

    // Zero timeout when the caller doesn't need to block: tNMEA2000 treats a
    // false return as "buffer it and retry", which is exactly right. Blocking
    // the N2K task on a wedged bus would stall receive as well as transmit.
    TickType_t to = wait_sent ? pdMS_TO_TICKS(20) : 0;
    return twai_transmit(&m, to) == ESP_OK;
  }

  bool CANGetFrame(unsigned long& id, unsigned char& len, unsigned char* buf) override {
    if (!open_) return false;

    twai_message_t m;
    if (twai_receive(&m, 0) != ESP_OK) return false;   // non-blocking: the caller polls
    rxFrames_++;

    // Standard-ID or RTR frames are not NMEA 2000. Dropping them here keeps
    // junk out of the fast-packet reassembler, which keys on the PGN in a
    // 29-bit ID and would otherwise index into nonsense.
    if (!m.extd || m.rtr) return false;

    id  = m.identifier;
    len = m.data_length_code;
    memcpy(buf, m.data, m.data_length_code);
    if (observer_) observer_(id, len, buf);
    return true;
  }

private:
  gpio_num_t txPin_, rxPin_;
  bool       open_       = false;
  bool       recovering_ = false;
  uint32_t   recoverMs_  = 0;
  uint32_t   busOffCount_ = 0;
  uint32_t   rxFrames_   = 0;
  void     (*observer_)(uint32_t, uint8_t, const uint8_t*) = nullptr;
};
