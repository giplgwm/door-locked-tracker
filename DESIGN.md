# Design

This document explains how door-locked-track works and **why** each decision was made.
It is the project's long-term memory.

**Rule:** every commit updates this file. Change the relevant section if a decision
changes, and add an entry to the [decision log](#decision-log) at the bottom. If you're
about to change something and this document doesn't explain why it's the way it is, find
out and write it down first.

---

## 1. Goal

Know remotely whether the front door is locked, without modifying the lock.

The approach is to stick a small magnet on the part of the lock that turns (the thumb-turn or
latch) and put a magnetometer close to it. Turning the lock rotates or moves the magnet, which
changes the magnetic field the sensor sees by much more than any other influence. A
microcontroller reads the sensor and sends the readings to a server on the home PC, which works
out "locked" or "unlocked".

## 2. System overview

```
[magnet on thumb-turn]
        │  magnetic field
        ▼
[GY-271 board: QMC5883P]──I2C──►[ESP32-S3]──Wi-Fi / HTTP POST JSON──►[C# server on home PC]
                                                                     (classifies locked/unlocked)
```

| Part | Responsibility |
|------|----------------|
| Magnet + GY-271 | Physical sensing |
| ESP32-S3 firmware (`firmware/`) | Sample, smooth, decide when to report, send over HTTP |
| C# server (not in repo yet) | Store readings, calibrate, classify locked/unlocked, alert |

### Why the server classifies, not the device

The device sends the measured field vector, not a locked/unlocked verdict.

- **Calibration lives where it's easy to change.** The locked/unlocked reference
  vectors depend on how the magnet and sensor were mounted. Retuning on the PC takes
  seconds. Retuning on the device means reflashing it.
- **Better diagnostics.** With raw vectors the server can spot a part-turned lock, a fallen-off
  magnet (the field returns to Earth's background), or sensor drift. A device that only sends
  "locked/unlocked" hides all of that.
- **Simpler firmware.** The device has no state machine to get wrong.

## 3. Hardware

| Item | Choice |
|------|--------|
| MCU | ESP32-S3 with **4 MB flash** (built with the `esp32-s3-devkitc-1` board definition, flash size overridden, see section 7) |
| Sensor | GY-271 breakout carrying a **QST QMC5883P** (I2C address `0x2C`) |
| Wiring | VCC→3V3, GND→GND, SDA→GPIO 8, SCL→GPIO 9. DRDY is not connected. |

- **GPIO 8/9** are the default I2C pins on the ESP32-S3 DevKitC and are free on most S3
  boards. They're configurable in `firmware/include/config.h`.
- **I2C at 100 kHz, not 400 kHz.** The sensor may sit on a door frame some distance from the
  MCU. Lower speed tolerates longer wires and more capacitance, and 20 Hz polling of 7 bytes
  doesn't need more bandwidth.
- **DRDY not used.** We poll at 20 Hz while the chip produces samples at 50 Hz, so every read
  returns fresh data. Polling saves a wire and an interrupt handler.

### "GY-271" is not one chip

Boards sold as GY-271 have carried three different chips over the years, each with a
different address and register map:

| Chip | Addr | Notes |
|------|------|-------|
| HMC5883L | 0x1E | The original Honeywell part. Discontinued; often counterfeit. |
| QMC5883L | 0x0D | The QST clone that replaced it on most boards |
| QMC5883P | 0x2C | QST's newer part. **This project's board.** |

The driver (`firmware/src/Magnetometer.cpp`) probes all three addresses and configures
whichever chip answers. It checks 0x2C first because that's our chip. We kept support for
the other two because it costs about 60 lines. A replacement GY-271 bought later may well
carry a different chip, and the firmware then keeps working without changes.

## 4. Sensor configuration (QMC5883P)

The QMC5883P settings were checked against two independent drivers, the Rust `qmc5883p`
crate and Adafruit's `Adafruit_QMC5883P` Arduino library. The official QST datasheet wasn't
available when this was written. The two drivers agree on every value used below.

Init sequence:

| Step | Write | Meaning |
|------|-------|---------|
| 1 | read `0x00` | Chip ID, expected `0x80`. A mismatch is logged as a warning, not treated as fatal (clones exist). |
| 2 | `0x0B ← 0x80`, wait 50 ms | Soft reset. Bit 7 clears itself. 50 ms is Adafruit's delay; the Rust crate uses 10 ms. We picked the safer value. |
| 3 | `0x29 ← 0x06` | Axis sign definition, from QST's application example |
| 4 | `0x0B ← 0x08` | Control 2: range **±8 G** (`10`), set/reset on (`00`) |
| 5 | `0x0A ← 0xC5` | Control 1: OSR2=8 (`11`), OSR1=8 (`00`), ODR=50 Hz (`01`), mode=normal (`01`) |

Reading: X/Y/Z are little-endian int16 at `0x01..0x06`. Status is at `0x09` (bit 0 = data
ready, bit 1 = overflow). Sensitivity at ±8 G is 3750 LSB/G, which is 37.5 LSB/µT.

- **±8 G range.** A magnet a few centimetres away easily exceeds the ±2 G range, which
  saturates the reading and destroys the information we need. ±8 G still resolves about
  0.03 µT, far finer than needed. If the magnet ends up mounted very close, the firmware
  reports `overflow: true`. The fix is then to move the magnet or switch to the 12 G or 30 G
  range (not yet configurable, see [open items](#9-open-items)).
- **Highest oversampling (OSR=8) and 50 Hz output.** This gives the lowest noise. The lock
  turns over hundreds of milliseconds, so 50 Hz is plenty.
- **Normal mode rather than continuous.** Normal mode measures at the configured ODR.
  Continuous mode runs as fast as possible (up to 1.5 kHz) and ignores ODR, which would waste
  power for no benefit.
- **Results in microtesla.** SI units, and Earth's field (about 25–65 µT) gives an intuitive
  baseline.

## 5. Firmware behaviour

Code: `firmware/src/main.cpp`. Tunables: `firmware/include/config.h`.

### 5.1 Sampling and smoothing

- Poll the sensor at **20 Hz** (`SAMPLE_INTERVAL_MS = 50`).
- Smooth with an **exponential moving average**, α = 0.3 (`FILTER_ALPHA`). That's a time
  constant of about 150 ms: it removes sensor noise without delaying a lock turn noticeably.
  An EMA needs no buffer and has one tuning knob.
- The first **5 samples** (`WARMUP_SAMPLES`) after start-up or a re-init only warm up the
  filter. Nothing is reported until then, so the first report isn't a half-settled value.
- After **10 consecutive I2C failures** the sensor is treated as lost and re-initialised.
  If it's missing entirely, detection is retried every 5 s. A loose connector then recovers
  on its own, without a reboot.

### 5.2 When to send

Readings are sent on **events plus a heartbeat**. Constant streaming isn't needed: the lock is
idle more than 99% of the time, and changes should still arrive fast.

| `reason` | Trigger | Why |
|----------|---------|-----|
| `boot` | First report after start-up | Tells the server the device restarted. `seq` also resets to 0. |
| `change` | Smoothed field is ≥ 15 µT (`CHANGE_THRESHOLD_UT`) from the last value sent | Reports a lock turn within about 250 ms. 15 µT is well above sensor noise (under 1 µT) and well below a magnet's effect (usually 100+ µT). |
| `settled` | 1 s (`SETTLE_MS`) after the last `change` | While the latch turns, several `change` posts go out mid-movement. The final resting value may differ from the last one by less than the threshold, so this sends it explicitly. |
| `heartbeat` | Nothing sent for 10 s | Lets the server tell "door untouched" apart from "device dead". |

- **Rate limit of 250 ms** (`MIN_SEND_INTERVAL_MS`) between posts, so a turning lock
  doesn't flood the server.
- **Retry every 2 s after a failure, with no queue.** Only the *current* state matters.
  Replaying old readings after an outage adds complexity and could confuse the server. A pending
  change keeps qualifying as `change` until a send succeeds, so it isn't lost, only delayed.
- **The device has no clock**, so it sends `uptimeMs` and a `seq` number instead of a
  timestamp. The server records when each reading arrives. Gaps in `seq` show lost packets,
  and a `seq` that resets shows a reboot. We considered NTP but rejected it as extra moving
  parts for no real gain on a LAN.

### 5.3 Transport: HTTP POST + JSON

- **HTTP rather than MQTT or WebSockets.** The receiver is a C# server, and ASP.NET Core
  minimal APIs accept a JSON POST in one line. MQTT would need a broker running on the PC.
  WebSockets would need connection management on both ends. At one message per 10 s plus
  bursts, a new HTTP request each time is fine.
- **Flat JSON with camelCase names.** These match ASP.NET Core's default `System.Text.Json`
  web naming, so a plain C# `record` binds with no attributes. The flat shape keeps that
  record simple.
- **`snprintf` rather than ArduinoJson.** The payload is fixed and small. Avoiding the library
  keeps the project dependency-free.
- **`null` field values when the sensor is down.** The server sees `sensorOk: false` with
  nullable fields, so it never mistakes zeros for a reading.
- **Plain HTTP, optional `X-Api-Key` header, no TLS.** Traffic stays inside the home LAN.
  TLS on the ESP32 would mean certificate management for a self-hosted server. The API key
  stops casual or accidental posts from other devices on the network. This is a deliberate
  trade-off. Revisit it if the server ever becomes reachable from outside the LAN.
- **A 2 s HTTP timeout, and the POST blocks the loop.** Sampling pauses during a send. That's
  acceptable: on a healthy LAN a POST takes milliseconds, and the filter quickly catches up.

### 5.4 Wi-Fi

- Station mode, with the hostname set to the device ID (`door-xxxxxx`, from the last 3 MAC
  bytes) so it's easy to find in the router's client list.
- **`WiFi.setSleep(false)`.** Modem sleep adds latency to outgoing requests. The device is
  assumed to run from USB or mains power, so power use doesn't matter. Revisit this if it
  ever runs on battery.
- Auto-reconnect is on, with a manual `WiFi.begin()` retry every 10 s as a backstop.

### 5.5 Configuration and secrets

- `include/config.h` is committed: pins, timings, thresholds.
- `include/secrets.h` is **git-ignored** and holds the Wi-Fi SSID and password, the server
  URL and the API key. `include/secrets.example.h` is the committed template. The build
  stops with a clear `#error` if `secrets.h` is missing.

## 6. Server contract (summary)

The full payload, an example and a C# `record` are in
[firmware/README.md](firmware/README.md#payload). The essentials:

- `POST SERVER_URL`, `Content-Type: application/json`, optional `X-Api-Key`.
- Any 2xx response counts as success. Anything else, or no response, is retried.
- Kestrel must listen on `0.0.0.0` (not localhost only), and Windows Firewall must allow the
  port. The PC needs a fixed LAN IP (DHCP reservation). mDNS `.local` names aren't
  supported for the server URL.

### Planned classification approach (server side)

1. Record a reference `(x, y, z)` reading for the locked position and one for unlocked.
2. Classify each reading by the **nearest reference vector**, and report "unknown" if it's far
   from both.
3. Use the full vector, not just `magnitude`. Rotating a magnet can change its direction
   much more than its strength.

## 7. Build and tooling

- **PlatformIO with the Arduino framework.** It's simpler than raw ESP-IDF for a project
  this size, gives reproducible builds from one `platformio.ini`, and works in VS Code and
  from the command line.
- First verified build: PlatformIO Core 6.2.0, `espressif32` platform 9.0.0, Arduino-ESP32
  core 4.0.0, ESP32-S3 target. It builds with no warnings. RAM use is 15%. Flash use is
  76% of the 1.25 MB app partition.
- **Flash size is overridden to 4 MB.** The `esp32-s3-devkitc-1` board definition
  assumes the 8 MB N8 module and its 8 MB partition table. Our board has 4 MB, so
  `platformio.ini` sets `board_upload.flash_size = 4MB` and
  `board_build.partitions = default.csv`. Without the override, the 8 MB size written into
  the image header makes the chip boot-loop before `setup()` runs. `default.csv` is
  Arduino-ESP32's standard 4 MB table: two 1.25 MB OTA app slots, SPIFFS and a coredump
  partition. We kept OTA slots instead of using a bigger single-app table (`huge_app.csv`),
  so OTA updates stay possible. The firmware fits with about 300 KB to spare. If it
  outgrows 1.25 MB, switch tables and record the trade-off here.
- PlatformIO is installed in its own virtual environment at `~/.platformio/penv` (where the
  official installer puts it), not in the global Python packages.
- **`ARDUINO_USB_CDC_ON_BOOT=1`** sends `Serial` to the S3's native USB port, which is
  the only USB port on most small S3 boards. Boards with a separate UART port need this set
  to `0` to see serial output on that port.
- The code avoids APIs that changed between Arduino-ESP32 2.x and 3.x/4.x, such as
  `WiFi.onEvent` signatures and ambiguous `Wire.requestFrom` overloads, so it builds on either.
- **The git repository uses SHA-256 object IDs**, because the GitHub repository
  (`giplgwm/door-locked-tracker`) was created that way and Git can't push between hash
  formats. Clones need a Git version with SHA-256 support, and some third-party tools don't
  have it yet.
- **Context7** is the required source for checking library and framework APIs before writing
  code against them (rule in `CLAUDE.md`). It runs as an MCP server configured per user, so
  its API key stays out of the repo.

## 8. Verification status

| What | Status |
|------|--------|
| Firmware compiles | ✅ 2026-12-19, no warnings |
| Runs on real hardware | ⚠️ First flash boot-looped (8 MB image on a 4 MB chip). Fixed by the 4 MB override; awaiting a re-test. |
| QMC5883P register values | Checked against 2 community drivers. Not yet checked against the QST datasheet or real hardware. |
| C# server | ❌ not written |

## 9. Open items

- Test on hardware. Confirm that `[mag] found QMC5883P at 0x2C` appears and the readings look
  sane.
- Make the QMC5883P range configurable (2/8/12/30 G) in case the mounted magnet overflows ±8 G.
- Write the C# server: ingest endpoint, storage, calibration UI or flow, classification,
  alerts, and "device offline" detection from missing heartbeats.
- Consider OTA firmware updates once the device is mounted somewhere hard to reach.
- If it ever runs on battery: deep sleep with wake-on-interrupt (DRDY or a threshold) and
  modem sleep. That changes the reporting design substantially.

---

## Decision log

Newest first. Each commit adds an entry: the date, what changed, and why.

### 2026-12-19: Build for 4 MB flash (fixes boot loop)

- First flash to the real board boot-looped before `setup()`:
  `Detected size(4096k) smaller than the size in the binary image header(8192k)`. The board
  has 4 MB of flash, but the `esp32-s3-devkitc-1` definition assumes 8 MB.
- Added `board_upload.flash_size = 4MB` and `board_build.partitions = default.csv` to
  `platformio.ini`. I checked that the generated bootloader and app headers now say 4 MB.
  Kept a two-OTA-slot table so OTA updates stay possible (section 7).

### 2026-12-19: Fixed typos in CLAUDE.md

- Closed the bold on the first rule and corrected `DESIGN/md` to `DESIGN.md`. The rules
  themselves are unchanged.

### 2026-12-19: SHA-256 repository, updated project rules, first push

- Converted the local repository from SHA-1 to SHA-256 to match the GitHub repository, then
  pushed it there. The initial commit's content, author and date are unchanged, but its ID
  changed from `32b6745` (SHA-1) to `5d71935` (section 7).
- Added two rules to `CLAUDE.md`: never *read* `secrets.h` (not just never commit it), so
  Wi-Fi credentials don't end up in an AI session's transcript; and always verify external
  library APIs with Context7 before generating code, because model training data can be out
  of date.

### 2026-12-19: Initial firmware and repository

- Created the ESP32-S3 firmware (PlatformIO, Arduino) that reads the GY-271 and POSTs JSON
  to a LAN C# server. See sections 3–7 for the reasoning behind each part.
- The board's chip is confirmed as a **QMC5883P**. The driver probes 0x2C first, and the
  QMC5883P soft-reset wait went from 10 ms to 50 ms after comparison with Adafruit's driver.
  HMC5883L and QMC5883L support stays in, because GY-271 boards vary.
- The server does the locked/unlocked classification, not the device (section 2).
- Reporting is event-driven plus a heartbeat, with no offline queue (section 5.2).
- Added the rule that every commit updates DESIGN.md, so this file stays the record of why
  things are the way they are.
