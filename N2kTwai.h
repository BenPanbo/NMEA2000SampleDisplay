/* ============================================================================
 * N2kTwai.h  -  the NMEA2000 library riding on CanBus.h
 *
 * HISTORY. This file used to own the TWAI driver outright: it existed because
 * ttlappalainen's NMEA2000_esp32 pokes the original ESP32's CAN registers at a
 * hardcoded 0x3ff6b000 and cannot work on the S3. That standalone transport is
 * what CANLogger-Playback's CanBus.h was then modelled on - and with the two
 * projects merged, the modelling relationship inverts: CanBus.h (richer: rx
 * task with fan-out hooks, mode switching, bus-off recovery, per-second stats)
 * owns the driver, and this file shrank to the three virtuals the NMEA2000
 * library actually needs plus a feed queue.
 *
 * FRAME FLOW. CanBus's rx task (core 0, prio 6) hands every frame to the
 * .ino's onCanFrame(), which fans out to the recorder, and - through feed()
 * here - into a queue this adapter drains from the n2k task (core 0, prio 5)
 * via CANGetFrame(). Standard-ID frames never enter the queue: NMEA 2000 is
 * 29-bit only, and the recorder still sees them through its own hook.
 *
 * The queue is sized for a worst-case burst: a saturated 250 kbps bus is
 * ~2300 frames/s and the n2k task wakes every 2 ms, so 256 slots is roughly
 * 50 ms of headroom over a drain rate that keeps up anyway. If it ever
 * overflows the frame is dropped HERE (droppedFrames counts them) - never
 * blocked, because feed() runs on the rx task, and stalling that is how
 * driver queues overflow.
 *
 * Still 250 kbit/s, still N2km_ListenAndNode, for the reasons the old header
 * shouted about: a silent node drives every other transmitter to bus-off.
 * ============================================================================ */
#pragma once
#include <NMEA2000.h>
#include "CanBus.h"

#ifndef N2K_ADAPT_QUEUE
#define N2K_ADAPT_QUEUE 256
#endif

class tNMEA2000_twai : public tNMEA2000 {
public:
  tNMEA2000_twai() {
    rxq_ = xQueueCreate(N2K_ADAPT_QUEUE, sizeof(CanFrame));
  }

  // Called from the .ino's frame fan-out, on the CAN rx task. Must not block.
  void feed(const CanFrame& f) {
    if (!f.ext || f.dir) return;               // N2K is 29-bit; our own TX echoes stay out
    if (!rxq_ || xQueueSend(rxq_, &f, 0) != pdTRUE) dropped_++;
  }

  uint32_t busOffCount()   const { return g_can.busOffCount; }
  uint32_t rxFrames()      const { return g_can.rxFrames; }
  uint32_t droppedFrames() const { return dropped_; }

protected:
  // CanBus installed the driver in setup(), before the n2k task exists.
  bool CANOpen() override { return g_canOpen; }

  bool CANSendFrame(unsigned long id, unsigned char len, const unsigned char* buf,
                    bool wait_sent = true) override {
    CanFrame f;
    f.tUs = 0;
    f.id  = id;
    f.ext = 1;
    f.dlc = len > 8 ? 8 : len;
    f.dir = 1;
    memset(f.data, 0xFF, 8);
    memcpy(f.data, buf, f.dlc);
    // Short timeouts on purpose: the library retries, and the n2k task has a
    // display to feed. 8 ms is ~16 frame times at 250 kbps.
    return canTransmit(f, wait_sent ? 8 : 2);
  }

  bool CANGetFrame(unsigned long& id, unsigned char& len, unsigned char* buf) override {
    CanFrame f;
    if (!rxq_ || xQueueReceive(rxq_, &f, 0) != pdTRUE) return false;
    id  = f.id;
    len = f.dlc;
    memcpy(buf, f.data, 8);
    return true;
  }

private:
  QueueHandle_t rxq_ = nullptr;
  uint32_t      dropped_ = 0;
};
