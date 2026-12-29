/* ============================================================================
 * Config.h  -  NVS-backed WiFi config
 *
 * WiFi credentials in NVS (edited from the touchscreen Settings screen) plus
 * the scan/connect helpers Settings.h builds on.
 *
 * WiFi is NOT part of the boat data path - every value on this display comes
 * off the NMEA 2000 backbone. Its only job is letting NTP set the RTC, so the
 * clock in the status strip is right. The device is fully functional with no
 * network configured, which is the normal state offshore.
 * ============================================================================ */
#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>

/* ── which Waveshare panel this build targets ────────────────────────────────
 *
 * Two boards, one firmware. The display side needs NO switch at all: the 5"
 * and 7" panels are the same 800x480 glass electrically - identical RGB pins,
 * timings, GT911 touch and CH422G expander (the panel library's two board
 * files differ only in their name string). What differs is where CAN lives:
 *
 *   LCD-5   dedicated transceiver on GPIO15 (TX) / GPIO16 (RX)
 *   LCD-7   transceiver shares GPIO20 (TX) / GPIO19 (RX) with native USB,
 *           behind a mux the CH422G drives: EXIO5 HIGH routes CAN, LOW routes
 *           USB. Verified against Waveshare's own TWAI demo, which raises
 *           USB_SEL before installing the driver - the wiki's prose is
 *           ambiguous enough that the demo is the reference.
 *
 * Build for the 7" by uncommenting the define below (or passing
 * -DN2K_BOARD_LCD7), and selecting the matching board in the IDE:
 * "Waveshare ESP32-S3-Touch-LCD-7". Two things follow from the shared pins:
 * while this firmware runs on the 7", the USB-C port is power-only (its data
 * lines belong to the bus), and flashing still works because the mux reverts
 * to USB at reset. Serial debug is on UART0 either way.
 *
 * Powering the 7": Type-C 5 V ONLY - there is no wide-voltage input on this
 * board, and boat 12 V applied directly will destroy it. Use a 12V-to-5V
 * USB-C buck rated for 2 A or more.
 */
// #define N2K_BOARD_LCD7

#ifdef N2K_BOARD_LCD7
  #define N2K_TWAI_TX_PIN  GPIO_NUM_20
  #define N2K_TWAI_RX_PIN  GPIO_NUM_19
  #define N2K_CAN_SEL_EXIO 5             // CH422G EXIO5: HIGH = CAN, LOW = USB
#endif

// WiFi credentials, scanning and connecting all live in Net.h / GwSettings.h.
// This file used to keep a second copy of the credentials and its own blocking
// connect; two owners of one radio is how the unit ended up unable to join a
// new network (see the header of Net.h).
