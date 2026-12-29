# NMEA 2000 Sample Display

Touchscreen multifunction display for a marine **NMEA 2000** backbone, on the
Waveshare **ESP32-S3-Touch-LCD-5** (800x480; the 5B at 1024x600 also works —
the layout derives from the panel resolution). Four tabs: **Environment**,
**Engine**, **Navigation**, **Chart**.

Descendant of the Transit OBD trip computer that shared this workspace; the
display port, panel config and LVGL bring-up carry over, everything about the
data path is new.

---

## What it shows

**Environment** — depth (large, with the sender's offset reference spelled out),
apparent and true wind as separate readouts, speed through water, ground wind
direction, trip log, and a slow row: sea/air temperature, barometer, humidity,
heel and trim.

**Engine** — one column per engine instance (port/starboard), each with RPM,
coolant, oil pressure and temperature, alternator volts, fuel rate and hours.
Underneath: total burn, economy in distance-per-volume, gear, and bar rows for
tanks and batteries.

**Navigation** — position in degrees + decimal minutes, GNSS fix quality
(method, satellite count, HDOP) as a permanent readout, SOG/COG/heading/STW, the
active route leg (XTE, DTW, BTW, VMG, TTG), and an anchor-watch control.

**Chart** — own ship with a six-minute COG predictor, live breadcrumb, AIS
targets with course vectors, active waypoint and leg, range rings, anchor
circle. North-up or course-up, pan by drag, zoom by button. A saved trip track
can be overlaid (Tracks button), and a strip along the bottom shows today's
under-way time, distance and fuel.

**Menu** — bus diagnostics, settings (WiFi + units), **alarms**, data logging,
raw capture, screenshot, screen recording, clear breadcrumb, chart reload,
brightness.

---

## Two design rules worth knowing before you read the code

**Every value carries a timestamp, and stale values disappear.** This is the
single most important behaviour in the project. NMEA 2000 is broadcast, not
request/response: a value simply stops arriving when its sender is unplugged,
floods a connector, or loses its own sensor. A depth of 12.0 ft that stopped
updating four minutes ago looks exactly like a live 12.0 ft — and that is the
reading that puts a boat on the bottom. So every field is an `N2kVal` carrying
the `millis()` of its last update, every read goes through `get(now, ttl)`, and
anything past its TTL returns `NAN` and renders as a grey `--`.

**Units are SI internally and converted once, at the pixel.** Depth in metres,
speed in m/s, angles in radians, pressure in pascals, temperature normalised
from the library's Kelvin to Celsius at the decode boundary. Alarm thresholds,
CPA math, chart projection and the CSV log all speak one language, and changing
a display unit can never corrupt stored state.

---

## Architecture

```
n2kTask (core 0)        uiTick (core 1, LVGL timer, 250 ms)
  ParseMessages()  ──►  g_state  ──► one snapshot under g_stateLock
  N2kHandlers.h              │       then update the VISIBLE tab from the copy
  (PGN → N2kState)           │
                       g_stateLock
```

The split is not decorative: LVGL can block for tens of milliseconds on a
full-screen redraw, and a busy backbone overflows a 64-frame RX queue in about
130 ms. Parsing on the UI thread would drop messages every time the chart
redrew.

| File | Role |
|---|---|
| `NMEA2000SampleDisplay.ino` | Board/LVGL bring-up, tabview, tasks, menu, alarm banner |
| `N2kTwai.h` | `tNMEA2000` transport over the ESP-IDF TWAI driver (**see below**) |
| `N2kHandlers.h` | One decoder per PGN → `N2kState` |
| `N2kState.h` | The data model; TTLs, staleness, derived helpers |
| `Units.h` | SI → display-unit conversion, position/time formatting |
| `ChartGeo.h` | Mercator projection, haversine distance, bearings |
| `AisTargets.h` | AIS target table, CPA/TCPA |
| `Alarms.h` | Threshold engine: debounce, hysteresis, acknowledge |
| `ChartFormat.h` | The `.n2c` format and its parser (pure C++, host-tested) |
| `ChartData.h` | PSRAM pools and SD glue around that parser |
| `Header.h` | Tab shell and the shared value-card widget |
| `EnvTab.h` `EngineTab.h` `NavTab.h` `ChartTab.h` | The four tabs |
| `BusStatus.h` | Link/traffic/device-list diagnostics |
| `N2kLogger.h` | Decoded CSV + raw candump to microSD |
| `TripStats.h` | Trip detection, per-trip and per-day distance/fuel/time |
| `TrackFile.h` | Per-trip `.trk` recording and the saved-track catalogue |
| `TrackBrowser.h` | Screen for picking a saved track to overlay |
| `AlarmsScreen.h` | Enable and set every alarm threshold |
| `Screenshot.h` | Screen capture to BMP on the card |

`Units.h`, `N2kState.h`, `ChartGeo.h`, `AisTargets.h`, `Alarms.h`,
`TripStats.h` and `ChartFormat.h` are Arduino-free and unit-tested on a host —
see [Tests](#tests).

---

## The ESP32-S3 CAN problem

**`NMEA2000_esp32` does not work on the S3.** It drives the CAN peripheral
through hardcoded register pokes at `0x3ff6b000` (its `ESP32_CAN_def.h`), which
is the original ESP32's controller. On the S3 the peripheral is TWAI, at a
different address with a different layout — it compiles, then reads garbage.

`N2kTwai.h` implements the three virtuals `tNMEA2000` actually requires
(`CANOpen`, `CANSendFrame`, `CANGetFrame`) against the official IDF TWAI
driver. Everything hard about NMEA 2000 — fast-packet reassembly, address
claiming, group functions — stays in the portable core library above it.

Two things it does deliberately:

- **250 kbit/s, fixed.** A marine backbone that is not 250k is not NMEA 2000.
  No auto-baud, unlike the OBD build.
- **`TWAI_MODE_NORMAL` and `N2km_ListenAndNode`, not listen-only.** A node that
  never ACKs drives every transmitter on the bus to error-passive and then
  bus-off. Listening "politely" is the most destructive thing you can do to a
  CAN bus. The display claims a real address and answers product-information
  requests, so other devices can list it.

Bus-off recovery is handled in `poll()`: the controller does *not* return on its
own after 256 transmit errors, so recovery is initiated and the driver restarted
when it completes. A crushed drop cable heals when the cable does.

---

## Two boards, one firmware

The default build targets the **Waveshare ESP32-S3-Touch-LCD-5**. The 7"
sibling (**ESP32-S3-Touch-LCD-7**) runs the same firmware — the two panels are
electrically identical (same 800x480 glass, RGB timing, GT911 touch, CH422G
expander) — with one build switch:

1. Uncomment `#define N2K_BOARD_LCD7` at the top of `Config.h`.
2. Select **Tools → Board → Waveshare ESP32-S3-Touch-LCD-7** in the IDE.

What the switch changes: on the LCD-7, CAN shares GPIO19/20 with native USB
behind a mux (CH422G EXIO5, driven HIGH for CAN at boot). Consequences: while
the firmware runs, the 7"'s USB-C port is **power-only**; flashing still works
because the mux reverts to USB at reset.

**Power differs between the boards, and it matters.** The LCD-5 has a 7–36 V
DC terminal, so boat 12 V goes straight in. The LCD-7 is **Type-C 5 V only** —
there is no wide-voltage input, and 12 V applied to it is fatal. Feed it from a
12V-to-5V USB-C buck rated 2 A or more.

## Wiring — read this before connecting to a real backbone

- **CAN on GPIO15 (TX) / GPIO16 (RX)** — the LCD-5's dedicated CAN pins
  (GPIO20/19 on the LCD-7; see above).
- **Leave the board's 120-ohm termination switch OFF.** An NMEA 2000 backbone is
  terminated at its two ends. A third terminator on a drop cable unbalances it.
- **Power the display from the house bank, not the N2K bus.** Bus power is
  budgeted in LEN units (50 mA each) and this display draws several hundred
  milliamps with the backlight up. The LCD-5's DC terminal takes 7–36 V, so
  12 V house power goes straight in; the LCD-7 needs a 5 V buck (see "Two
  boards, one firmware" above).
- **The transceiver is not galvanically isolated.** Bonding house ground to the
  backbone shield through the display is a real corrosion path on a metal boat.
  Use an isolated CAN transceiver on the drop if that applies to you.
- **microSD** (logging + charts): SPI on GPIO11 MOSI / 12 SCK / 13 MISO, with
  chip-select on the CH422G expander's **EXIO4**, not a GPIO. The sketch holds
  EXIO4 low and hands `SD.begin()` a dummy CS.

---

## Charts

**NOAA ENCs cannot be read directly on this device**, and there is no raster
fallback — NOAA has finished sunsetting its RNC raster charts, so ENC vector
data is the only NOAA product that still exists.

ENCs are S-57: ISO/IEC 8211 records carrying a full object catalogue, spatial
primitives stitched by pointer, and sequenced update cells (`.001`, `.002`, …)
that must be applied over the base cell before the data is even correct. A
single harbour cell is megabytes of that. An 8211 reader plus the S-57 object
model plus update application on an ESP32-S3 is a project, not a feature — and
it would still be too slow to pan.

So: **bake on a laptop, draw on the device.** A desktop converter walks the ENC
cells once (GDAL has a mature S-57 driver, so this is a short script rather than
a parser) and emits the flat little-endian format specified at the top of
`ChartData.h` — already reduced to the handful of feature classes this display
draws, pre-sorted so the renderer paints back-to-front in one linear pass.

### Using it

```bash
brew install gdal
python3 tools/enc2n2c.py US5MA13M.000 -o /Volumes/CARD/charts/US5MA13M.n2c
```

Full instructions — where to download cells, what the band digit in the name
means, why the `.001`/`.002` update files must sit alongside the base cell, and
what to do when a cell is too big for the device pools — are in
[tools/README.md](tools/README.md).

**SCAMIN is honoured.** Nearly every S-57 object carries a minimum display
scale, and the renderer checks it against the real display scale derived from
the view range and the panel's physical pixel pitch. Without that, a harbour
cell paints every buoy and sounding in the port at passage zoom: unreadable and
slow. This is why the format is version 2 — v1 had no scale field.

**Budget.** The device allocates 20,000 features and 400,000 points (~3.4 MB of
PSRAM). The converter reports its totals and refuses to write an over-budget
cell rather than producing one the ESP32 will reject at sea; `--simplify`,
`--sounding-step`, `--no-soundings` and `--min-scamin` bring a large harbour
cell down.

**This is a plot, not an ECDIS.** No S-52 symbology, no light sectors, no
official colour tables, no text labels — simplified geometry with conventional
shallow-light/deep-dark shading. With no cell for the area the tab still draws
own ship, COG predictor, track, AIS, waypoint, range rings and the anchor
circle, which is what any plotter shows off-chart.

**This is not a certified navigation system.** It is a display for data that
other instruments produce. Carry paper.

---

## Recording, upload and OTA (the gateway half)

The display carries the recorder/cloud/web stack from CANLogger-Playback
(same author, same settings dialect). What runs today:

- **Automatic trip recording.** Underway (SOG at or above 2 kn held 30 s, or
  optionally an engine) starts a `.CAN` recording (YDVR format) under `/rec`
  on the microSD. **Parts close at the top of each wall-clock hour** and the
  cloud task uploads each closed part immediately, oldest first - a long
  passage is on its way to the repository while the boat is still moving.
  **Three minutes stopped closes the recording** and ships the final part.
- **Web page** at `http://n2kdisplay.local/` (STA with AP fallback
  `N2KDisplay`/`n2kdisplay`): live status, the recordings list with download
  and delete, manual record, reboot, and **OTA firmware upload** - export the
  `.bin` from the IDE and install it from any browser. OTA is refused while a
  recording runs.
- **Recording stats** on the page while a recording runs: elapsed time,
  messages, average and current message rate, size and data rate, devices
  and message types heard, drops, and how long the card lasts at this rate.
- **A recorder fault restarts the trip; only a person's Stop holds it off.**
  If the card errors under way the trip resumes as a new file within seconds
  (backing off if it keeps failing). Every recording's end and its reason is
  shown on the page and appended to `/events.log` on the card.
- **One CAN driver.** `CanBus.h` owns the TWAI peripheral; the NMEA2000
  library rides on it through the slimmed `N2kTwai.h` adapter, and the
  recorder taps the same frame fan-out. The old raw candump capture is gone
  (the `.CAN` recording is that log, done better); the decoded CSV log stays.
- **Not ported yet, deliberately:** the replay player, raw-link WiFi CAN
  streaming, NMEA 0183 server, YD device config, and the full web app. The
  player in particular stays out until it has a bench-mode interlock - this
  unit lives on a live backbone, and playback transmits.

Unlike the DIN-rail box, this unit **never restarts itself over a dead
network** - the watchdog cycles WiFi and gives up, because it is also the
chartplotter.

**One owner for the radio.** `Net.h` is the only code that calls the WiFi
driver, always from `loop()`. The Settings screen leaves a request (scan,
join) and shows the answer, including *why* a join failed; credentials are
saved only after they have worked. Auto-reconnect is off on purpose: with it
on, a unit carried out of range of its saved network sits in "connecting" for
ever, the driver then refuses any new configuration (`sta is connecting,
cannot set config`), and the radio never stops scanning. Retries back off
from 15 s to 2 min instead, so under way the radio is almost always idle.

## Alarms

Depth (shallow/deep), anchor drag, engine overheat, low oil pressure, low
battery, AIS collision risk, depth-signal loss.

**Menu → Alarms** enables each one and sets its threshold with -/+ steppers —
a slider cannot resolve 8 ft from 9 ft, and an on-screen keyboard is unusable
with wet hands. Thresholds are stored in SI and converted to and from your
display units on every edit, so switching feet to metres can never silently
reinterpret a shallow-water limit. Everything persists in NVS. Unacknowledged alarms raise a
blinking banner across the top; acknowledging hides the banner but leaves the
alarm latched while the condition holds.

Every alarm has a **debounce** and **hysteresis**, which is the entire design.
A naive `if (depth < limit)` is useless on a boat: a sounder loses bottom on
aeration from your own wake and reports 0.9 m for one broadcast; a tank sender
crosses a threshold twice a second in a beam sea. An alarm that cries wolf gets
muted, and a muted alarm protects nothing.

Three behaviours worth calling out:

- A **NAN holds state** — a dropout can neither raise nor clear an alarm.
- **Engine stopped is a definitive clear** for oil pressure, not a dropout. A
  stopped engine legitimately reads zero, and treating that as a NAN would latch
  the warning on forever after you shut a sick engine down.
- **Acknowledge re-arms on clear.** Acking a shallow-water alarm silences *this*
  scare, not the next one.

---

## Trips, tracks and day statistics

A **trip** is inferred, since no PGN announces departure: it opens when the boat
is genuinely under way (SOG above a walking pace, or an engine actually
turning) held for 20 seconds, and closes only after **ten minutes** genuinely
stopped. That grace period is the point — without it a lock, a bridge, a fuel
dock or lunch each end the trip, and one day's run becomes fourteen files.

Each trip writes `/tracks/NNNN.trk`. **Chart → Tracks** lists them by date,
distance and duration; picking one overlays it on the chart in teal, under the
live breadcrumb. Long tracks are decimated to fit the display buffer rather
than truncated — a whole coarse passage beats the first two hours of a fine one.

The track format tolerates power loss by design. Summary fields are only known
at trip end, so they are patched into the header on close; the reader therefore
**never trusts that header's point count** and derives the true count from the
file size, marking such a trip "(interrupted)". A trip cut short by a battery
switch still draws its whole track.

**Day statistics** (bottom of the chart) accumulate from local midnight
regardless of trip state, so fuel burned idling at anchor still counts. They
survive a power cycle via NVS. Distance is SOG x dt and fuel is rate x dt —
integrated, never differenced from position: a moored boat's GNSS fix wanders
metres a minute, and summing that jitter would have you steaming twenty miles
overnight.

---

## Logging

Two logs, from the Menu. Neither substitutes for the other.

- **`/logs/NNNN.csv`** — one row per second of decoded state, in SI, with units
  in the column names. NAN is written as an **empty field**, not a zero: every
  spreadsheet reads empty as missing, whereas a logged `0` knots of wind is
  indistinguishable from a dead anemometer once the file leaves the device.
- **`/raw/NNNN.log`** — candump format, every CAN frame, tapped from the RX path
  via `N2kTwai::setFrameObserver`. Re-reads in SavvyCAN, python-can and
  `canplayer` unchanged.

---

## Screenshots

**Menu → Screenshot** writes the current screen to `/shots/NNNN.bmp` on the card.
The menu hides itself and the capture fires 200 ms later, so you get the screen
you wanted rather than a picture of the menu.

**Menu → Start Screen Recording** captures into `/shots/recNNN/0000.bmp`,
`0001.bmp`, … every 5 seconds until stopped. It is a **time-lapse still
sequence, not video**, and the name in the code says so deliberately: a frame is
1.15 MB and writing it over SPI to an SD card takes on the order of a second, so
anything near a real frame rate is off the table. It is meant for showing an
intermittent fault to someone who is not on the boat. Assemble a sequence with
e.g. `ffmpeg -framerate 10 -i %04d.bmp out.mp4`. While recording, the status
line under the tab bar turns red — it is easy to leave running and it will fill
a card.

Two implementation notes, because the obvious approaches are both wrong here:

- **Not `lv_snapshot_take()`.** It re-renders one object tree into a fresh
  768 KB buffer and captures `lv_scr_act()` only — not `lv_layer_top()`, where
  the alarm banner and menu live. A screenshot documenting a shallow-water alarm
  that does not contain the alarm banner is worthless. This board's port runs
  full-refresh (`LVGL_PORT_AVOID_TEARING_MODE = 2`), so LVGL already composites
  every layer into its draw buffer each render; the capture forces a synchronous
  redraw and reads that. No extra memory, and it is exactly what is on screen.
- **24-bit BMP, uncompressed.** Bigger than a 16-bit BMP or a PNG, and the one
  raster format everything opens without argument. Rows are converted one at a
  time so no second full-screen buffer is allocated.

`Screenshot.h` carries an `ON-HARDWARE VERIFY` note: with triple buffering,
`buf_act` may have advanced by the time `lv_refr_now()` returns, which would show
up as captures being one frame stale. The fix, if you see it, is one line and is
described in that comment.

---

## Build

Arduino IDE against the vendor LCD-5 example stack (ESP32_Display_Panel + LVGL
8.3.x with the `lv_conf.h` here), or PlatformIO via `platformio.ini`.

**Tools settings** (WROOM-1-N16R8 — the frame buffers live in PSRAM, so the
PSRAM setting is not optional):

- Board: *ESP32S3 Dev Module*
- **PSRAM: OPI PSRAM** — leaving this Disabled gives `no mem for frame buffer`
  and a boot loop in `setupDisplay()`
- Flash Size: *16MB (128Mb)*. The partition table comes from `partitions.csv`
  in the sketch folder (two 3 MB app slots), which the build uses whatever
  *Tools > Partition Scheme* says. Pick *16M Flash (3MB APP/9.9MB FATFS)*
  there anyway so the IDE's size limit matches. Without two slots there is no
  update over WiFi - and a partition table can only be changed over USB.
- USB CDC On Boot: *Enabled*

Libraries: `NMEA2000` (4.24.1 tested), `ESP32_Display_Panel`, `ESP32_IO_Expander`,
`lvgl` 8.3.x. **Do not install `NMEA2000_esp32`** — `N2kTwai.h` replaces it, for
the reason above.

`lv_conf.h` here enables Montserrat 38 and 48, which the headline readouts need.

Set your timezone in `RtcClock.h` (`RTC_TZ`).

---

## Tests

The LVGL screens and the TWAI transport can only be verified on hardware. The
parts that are easy to get subtly wrong — staleness and the `millis()` rollover,
unit conversion, Mercator round-tripping, CPA geometry, alarm debounce — are
plain C++ and test on a laptop:

```bash
python3 tools/make_test_cell.py test/testcell.n2c     # once, or after format changes
cd test && c++ -std=c++17 -Wall -Wextra -I.. host_test.cpp -o /tmp/host_test && /tmp/host_test
```

189 checks, all passing.

The chart tests are worth singling out: `make_test_cell.py` writes a synthetic
`.n2c` and the test parses it with **`chartParse()` — the same function that
runs on the boat**. That verifies the byte-level contract between the desktop
converter and the device (endianness, field order, record size, point-pool
accounting, the SCAMIN filter, and clean rejection of corrupt or oversized
cells) without needing GDAL, an ENC or a card reader.

---

## On-water bring-up

1. **Menu → Bus Diagnostics.** Link `RUNNING`, frames arriving, devices
   appearing in the list as they claim addresses. The hint line at the bottom
   interprets the common failures — no frames and no errors is wiring; bus
   errors and no frames is noise or the wrong bit rate; frames but nothing
   decoding means the traffic is not NMEA 2000.
2. **Environment.** Depth against a known sounding, and confirm the reference
   line under the number matches how your sender is configured.
3. **Engine.** Verify instance 0 really is the port engine before you trust a
   twin-engine layout.
4. **Navigation.** Fix quality green, position against a known mark.
5. **Chart.** Own ship moves, track accumulates, AIS targets appear with
   sensible CPA.
6. **Alarms.** Set the shallow limit above current depth and confirm the banner
   fires after the debounce, then acknowledge and confirm it re-arms.
