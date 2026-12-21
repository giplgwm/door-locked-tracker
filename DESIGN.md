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
microcontroller reads the sensor, works out "locked" or "unlocked", and publishes it to a
cloud database. A phone app (iOS + Android) shows the state from anywhere and runs the
calibration.

## 2. System overview

```
[magnet on thumb-turn]
        │  magnetic field
        ▼
[GY-271 board: QMC5883P]──I2C──►[ESP32-S3]──Wi-Fi / HTTPS──►[Firebase Realtime Database]◄──►[Flutter app]
                                 classifies,                  state, lastSeen, live,         status +
                                 stores calibration in NVS    config (calibration)           calibration
```

| Part | Responsibility |
|------|----------------|
| Magnet + GY-271 | Physical sensing |
| ESP32-S3 firmware (`firmware/`) | Sample, smooth, classify locked/unlocked, write state changes, stream config |
| Firebase Realtime Database (`firebase/`) | Relay between device and phone, auth, access rules |
| Flutter app (`app/`) | Show the state, run the calibration flow |

### Why the device classifies

The device sends a debounced `locked`/`unlocked`/`unknown` verdict, not raw vectors. This
reverses the original design, where a C# server on the PC classified (see the 2026-12-20
decision-log entry).

- **Only transitions need sending.** The app needs a state, not a stream. A device that
  classifies sends one write per lock turn, plus a heartbeat every 5 minutes.
- **No server to run.** Classification needs only the two reference vectors, which fit in
  NVS. Without the PC in the loop, the system works when the PC is off.
- **Calibration is still easy to change, without reflashing.** The app writes the reference
  vectors to the database, and the device picks them up through its config stream. That was
  the main reason for classifying on the server.
- **Diagnostics are reduced but not lost.** `unknown` covers readings that match neither
  position (section 5.2; with the current mounting a fallen-off magnet reads `unlocked`). During calibration the app sees the live vector.
  Long-term drift tracking is lost: the device keeps no history.

### Why Firebase Realtime Database as the relay

The app must work away from home, and a phone can't receive incoming HTTP, so something has to
sit between the two. Options considered: a C# server reached over a VPN (needs the PC on and
the VPN on the phone), a self-hosted server exposed to the internet (hosting, TLS, security),
and a managed backend. Firebase RTDB:

- **Live in both directions with nothing to host.** The app gets a live `onValue` listener.
  The device gets an SSE stream for its config. The free Spark plan covers this use by
  orders of magnitude.
- **Auth and access rules built in** (email/password for the device, plus Google for
  people; `firebase/database.rules.json`).
- **First-party Flutter plugins** (FlutterFire), and a maintained Arduino client
  (FirebaseClient).
- **No push notifications** were wanted, so no Cloud Functions, FCM or APNs, and no paid
  Blaze plan. Adding push later would need all three.

### Why Flutter for the app

The goal was native iOS and Android from one simple codebase. Flutter compiles to native apps
on both, from one Dart codebase, and the Firebase plugins are first-party.

- **The platform folders (`android/`, `ios/`) are committed.** The first plan was to commit
  only `lib/` and `pubspec.yaml`, and regenerate the rest with `flutter create`. But the
  folders now carry real setup: the Google Services Gradle plugin that `flutterfire` adds,
  and the iOS URL scheme for Google sign-in. Regenerating would silently drop them.
- **The Firebase config files are git-ignored** (`firebase_options.dart`,
  `google-services.json`, `GoogleService-Info.plist`). `flutterfire configure` regenerates
  them per machine (see `app/README.md`).
- **App ID:** `com.giplgwm.door_lock` (Android), `com.giplgwm.doorLock` (iOS). The Firebase
  app registrations and the SHA fingerprints are tied to these, so don't change them casually.

## 3. Hardware

| Item | Choice |
|------|--------|
| MCU | ESP32-S3 with **4 MB flash** (built with the `esp32-s3-devkitc-1` board definition, flash size overridden, see section 7) |
| Sensor | GY-271 breakout carrying a **QST QMC5883P** (I2C address `0x2C`) |
| Wiring | VCC→3V3, GND→GND, SDA→GPIO 8, SCL→GPIO 9. DRDY is not connected. |
| Status LED | GPIO 7 → 220 Ω–1 kΩ resistor → LED → GND (active high). Optional; section 5.8. |

- **GPIO 8/9** are the default I2C pins on the ESP32-S3 DevKitC and are free on most S3
  boards. They're configurable in `firmware/include/config.h`.
- **I2C at 100 kHz, not 400 kHz.** The sensor may sit on a door frame some distance from the
  MCU. Lower speed tolerates longer wires and more capacitance, and 20 Hz polling of 7 bytes
  doesn't need more bandwidth.
- **DRDY not used.** We poll at 20 Hz while the chip produces samples at 50 Hz, so every read
  returns fresh data. Polling saves a wire and an interrupt handler.
- **GPIO 7 for the LED** (the user's suggestion). It's a plain GPIO on the S3: not a strapping
  pin (those are 0, 3, 45, 46), and not used by flash, PSRAM (26–37) or USB (19/20). The
  board's exact model isn't known, so we don't rely on an onboard RGB LED (GPIO 48 or 38 on
  DevKitC variants), which would need a WS2812 driver anyway.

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
  0.03 µT, far finer than needed. If the magnet ends up mounted very close, the chip sets
  its overflow flag. Since 2.5 that's handled: overflowed samples skip the filter and count
  as locked when the unlocked reading was in range (section 5.2). Overflow at the unlocked
  position still needs the magnet moved, or the 12 G or 30 G range (not yet configurable,
  see [open items](#9-open-items)).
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
- **Overflowed samples are kept out of the filter** and out of the warm-up count. Their
  values are whatever the chip outputs past its range (clipped, wrapped or garbage: unknown
  without the QST datasheet), so averaging them in would leave distorted values in the
  filter for several samples after the field came back into range. While overflowing,
  `filtered` holds the last in-range value, and the filter resumes from it.
- After **10 consecutive I2C failures** the sensor is treated as lost and re-initialised.
  If it's missing entirely, detection is retried every 5 s. A loose connector then recovers
  on its own, without a reboot.

### 5.2 Classification

Code: `firmware/src/Classifier.cpp`. The user's request was a "locked threshold". It's
implemented as a threshold on a 1-D position derived from the full 3-D vector, because
turning a magnet can change its direction more than its strength.

- **Projection onto the unlocked→locked line.** With references U and L,
  `t = (v−U)·(L−U) / |L−U|²`, so `t = 0` at unlocked and `t = 1` at locked. This is the
  natural continuous version of "nearest reference vector", and it gives one number to put
  thresholds on.
- **The mounting:** the magnet sits on the end of the lever that turns when the door is
  locked. Locking swings it from about 5–6″ from the sensor to about 1–2″. The field of a
  small magnet falls off with roughly the cube of the distance, so the locked reading is
  tens of times stronger than the unlocked one.
- **Hysteresis: locked above 0.30, unlocked below 0.15** by default (`LOCK_T_HIGH`/
  `LOCK_T_LOW`). In between, the current state is kept. From `unknown` or a fresh
  calibration, the middle band stays `unknown`, so a reading near a cutoff can't flap.
  - *Why so far below 1:* `t` is linear in field, but the field is cubic in distance.
    With unlocked at 5.5″ and locked at 1.5″, the old 0.65/0.35 put "locked" at ≲1.73″
    and "unlocked" at ≳2.1″: a lever stopping just 0.25″ short of the calibrated spot
    gave `t` ≈ 0.57 and never turned locked. 0.30/0.15 are about 2.2″ and 2.7″, which
    tolerates play in where the lever stops and is still far from 5–6″.
- **The thresholds are set from the app** (`config/thresholds` =
  `{lockAbove, unlockBelow}`, section 5.4) and stored in NVS like the calibration. The
  `config.h` values are only the defaults, used when the database has none or an invalid
  pair (anything but `0 < unlockBelow < lockAbove < 1`). *Why:* the right cutoffs depend on
  the mounting and only show up on the real lock; tuning them shouldn't need a reflash.
  The app shows the live `t` against the saved calibration, so the user can lock and unlock
  a few times and see the margin. The app's slider keeps the two at least 0.05 apart; the
  device only requires the order. Changing them doesn't reset the state: the next sample is
  classified with the new values, through the debounce.
- **Debounce of 500 ms** (`DEBOUNCE_MS`). A new state must hold that long before it's
  reported. A latch turn takes a few hundred ms, so a change still arrives within about
  1 s. Leaving `sensor_error` or `uncalibrated` isn't debounced, because there's no valid
  state to protect.
- **No upper limit on `t`.** Past the locked reference (`t > 1`) is locked: in this
  mounting, closer always means more locked. The old `t > 1.5` → `unknown` rule made
  locking read `unknown` if the lever stopped about 0.2″ closer than at calibration
  (`t` ≈ 1.55 at 1.3″).
- **`unknown` when the reading matches neither position:** `t < −0.5` (`T_MIN`), or
  off-line distance over `0.5·|L−U|·max(1, t)` (`OFF_AXIS_MAX_FRACTION`). The off-line
  tolerance grows with `t` past 1 because the lever swings the magnet along an arc: past
  the calibrated point the field's direction keeps changing, and the off-line part grows
  with the field's strength. A fixed limit would bring back the `unknown`-when-closer
  problem.
- **Overflow counts as locked if the unlocked reading was in range** (firmware 2.5). An
  overflowed sample skips `t` entirely and goes to the debounce as `locked`.
  - *Why it holds:* overflow needs over 8 G on an axis, and in this mounting only the
    magnet near its closest point makes that. If the unlocked position doesn't overflow,
    overflow can't be unlocked, and it's beyond the locked cutoff (whether or not the locked
    position itself overflows). It also means we never depend on the chip's out-of-range
    values.
  - *How the device knows:* the app records whether any `live` reading during the unlocked
    capture had `overflow: true` and saves `unlockedOverflow` with the calibration. The
    device enables the rule only if it's explicitly `false`. If it's `true` or missing
    (calibrations from before 2.5, or an app that captured from older firmware without the
    flag), overflow reads `unknown` instead: the reading can't be trusted, so we don't guess.
  - *No warm-up:* the overflow verdict doesn't use the filter, so a device that boots with
    the lock already locked and overflowing reports straight away.
  - *Accepted risk:* a strong stray magnet held to the sensor (a phone with MagSafe, a
    tool, deliberate tampering) also reads `locked`, and a false "locked" is the worse error
    for a lock monitor. Without the rule such a reading would usually read `unknown`. A
    guard (count overflow as locked only if the last in-range reading was heading towards
    locked) was suggested and not chosen. Revisit it if a stray magnet turns out to be a
    real risk.
- **A fallen-off magnet reads `unlocked`, not `unknown`, in this mounting.** At 5–6″ the
  magnet adds little to Earth's background, so losing it moves the reading only slightly
  below `t = 0`. That fails towards "unlocked", the state that prompts someone to check
  the door. A half-turned lock still reads as the previous state or `unknown`.
- **`sensor_error`** is reported immediately when the magnetometer is lost (section 5.1).
  During filter warm-up the previous state is kept.
- **References closer than 5 µT are rejected** (`MIN_CAL_SEPARATION_UT`), mainly to avoid
  dividing by almost zero. The app warns below 30 µT.

### 5.3 When to send

The device writes **only on a state change, plus a heartbeat**.

| Write | Trigger | Why |
|-------|---------|-----|
| `state` + `lastSeen` | Boot (after warm-up) and every debounced state change | The app needs the state, nothing else. One write per lock turn. |
| `lastSeen` | 5 min with no other write (`HEARTBEAT_INTERVAL_MS`) | Lets the app tell "door untouched" apart from "device dead". The app shows offline after 15 min (3 missed heartbeats). It was 10 s on the LAN design; a cloud write every 10 s would be wasteful, and nobody needs second-level liveness for a door. |
| `live` | ~4 Hz, only during a calibration session | The app averages these to capture reference vectors, and uses `overflow` to set `unlockedOverflow`. The flag is sticky between writes (true if any sample since the last write overflowed), so a brief overflow between the 4 Hz writes isn't missed. |

- **Latest value wins, retried with back-off, no queue.** Only the *current* state matters.
  If the state changes again while a write is failing, the newer state is sent instead.
  Retries back off exponentially (section 5.5, "Back-off").
- **One request at a time** on the normal connection, in priority order: state, config
  fetch, live, heartbeat. Results are easy to attribute, and a slow network can't pile up
  requests.
- **`since` and `lastSeen` are server timestamps** (`{".sv":"timestamp"}`), so the device
  still needs no clock. NTP isn't needed for TLS either: this SDK build doesn't check
  certificate dates (`CONFIG_MBEDTLS_HAVE_TIME_DATE` is off).

### 5.4 Calibration flow

The app does the capture. The device only stores and applies the result.

1. The app's calibrate screen writes a new `config/liveNonce` when it opens, when the
   device's `state/lock` changes while it's open (the user is turning the lock), and when the
   user taps refresh (at most 3 manual refreshes per rolling minute). Nothing bumps it on a
   timer. When the device sees the nonce change, it sends `live` readings for 45 s
   (`LIVE_SESSION_MS`), then stops; the screen then says "No live readings — tap refresh"
   instead of showing old values, and Capture is disabled. The first nonce seen after boot
   is only remembered, so a reboot doesn't reopen an old session.
   - **Hard cap, enforced by the device.** Each nonce change extends the session by 45 s,
     but never past **5 min after it opened** (`LIVE_SESSION_MAX_MS`). A session that hits
     the cap is cut off, and for the next **15 min** (`LIVE_COOLDOWN_MS`) nonce changes are
     remembered but open nothing. After the cooldown, the next change opens a session as
     usual (the change that arrived during the cooldown doesn't, so the user refreshes
     once more). A session that ends on its own (45 s without a bump) starts no cooldown.
   - *Why a cooldown and not just a cap:* without one, a trigger that keeps bumping would
     reopen a session straight after each cut-off: 5 min on, 0 off. With it, any trigger,
     however fast, gets at most 5 min on per 20 min (25 %; cost in section 5.9).
   - *Why 5 and 15 min:* a calibration takes about a minute (turn, capture 2 s, turn,
     capture 2 s). Five minutes of continuous streaming means something keeps bumping, or
     the user has wandered off. A 10 min cooldown would allow 33 % duty; 15 min holds a
     runaway to 25 %, and a person who is cut off waits a quarter of an hour, once.
   - *Why not a rolling budget* (e.g. 15 min of live time per hour): it bounds the cost the
     same, but needs a usage history and is harder to explain on the app's screen. Cap plus
     cooldown is two timestamps and one sentence.
   - The app can't tell a cut-off from a session that ended (readings just stop), and a
     refresh during the cooldown silently does nothing. Rather than add a database field,
     the "No live readings" text says the device stops after 5 minutes in a row and to try
     again in 15 minutes if refresh does nothing. Serial logs each open, extension, cut-off,
     ignored nonce and the end of the cooldown.
2. The user turns the lock to each position and taps Capture. The app averages 2 s of live
   readings (about 8 samples of the already-smoothed value). Capture is only enabled while
   readings are fresh (one within the last 3 s), and it averages only readings that arrive
   during the 2 s window; with fewer than 3 it fails and asks for a refresh.
3. The app writes `config/calibration` = `{unlocked, locked, unlockedOverflow,
   lockedOverflow}`. The device's stream fires, the device fetches `config`, stores the
   vectors and the overflow rule in NVS (`Preferences`, namespace `door`) and re-classifies.
   - Each overflow flag is `true` if any reading in that capture window overflowed, `false`
     if every reading carried the flag and none overflowed, and left out if a reading had no
     flag (firmware before 2.5). Only `unlockedOverflow` affects the device (section 5.2).
   - If the unlocked capture overflowed, the app shows a warning to move the magnet or sensor
     apart, but still allows saving: the calibration then works without the overflow rule.
   - A locked capture that overflowed is fine. Its vector is the last in-range smoothed value,
     which is what `live` carries while overflowing.
   - The NVS record grew a flag in 2.5. A 2.4-format record still loads, with the rule off,
     until the first config fetch rewrites it.
4. Optionally, the user adjusts the detection thresholds on the same screen. The app writes
   `config/thresholds` = `{lockAbove, unlockBelow}` ("Use defaults" removes it), and the
   device applies and stores them the same way (section 5.2). The thresholds are a separate
   node from the calibration, so recalibrating keeps them, and they can be tuned without
   recapturing.

- **Declarative config rather than commands.** An earlier draft had the app send
  `captureLocked`/`captureUnlocked` commands for the device to execute. A command that sits
  in the database while the device is offline would run later, at the wrong moment, and
  rejecting stale commands needs a clock. Desired state ("these are the references") is
  safe to apply whenever it arrives, including on every reconnect.
- **The database is the source of truth.** If `config/calibration` is absent, the device
  clears NVS and reports `uncalibrated` (that's how the app's "clear calibration" works).
  NVS only covers the time between boot and the first successful config fetch.
- **The device re-fetches the whole `config` node on every stream event** instead of merging
  partial `put`/`patch` events. Changes are rare, and a fresh fetch can't go out of sync.

### 5.5 Transport: Firebase RTDB over HTTPS

- **FirebaseClient library** (`mobizt/FirebaseClient`, resolved 2.2.15), not hand-rolled REST.
  Sign-in, token refresh (ID tokens last 1 h; refreshed every 50 min,
  `FIREBASE_TOKEN_TTL_S`), SSE stream parsing and reconnects are all handled. Hand-rolling
  them was the fallback if the library didn't work on Arduino-ESP32 core 4.0. It does: it
  takes any Arduino `Client`, and we pass the core's `WiFiClientSecure`. This is the
  project's first external dependency.
- **Two TLS connections.** One holds the `config` SSE stream open, the other carries sign-in,
  reads and writes. The library requires a dedicated client per stream.
- **Certificates are verified** against the CA bundle built into the core
  (`useBuiltinCACertBundle()`). Library examples use `setInsecure()`, which would let anyone
  on the path read the device's Firebase password.
- **`snprintf` JSON, wrapped in the library's `object_t`.** The payloads are fixed and tiny.
  For reading `config`, a 50-line scanner in `main.cpp` is enough: only our app writes it,
  and its shape is fixed.
- **Requests are asynchronous**, but the TLS handshake on (re)connect blocks the loop for up to
  about 1 s. Sampling pauses during that time. The debounce timer runs on `millis()`, so it isn't
  thrown off by the pause.
- **Back-off on every kind of failure.** Sign-in, the config stream and our own requests
  each have an exponential back-off: 2 s after the first failure, doubling per consecutive
  failure, capped at 5 min (`BACKOFF_MIN_MS`/`BACKOFF_MAX_MS`). A success resets it, and so
  does a Wi-Fi reconnect (failures cut off by a drop say nothing about Firebase).
  - *Why it's needed:* the library re-sends a rejected stream request on its very next loop.
    With an empty `/allowedUsers` that was ~5 requests a second, forever, and every byte
    counts against the free plan (section 5.9). Sign-in failures are retried every 5 s by
    the library, and our writes used a fixed 2 s retry.
  - *Three back-offs, not one:* the three fail for different reasons (password, rules,
    network) and recover at different times. A rejected stream shouldn't hold up state writes
    that the rules allow.
  - *Stream:* on an error, `cancel` or `auth_revoked`, we cancel the request
    (`streamClient.stopAsync("stream")`) and re-subscribe after the back-off. The stream is
    first opened once sign-in has finished, not before.
  - *Sign-in:* during the back-off we skip `app.loop()` and `app.ready()`, because both drive
    the library's sign-in state machine and it would retry on its own 5 s schedule. Nothing
    else can work without a token anyway. The library's 5 s minimum still applies on top.
  - *Requests:* one shared back-off for state, config, heartbeat and live. The failed item
    stays due and goes out once the back-off expires.
  - *No jitter:* there's one device, so there's no crowd of clients to spread out.
  - Verified on hardware (2026-12-20) by pointing the stream at a path the rules deny:
    re-subscribes after 2, 4, 8, … 128 s, LED stays on error. The sign-in back-off is not
    yet tested on hardware: that needs a wrong password, and repeated failed sign-ins can
    get the account temporarily locked.
- **A timeout counts as an error** (since 2.7). A request with no result after 15 s
  (`OP_TIMEOUT_MS`) is given up and backs off like any failure. Before 2.7 it didn't touch the
  LED's error flag, so a stuck connection could show "online" while nothing was sent.
- **Restart when Firebase is stuck** (since 2.7). With Wi-Fi up but no successful result of
  any kind (write, read or stream event) for 20 min (`CLOUD_RESTART_AFTER_MS`), the device
  reboots (`cloud::stalled()`, acted on in `main.cpp`).
  - *Why:* the back-offs handle failures the server reports. They can't fix a state we can't
    see from outside the library, such as a wedged TLS connection or a stuck sign-in. A reboot
    brings back a clean Wi-Fi, TLS and token, and that's what fixed the 2026-12-20 outage.
  - *Why 20 min:* healthy operation succeeds at least every 5 min (the heartbeat). 20 min is
    3 missed heartbeats plus the 5 min back-off cap, so a brief Firebase outage, or a few
    failures in a row, never triggers it.
  - *Not a loop risk:* with a wrong password or rules that reject the device, it signs in
    3 times an hour, well below anything that locks the account, and a few KB each time
    (section 5.9).
  - The timer restarts when Wi-Fi comes up, so an outage counts only towards the Wi-Fi limit
    (section 5.6).
- **A rejected request first looks like a success.** The library hands over the response body
  as data *before* it reports the HTTP status, so a 401 arrives first as an "available"
  result whose payload is the bare text `Permission denied`, then as an error. Until 2.2 that
  counted as a success (a rejected state write logged `state -> …`), and it reset the
  back-off. A real RTDB reply is always JSON, so a payload that isn't, or that is RTDB's raw
  `{"error": …}` object, is ignored, and the error result that follows does the handling.
  The library doesn't expose the HTTP status on the result, so the payload is all we can check.
  **Except stream events:** their payload is the raw SSE text (`event: put\ndata: {…}`),
  which isn't JSON either. 2.2 dropped every one of them, and since only stream events
  trigger a config fetch, the device never fetched `config` at all: new calibrations and
  `liveNonce` bumps were ignored, and it kept classifying with the calibration in NVS.
  Found on 2026-12-20 while testing the session cap. Since 2.3 a stream payload
  that starts with `event:` is accepted; a rejected stream request is a plain HTTP error
  reply, not SSE, so it is still filtered.
- **Superseded:** the earlier plain HTTP POST + JSON to a LAN C# server, with an optional
  `X-Api-Key` and no TLS (see the decision log). TLS is now unavoidable, because traffic
  crosses the internet.

### 5.6 Wi-Fi

- Station mode, with the hostname set to the device ID (`door-xxxxxx`, from the last 3 MAC
  bytes) so it's easy to find in the router's client list.
- **`WiFi.setSleep(false)`.** Modem sleep adds latency to outgoing requests. The device is
  assumed to run from USB or mains power, so power use doesn't matter. Revisit this if it
  ever runs on battery.
- **The core reconnects; we only back it up** (since 2.7). Auto-reconnect is on
  (`setAutoReconnect(true)`). While disconnected, the loop calls `WiFi.reconnect()` every
  60 s (`WIFI_KICK_MS`). That covers the reasons the core won't retry (e.g. the AP rejecting
  the password).
  - *Why not the old backstop:* until 2.6 the loop called `WiFi.disconnect()` +
    `WiFi.begin()` every 10 s while disconnected. In Arduino-ESP32 4.0 (`STA.cpp`),
    `disconnect()` raises a `WIFI_REASON_ASSOC_LEAVE` event, and the core treats that as
    deliberate: it stops its own reconnect. So every 10 s we cancelled the attempt in progress
    and started over, and an attempt that needs more than 10 s (scan, auth retries and DHCP on
    a weak signal by the door) could never finish. On 2026-12-20 the device stayed off Wi-Fi
    for over 20 min until a power blip rebooted it.
  - *Why `reconnect()` is safe:* when not associated it is just `esp_wifi_connect()` with
    the stored config, without a disconnect first, so it doesn't cancel a running attempt.
    When associated without an IP (`WL_IDLE_STATUS`) it does disconnect first, but only once
    a minute, which leaves DHCP plenty of time.
- **Restart after 10 min without Wi-Fi** (`WIFI_RESTART_AFTER_MS`, since 2.7). A reboot is
  the last resort: it starts the Wi-Fi driver, TLS and sign-in from scratch. If the router is
  off for hours, the device reboots every 10 min, which costs nothing. The limit is longer
  than the OTA rollback timer (5 min, section 5.10), so a new image that can't reach Wi-Fi
  still rolls back as designed.
- **Disconnect reasons are logged** on serial (`WiFi.onEvent` for
  `ARDUINO_EVENT_WIFI_STA_DISCONNECTED`, with the core's `disconnectReasonName()`): the reason
  when the link drops, then once a minute the count of failed attempts with the latest
  reason, and the outage length on reconnect. The handler runs on the Wi-Fi event task, so it
  only stores the reason; the loop prints it. Nothing is written to the database yet
  (section 9).
- **Not heat or power, as far as we can tell.** Brownout detection
  (`CONFIG_ESP_BROWNOUT_DET`, level 7) and the task watchdog (5 s, panic) are on in the
  prebuilt SDK, so a sagging supply or a crash would reset the chip, and a reset reconnects
  within seconds. The 2026-12-20 device stayed up and offline. The 5 V 3 A supply only gives
  headroom: the S3 draws about 0.1–0.4 A. Its DC jack was loose enough to cut out when
  touched, so it should be secured anyway (section 9).

### 5.8 Status LED

Code: `firmware/src/StatusLed.cpp`; the state comes from `cloud::link()` and `main.cpp`'s
`updateLed()`. One single-colour LED, so the states are blink patterns:

| Pattern | Meaning |
|---------|---------|
| 60 ms blip every 2 s, plus a 60 ms flash per successful Firebase result | Online |
| Slow blink, 1 Hz | Powered, not connected: no Wi-Fi, or Wi-Fi up and Firebase still connecting |
| Fast blink, 5 Hz | Error: the latest Firebase result was an error (rejected, sign-in failed, stream cancelled, request timed out), Firebase not ready 30 s after Wi-Fi came up (`CLOUD_CONNECT_GRACE_MS`), or the magnetometer is missing |
| Steady on | Receiving a firmware update over Wi-Fi (section 5.10) |

- **Priority: updating > error > not connected > online.** The OTA start handler sets
  "updating" directly, because the loop is blocked during the transfer. So `updateLed()`
  re-applies its pattern every loop (a single-byte write), and a failed update can't leave
  the LED stuck on. A missing sensor is an error even with no
  Wi-Fi, because it's the thing that needs a person.
- **"Error" means the latest result failed, not "any recent error".** One success clears it, so
  a single dropped request doesn't hold the LED in error, while a persistent rejection (like
  the empty `/allowedUsers` hit on 2026-12-20, which fails ~5 times a second) keeps it there.
  A Wi-Fi reconnect also clears it: requests cut off by the drop say nothing about Firebase.
- **A blip, not solid on, for online.** The device sits by the front door; a steady light is
  a nuisance at night and tells you less than a pulse (a frozen solid LED looks the same as a
  working one).
- **The "pinging" flash** comes from any successful Firebase result: state writes, the
  5-minute heartbeat, config fetches and stream events. In steady state that's rare, which
  is why the 2 s blip is there too.
- **Driven by a Ticker (esp_timer task), not the main loop.** The loop blocks for up to ~1 s
  during TLS handshakes (section 5.5); blinking from `loop()` would freeze then. The main
  loop only sets the pattern (single-byte `volatile` writes). The catch: if the loop hangs,
  the LED keeps showing its last pattern, so "online" doesn't prove the loop is running.
  A watchdog for that is an open item (section 9). Until then, the 5 min heartbeat flash is
  the sign of life.
- **`uncalibrated` is not an error** for the LED: it's a normal step of setup, and the app
  shows it.

### 5.9 Free-plan budget (Firebase Spark)

The project must stay on the free Spark plan. On Spark, going over a limit doesn't cost
money: **the database is switched off for the rest of the month.** Realtime Database limits:
100 simultaneous connections, 1 GB stored, **10 GB downloaded per month**. Billed downloads
include HTTP headers and TLS overhead, about 3.5 KB per new TLS connection, not just the
payload. Figures checked 2026-12-20 against firebase.google.com/pricing and the RTDB billing
docs.

Estimate for normal use (worst case: every 5-minute heartbeat needs a new TLS connection):

| Traffic | Volume | Per month |
|---------|--------|-----------|
| Device heartbeat: 288/day × (~0.5 KB reply + ~4 KB handshake) | ~1.4 MB/day | ~40 MB |
| Stream keep-alive events (server sends one every 30 s, ~60 B with TLS framing) | ~0.2 MB/day | ~6 MB |
| Stream reconnect at each token refresh (every 50 min) | ~0.15 MB/day | ~5 MB |
| State changes (~10/day) | ~0.05 MB/day | ~2 MB |
| App: ~20 opens/day × ~10 KB (connection + `state` + `lastSeen`) | ~0.2 MB/day | ~6 MB |
| Calibration: device `live` replies ~2 KB/s, app ~0.4 KB/s; 5 min ≈ 0.7 MB | rare | ~1 MB |
| **Total** | | **~60 MB, under 1% of 10 GB** |

- **Connections:** the device holds 1 (stream) plus a short-lived REST connection; each open
  app holds 1. A handful, out of 100.
- **Storage:** under 2 KB, out of 1 GB.
- **Auth:** email/password and Google sign-in are free; Spark's daily-active-user cap (3,000)
  is far above 1 device + a few people. Token refreshes go to Google's token service, not
  the database, so they don't count toward the 10 GB.
- **The app listens to `state` and `lastSeen` only**, not the whole device node, so `live`
  traffic and config never reach the status screen.

The real risks are runaway loops, not normal use:

| Failure | Cost without a guard | Guard |
|---------|---------------------|-------|
| Rules reject the device (e.g. empty `/allowedUsers`) | ~5 req/s × ~0.5 KB ≈ 6.5 GB/month, close to the limit by itself | Back-off (section 5.5): at the 5 min cap, ~1–2 MB/day |
| Wrong device password | Sign-in every 5 s. Not database traffic, but it hammers Auth and can lock the account | Back-off |
| Calibrate screen left open on a phone | If the app kept bumping `liveNonce`, the device would send `live` at 4 Hz: ~2 KB/s ≈ 5 GB/month | The app bumps only on open, on a lock-state change and on manual refresh (≤ 3/min), so an idle open screen streams for 45 s and stops (section 5.4) |
| Anything that keeps bumping `liveNonce` (a flapping lock with the screen open, a buggy or old app build) | As above: ~5 GB/month from the device, ~6 GB with an app listening, ~60 % of the allowance | Device cap (section 5.4): at most 5 min on per 20 min, 25 % duty. Worst case ~1.3 GB/month from the device, ~1.6 GB with an app listening; with normal use, **~1.7 GB, about 17 % of 10 GB** |
| Self-restarts (2.7: no Firebase success for 20 min, section 5.5; no Wi-Fi for 10 min, section 5.6) | Each boot means a sign-in, a stream, a config fetch and a state write: ~20 KB with handshakes | Fixed 20 min limit, so a device Firebase keeps rejecting restarts at most 3 times an hour: ~1.5 MB/day, ~45 MB/month. A Wi-Fi restart generates no database traffic until Wi-Fi is back. |

Check actual use in the console under Realtime Database → Usage. The profiler doesn't count
network overhead.

### 5.10 Firmware updates over Wi-Fi (OTA)

Code: `firmware/src/Ota.cpp`; upload: `pio run -e ota -t upload` (`platformio.ini`,
`scripts/ota_upload.py`). Added in 2.6, when the device was about to be mounted by the door.

- **LAN push with ArduinoOTA, not a remote pull.** The PC uploads to the device on the home
  network (espota, UDP invitation then TCP on port 3232); the device is found by mDNS as
  `<deviceId>.local`.
  - *Why not pull from a URL* (the device downloading an image named in `config`): the
    binary has the Wi-Fi password and the device's Firebase password compiled in
    (section 5.7), so it must never sit anywhere public, such as a public GitHub release.
    Cloud Storage for Firebase now needs the paid Blaze plan. Private hosting would need a
    token on the device. The PC that builds the firmware is on the same Wi-Fi anyway.
  - *Cost:* updates need a PC at home. Fine for a door sensor.
- **Password protected** (`OTA_PASSWORD` in `secrets.h`, required, at least 8 characters).
  Without it, anyone on the Wi-Fi could flash the device. The core's auth is a SHA-256 /
  PBKDF2 challenge, so the password doesn't cross the network. The upload script reads the
  same define from `secrets.h` and passes `--auth`. One place, so the two can't disagree,
  and it stays out of the committed `platformio.ini`. `OTA_UPLOAD_PORT` (optional) sets the
  default address the same way.
- **The device connects back to the PC** for the image, on a TCP port that espota picks at
  random. A PC firewall that drops inbound connections makes the upload fail with "No response
  from device" *after* the password was accepted. Allow one port from the device's address
  and pin it with `PLATFORMIO_UPLOAD_FLAGS="--host_port=47602"`.
- **Rollback protection.** The prebuilt bootloader has app rollback enabled, so a new image
  boots as "pending verify". Arduino-ESP32 normally confirms it during init. We override
  `verifyRollbackLater()` to confirm it ourselves:
  - **Confirmed** after 60 s on Wi-Fi (`OTA_CONFIRM_AFTER_MS`), or as soon as another OTA
    starts. *Why that test:* what matters is that the device can still be reached for the
    next update. Firebase isn't required: a firmware that breaks Firebase but keeps Wi-Fi
    can be fixed over OTA. The 60 s catches crashes in the first exchanges after
    connecting (sign-in, stream, first state write).
  - **Rolled back** if it reboots before that: the bootloader sees an unconfirmed image and
    boots the previous one. Also rolled back if it runs 5 min without confirming
    (`OTA_ROLLBACK_AFTER_MS`), e.g. wrong Wi-Fi credentials in the new build.
  - *Not covered:* a firmware that confirms and then misbehaves (a crash loop after the
    first minute, broken sensing). That still needs a USB flash or another OTA.
- **The update runs inside `ArduinoOTA.handle()`** and blocks the loop for the transfer
  (a few seconds to tens of seconds). Sampling and Firebase stop; the device then reboots.
  The LED shows steady on (section 5.8), driven by its timer.
- **The listener starts once Wi-Fi first connects**, then lasts across reconnects (the UDP
  socket is bound to any address; mDNS follows the interface).
- **The partition table is never changed by OTA.** That's why the switch to
  `min_spiffs.csv` (section 7) was made over USB before mounting.

### 5.7 Configuration and secrets

- `include/config.h` is committed: pins, timings, and the default thresholds (the app can
  override the lock/unlock cutoffs, section 5.2).
- `include/secrets.h` is **git-ignored** and holds the Wi-Fi SSID and password, the Firebase
  Web API key and database URL, the device's Firebase account, and the OTA password (plus an
  optional OTA upload address; section 5.10). `include/secrets.example.h`
  is the committed template. The build stops with a clear `#error` if `secrets.h` is missing,
  or still has the pre-2.0 contents without the Firebase settings.
- The Firebase **Web API key isn't a secret** (it identifies the project, and it ships in
  every app build). The device password is. Access is controlled by the auth accounts and
  the database rules, not the key.
- The app's generated Firebase config (`firebase_options.dart`, `google-services.json`,
  `GoogleService-Info.plist`) is git-ignored. It isn't secret, but it's specific to one
  Firebase project, and anyone cloning the repo creates their own.

## 6. Database contract

Everything for one sensor lives under `/devices/<deviceId>/`. Examples are in
[firmware/README.md](firmware/README.md#what-the-device-writes).

| Path | Writer | Contents |
|------|--------|----------|
| `state` | device | `{lock, since, firmware}`. `lock` is `locked`, `unlocked`, `unknown`, `uncalibrated` or `sensor_error`. `since` is a server timestamp in ms. |
| `lastSeen` | device | Server timestamp (ms) of the last write |
| `live` | device | `{x, y, z, overflow}`, x/y/z in µT, only during a calibration session. `overflow`: any sample since the last write exceeded the range; x/y/z are then the last in-range value. |
| `config/calibration` | app | `{unlocked:{x,y,z}, locked:{x,y,z}, unlockedOverflow, lockedOverflow, savedAt}`. The overflow flags are optional booleans (section 5.4). |
| `config/thresholds` | app | Optional `{lockAbove, unlockBelow}` on `t`. Absent or invalid: the firmware's `config.h` defaults (0.30/0.15; section 5.2) |
| `config/liveNonce` | app | Any new integer opens or extends a calibration session (capped at 5 min, then a 15 min cooldown; section 5.4) |

### Access rules

`firebase/database.rules.json`: only UIDs listed as `true` under `/allowedUsers` can read or
write `/devices`. `/allowedUsers` can't be read or written by any client, only edited in the
console. Sign-up is disabled in the Auth settings, so the public API key can't be used to
create accounts.

- **An allow-list in data, not UIDs hard-coded in the rules.** The rules file stays generic
  and committable. Adding a phone or replacing the device account is a console data edit,
  not a rules deploy.
- **Device and user can write the same paths.** Per-path write rules (device-only `state`,
  app-only `config`) would be tighter. With two trusted accounts in one household, it isn't
  worth it yet (section 9).
- **The app uses the first device under `/devices`.** It's built for one door.

### Sign-in methods

- **Device: email/password only.** It has no screen for an OAuth flow, and FirebaseClient's
  `UserAuth` is the simplest fit.
- **People: Google or email/password.** Google avoids yet another password. It uses the
  `google_sign_in` plugin (7.x: `initialize()` once, then `authenticate()`), and passes its
  ID token to Firebase. On mobile, FlutterFire has no Google flow of its own.
- **No Apple sign-in.** It was added and then removed the same day: it needs the paid Apple
  Developer Program, and extra Apple setup for Android. Apple's App Store rules require it
  wherever Google sign-in is offered, so add it back if the app is ever published there.
  FlutterFire's `signInWithProvider(AppleAuthProvider())` is the simplest route.
- **The allow-list is the authorization, not the sign-in method.** Any provider can create a
  Firebase account, but only allow-listed UIDs can read the data. Sign-up stays disabled.
  A new Google account is let in by briefly re-enabling sign-up for its first sign-in.
  The app shows the UID to allow-list when access is denied. That adds a small console chore
  per new person, in return for keeping strangers from creating accounts.

## 7. Build and tooling

- **PlatformIO with the Arduino framework.** It's simpler than raw ESP-IDF for a project
  this size, gives reproducible builds from one `platformio.ini`, and works in VS Code and
  from the command line.
- First verified build: PlatformIO Core 6.2.0, `espressif32` platform 9.0.0, Arduino-ESP32
  core 4.0.0 (ESP-IDF 6.1.1), ESP32-S3 target. Firmware 2.0 (Firebase) uses 16% of RAM and
  **89.6% of the 1.25 MB app partition** (1.0 was 76%; 2.1 with the status LED is 89.7%; 2.3 is 89.9%; 2.4 and 2.5 are 90.0%; 2.6 with OTA is 1.24 MB, 62.8% of the larger 1.875 MB partition it now has, see below; 2.7 is 63.0%). TLS and FirebaseClient added about
  175 KB. Our code builds with no warnings. FirebaseClient 2.2.15 emits one
  `-Wheader-guard` warning from its own `AccessToken.h`. It's harmless, and we don't patch
  the library.
- **Dependencies** go in `lib_deps` in `platformio.ini`: only `mobizt/FirebaseClient @ ^2.2.13`.
  `-DENABLE_USER_AUTH -DENABLE_DATABASE` are build flags, not `#define`s in a source file,
  so the library's own translation units see them too.
- **Flash size is overridden to 4 MB.** The `esp32-s3-devkitc-1` board definition
  assumes the 8 MB N8 module and its 8 MB partition table. Our board has 4 MB, so
  `platformio.ini` sets `board_upload.flash_size = 4MB` and a 4 MB partition table.
  Without the override, the 8 MB size written into the image header makes the chip
  boot-loop before `setup()` runs.
- **Partition table: `min_spiffs.csv`** since 2.6: two 1.875 MB OTA app slots, a 128 KB
  SPIFFS (unused) and a coredump partition. Until 2.5 it was `default.csv` (two 1.25 MB slots,
  1.4 MB SPIFFS). OTA (section 5.10) took the firmware to 94.3% of a 1.25 MB slot, about 75 KB
  left. The table can only be changed over USB, so we switched before the device was mounted,
  rather than having to take it down later. NVS and otadata are at the same offsets in both
  tables, so the stored calibration and thresholds survive the switch. Firmware 2.6 uses
  62.8% of a slot. We never wanted a single-app table (`huge_app.csv`): it rules out OTA.
- **Two environments:** `esp32-s3` (USB, the default) and `ota` (same build, uploaded over
  Wi-Fi with espota; section 5.10). `ota` has its own build folder, so the first OTA build
  compiles everything once more.
- PlatformIO is installed in its own virtual environment at `~/.platformio/penv` (where the
  official installer puts it), not in the global Python packages.
- **`ARDUINO_USB_CDC_ON_BOOT=1`** sends `Serial` to the S3's native USB port, which is
  the only USB port on most small S3 boards. Boards with a separate UART port need this set
  to `0` to see serial output on that port.
- **Arduino-ESP32 3.x or later is required** since 2.7. The disconnect-reason handler uses the
  3.x+ `WiFi.onEvent` signature (`arduino_event_id_t`, `arduino_event_info_t`) and
  `WiFi.STA.disconnectReasonName()`. The code used to avoid APIs that changed between 2.x
  and 3.x/4.x so it built on either. That no longer mattered: the project has only ever run
  on 4.0, and FirebaseClient, the rollback hook and the partition setup were never tried on 2.x.
  It still avoids the ambiguous `Wire.requestFrom` overloads.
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
| Firmware compiles | ✅ 2026-12-20 (2.7, Wi-Fi recovery; both the `esp32-s3` and `ota` environments; 63.0% of the 1.875 MB app partition). No warnings in our code. |
| Wi-Fi recovery and self-restarts (2.7) | ❌ Not yet on hardware. To do: AP off for ~2 min (expect the logged reason, a kick a minute, reconnect when the AP returns); test builds with 2 min limits for the Wi-Fi restart and for the Firebase stall restart (heartbeat pointed at a denied path); then a night at the door with `lastSeen` never more than 5 min old. |
| OTA updates | ⚠️ 2026-12-20: 2.6 flashed over USB with the new partition table; boots from `app0`, kept its calibration, logs `[ota] listening as door-e76664.local`. The PC (Windows 10) doesn't resolve that `.local` name, so uploads need the IP (`--upload-port` or `OTA_UPLOAD_PORT`; a DHCP reservation keeps it stable). ✅ First OTA upload: 2.7 from a Linux laptop by IP; the uploader reported success and the device then answered every ping for 75 s, past the 60 s confirmation (the running version and the `confirmed` log line weren't read back). With `ufw` on, the PC needs an inbound rule (section 5.10). Rollback not yet tested (e.g. an OTA of a build with a wrong Wi-Fi password should come back after 5 min). Checked so far: the upload script finds `OTA_PASSWORD` in `secrets.h`; the prebuilt S3 bootloader has rollback enabled. |
| Calibration session cap | ✅ 2026-12-20 on hardware, with a test build (60 s cap, 30 s cooldown) and `liveNonce` bumped every ~18 s from the Firebase CLI: opened, extended up to the cap, cut off at 60 s, a bump during the cooldown ignored, reopened after it; `live` was being written during the reopened session. A single bump closed on its own after 45 s with no cooldown. The real 2.3.0 build then booted and opened a session on a bump. The 5/15 min values themselves weren't timed on hardware. |
| Back-off | ✅ Stream back-off verified on hardware with a denied path. ⚠️ Sign-in back-off not yet tested on hardware. |
| Runs on real hardware | ✅ 2026-12-20: boots, finds the QMC5883P at 0x2C, readings steady (~9 µT background). |
| Firebase sign-in, stream, writes on hardware | ✅ 2026-12-20: sign-in, state write and config stream work; a calibration saved from the app arrived and was stored (on 2.1). 2.2 broke config delivery (section 5.5); fixed in 2.3, where `liveNonce` changes arrive again. A calibration save on 2.3 not yet re-tested from the app. |
| Status LED | ⚠️ Serial log shows `offline` → `online` as expected. The physical LED and the error pattern haven't been checked by eye yet. |
| Classifier | Logic reviewed only. Not unit-tested or tested with a real lock. The 2.4 thresholds (and the inch figures in section 5.2) come from a dipole estimate, not from measurements. Thresholds from the app not yet tried on hardware. Overflow handling (2.5) not tested: it needs the magnet close enough to overflow. |
| QMC5883P register values | Checked against 2 community drivers. Not yet checked against the QST datasheet or real hardware. |
| Flutter app | ✅ 2026-12-20: `flutter analyze` clean, debug APK builds (Flutter 3.50.3 / Dart 3.14.3), including the on-demand live readings change, the session-cap hint, the thresholds card and the overflow flags. ❌ Not yet run on a phone, so the refresh cap and lock-change bump are untested. iOS not built (needs a Mac). |
| Google sign-in | ⚠️ Configured (provider on, debug SHA-1/256 registered, OAuth clients in config, iOS URL scheme set). Not yet tried on a device. |

## 9. Open items

- Run the session cap through a real calibration on a phone: check that the "No live
  readings" hint is clear enough when a refresh lands in the cooldown. If people do hit it,
  consider a device-written field (e.g. `liveBlockedUntil`) so the app can show a countdown.
  Also re-test saving a calibration from the app on 2.3 (config delivery was broken in 2.2).
- Test the sign-in back-off on hardware (wrong password), mindful of account lockout.
- Run the app on an Android phone; build for iOS on a Mac.
- Register a release signing key (and its SHA fingerprints) before distributing the APK
  beyond debug installs.
- End-to-end test: calibrate, turn the lock, check that the state flips once per turn, and
  check `unknown` with the magnet removed and offline with the device unplugged.
- Tune the thresholds on the real lock from the app: lock and unlock several times and check
  the live position lands clearly past each cutoff. If they settle, consider making those
  values the `config.h` defaults. `OFF_AXIS_MAX_FRACTION` and `DEBOUNCE_MS` are still
  compile-time only.
- Check whether the mounted magnet overflows ±8 G at 1–2″ (a 10×3 mm neodymium disc is
  roughly 9 G at 1.5″ and over 20 G at 1″). Overflow when locked is handled since 2.5;
  check that the device reports `locked` there, and that the unlocked position stays in
  range.
- Test the 2.7 Wi-Fi recovery and self-restarts on hardware (section 8).
- Secure the DC jack: it cut out when touched while opening the case on 2026-12-20.
- A watchdog for a hung main loop (`enableLoopWDT()` with a longer timeout through
  `esp_task_wdt_reconfigure`, paused during OTA). The timer-driven LED keeps showing "online"
  if the loop hangs (section 5.8). Not part of 2.7: the user chose the Wi-Fi fix and the stall
  restart first.
- Diagnostics in the database: the reset reason (`esp_reset_reason()`: brownout, watchdog,
  our own restart), Wi-Fi drop count, last drop reason and RSSI, written with the heartbeat
  (~1.3 MB/month). With it, the next outage could be explained without a serial cable.
- Unit-test `Classifier` (it's pure logic) with PlatformIO's native test runner.
- Tighter database rules: device-only `state`/`lastSeen`/`live`, app-only `config`, and
  value validation.
- Push notifications (e.g. "left unlocked for 10 min") would need Cloud Functions, FCM, an
  APNs key and the Blaze plan.
- Make the QMC5883P range configurable (2/8/12/30 G) in case the mounted magnet overflows ±8 G.
- Check that `.local` names resolve on the PC, and test OTA
  rollback with a deliberately broken build (e.g. wrong Wi-Fi password).
- If it ever runs on battery: deep sleep with wake-on-interrupt (DRDY or a threshold) and
  modem sleep. That changes the reporting design substantially.

---

## Decision log

Newest first. Each commit adds an entry: the date, what changed, and why.

### 2026-12-20: First OTA upload (2.7), and the PC firewall

- Uploaded 2.7 to the device over Wi-Fi from a Linux laptop. The first try failed with "No
  response from device": `ufw` was on, and the device has to connect back to the PC. It worked
  with an inbound rule for the device's IP on one port and espota's `--host_port` pinned to it.
- Documented in section 5.10 and `firmware/README.md`. The port isn't set in `platformio.ini`,
  because PCs without a firewall don't need it. No code change.

### 2026-12-20: Device recovers from a lost connection on its own (firmware 2.7)

- **The incident:** about 20 min after its last state write, the device stopped sending
  heartbeats and never came back. Its LED blinked slowly ("not connected"), and the LAN
  didn't show it. A power blip while opening the case rebooted it, and it reconnected at
  once. There was no serial log, so the cause of the drop itself isn't known.
- **Why it didn't come back:** the Wi-Fi backstop called `WiFi.disconnect()` + `WiFi.begin()`
  every 10 s, and the core treats our disconnect as deliberate and cancels its own reconnect.
  Any attempt slower than 10 s was cut off forever (section 5.6). Replaced by the core's
  auto-reconnect, a `WiFi.reconnect()` nudge every 60 s, and a restart after 10 min without
  Wi-Fi.
- **Firebase stall restart:** Wi-Fi up but no successful Firebase result for 20 min → reboot.
  Request timeouts now count as errors, so the LED stops showing "online" when nothing is
  getting through (section 5.5).
- **Heat or the 5 V 3 A supply were ruled out** as the main cause: brownout detection and the
  task watchdog would have reset the chip, and a reset reconnects. The loose DC jack is now an
  open item.
- **Scope chosen by the user:** the Wi-Fi fix and the stall restart. A loop watchdog and
  diagnostics written to the database were proposed and left for later (section 9). The code
  now needs Arduino-ESP32 3.x+ (`onEvent` signature, section 7). Firmware 2.7.0; not yet
  tested on hardware.

### 2026-12-20: 2.6 on the board over USB

- Flashed 2.6 over USB, which also wrote the `min_spiffs.csv` partition table. Calibration and
  default thresholds came back from NVS as expected. The OTA listener starts once Wi-Fi is up.
- The PC can't resolve `door-e76664.local`, so `--upload-port` must be the IP for now
  (section 8). No code change.

### 2026-12-20: Firmware updates over Wi-Fi; bigger app partitions (firmware 2.6)

- **Why now:** the device is about to be mounted by the door, where USB is awkward.
- **ArduinoOTA on the LAN**, password protected, uploaded with `pio run -e ota -t upload`.
  A pull from a URL was rejected: the binary contains the Wi-Fi and device passwords, so it
  can't be hosted publicly, and Firebase Storage needs the paid plan (section 5.10).
- **`OTA_PASSWORD` is required in `secrets.h`**; `scripts/ota_upload.py` reads it (and the
  optional `OTA_UPLOAD_PORT`) for the upload, so nothing secret goes into
  `platformio.ini`. The local `secrets.h` got a random 32-character password.
- **Rollback protection:** a new image must stay on Wi-Fi for 60 s (or receive another OTA)
  to be confirmed. Otherwise the bootloader returns to the previous image after a reboot,
  or the image rolls itself back after 5 min.
- **Partition table `default.csv` → `min_spiffs.csv`** (app slots 1.25 → 1.875 MB). OTA put
  the firmware at 94.3% of the old slot, and the table can only change over USB, so this
  was the last easy moment (section 7). NVS is at the same address, so the calibration is
  kept.
- New LED pattern: steady on while an update is being received. `default_envs = esp32-s3`,
  so a plain `pio run` still builds only the USB environment.

### 2026-12-20: Overflow counts as locked when unlocked was in range (firmware 2.5)

- **`live` carries `overflow`**, true if any sample since the previous write exceeded the
  sensor's range. While overflowing, x/y/z are the last in-range smoothed value.
- **Overflowed samples are kept out of the smoothing filter** (section 5.1). Before, they
  went straight in, and the chip's out-of-range values are unknown.
- **Overflow counts as locked** when the calibration's `unlockedOverflow` is `false`; the
  app sets it from the overflow flags seen during the unlocked capture. Otherwise overflow
  reads `unknown` (section 5.2). *Why (the user's reasoning):* if unlocked doesn't overflow,
  only the magnet near its closest point can overflow the sensor, so overflow means locked.
- The app shows overflow in the live view, warns when the unlocked capture overflowed, and
  notes that an overflowing locked capture is fine. It saves the flags only when the device
  reported them, so a capture from older firmware can't switch the rule on unverified.
- Not chosen: a guard against a stray magnet (section 5.2, "Accepted risk") and the 30 G
  range. NVS still reads the 2.4 calibration record. Firmware 2.5.0.

### 2026-12-20: Thresholds fit the lever mounting and are set from the app (firmware 2.4)

- **The mounting is now known:** the magnet is on the end of the lock lever, about 5–6″
  from the sensor unlocked and 1–2″ locked. The field rises with roughly the cube of
  closeness, but `t` is linear in field, so the old cutoffs bunched into the last ~0.6″ of
  travel, and locked only counted within about ±0.2″ of the calibrated spot (section 5.2).
- **Default thresholds lowered from 0.65/0.35 to 0.30/0.15** (about 2.2″/2.7″ in that
  geometry), to catch every lock even if the lever stops a little short.
- **No more `t > 1.5` → `unknown`:** a magnet closer than at calibration is locked. The
  off-line tolerance now scales with `max(1, t)`, so the swinging magnet's change of
  direction past the calibrated point can't trigger `unknown` instead.
  `T_OUT_OF_RANGE_MARGIN` replaced by `T_MIN` (−0.5).
- **Thresholds come from `config/thresholds`**, set on the app's calibrate screen (a range
  slider showing the live position against the saved calibration). They're stored in NVS,
  and `config.h` holds the defaults. *Why:* the user expected them to be set alongside the
  calibration, and the right values only show up on the real lock.
- Recorded that a fallen-off magnet reads `unlocked` in this mounting, and that a strong
  magnet at 1–2″ may overflow ±8 G (section 9). Firmware 2.4.0. App: `Thresholds` and
  `Vec3.positionBetween` in `device.dart`.

### 2026-12-20: Device caps calibration sessions; stream events fixed (firmware 2.3)

- **Calibration sessions are cut off 5 min after they open** (`LIVE_SESSION_MAX_MS`),
  whatever `liveNonce` does. Bumps still extend a session by 45 s, but never past the cap.
  After a cut-off, nonce changes open nothing for 15 min (`LIVE_COOLDOWN_MS`).
- **Why:** the app bumps the nonce only when needed, but that guard lived only in the app.
  A flapping lock with the screen open or a buggy or old build could still keep `live`
  streaming at 4 Hz, ~5–6 GB/month, and on Spark going over 10 GB switches the database off.
  A cap alone would let a runaway reopen a session right after each cut-off; the cooldown
  holds any trigger to 25 % duty, worst case ~1.7 GB/month including normal use
  (sections 5.4 and 5.9). A rolling budget would bound it the same but is harder to explain.
- **App:** the "No live readings" text now says the device stops after 5 minutes in a row
  and to try again in 15 minutes if refresh does nothing. No new database field.
- **Fixed: 2.2 dropped every stream event.** The "rejected request looks like a success"
  filter treated the raw SSE text as an error, so the device never fetched `config` and
  ignored new calibrations and nonce bumps (section 5.5). Found because the first cap test
  logged nothing. Stream payloads starting with `event:` are now accepted.
- Serial logs each session open, extension, cut-off (with the limit), ignored nonce and the
  end of the cooldown. Firmware 2.3.0. The section 9 item for a device-side cap is done.

### 2026-12-20: App asks for live readings only when needed

- **The calibrate screen no longer bumps `config/liveNonce` every 20 s.** It bumps once on
  open, when `state/lock` changes while the screen is open (the initial value delivered on
  subscription doesn't count), and on a manual refresh (new refresh icon in the app bar, and
  a Refresh button when readings are stale), capped at 3 per rolling minute; the control is
  disabled with a countdown when capped. Automatic bumps don't count toward the cap.
- **Why:** a screen left open kept the device streaming `live` at 4 Hz forever, about
  5 GB/month of the 10 GB Spark allowance (section 5.9). Now an idle open screen costs one
  45 s session. A lock-state change is the moment readings are needed anyway: the user is
  turning the lock to capture it.
- **Stale readings are no longer shown.** The screen re-renders once a second; when there's
  no reading from the last 3 s it shows "No live readings — tap refresh" (or "Waiting…" for
  10 s after a bump) instead of the last values, and Capture stays disabled. Capture already
  averaged only readings received during its 2 s window.
- No firmware change. A device-side session cap stays in section 9 as optional
  defence-in-depth.

### 2026-12-20: Back-off on Firebase failures; free-plan budget (firmware 2.2)

- **Exponential back-off** (2 s doubling to 5 min) for sign-in, the config stream and our
  requests, replacing the library's immediate stream re-send, its 5 s sign-in retry and our
  fixed 2 s write retry. The stream is now cancelled and re-subscribed by our code
  (section 5.5).
- **Fixed: rejected requests counted as successes.** The library delivers the error text as
  data before the error itself; such payloads are now ignored. Found while testing the
  back-off, which kept resetting. It's also why the first hardware run logged
  `state -> uncalibrated` for a write that was then rejected.
- `RETRY_INTERVAL_MS` replaced by `BACKOFF_MIN_MS`/`BACKOFF_MAX_MS`.
- **Free-plan analysis** added as section 5.9: normal use is about 60 MB of the 10 GB monthly
  download allowance. The old rejection flood alone would have used about 6.5 GB, and on
  Spark, going over switches the database off for the month. Still unguarded: a calibrate
  screen left open (section 9).

### 2026-12-20: Status LED; first hardware run with Firebase (firmware 2.1)

- **First run against Firebase on the real board.** Every request failed with
  `401 Permission denied`: sign-in worked, but `/allowedUsers` was empty, so the rules
  rejected the device. The user added the UIDs in the console, and sign-in, state writes,
  the config stream and a calibration from the app then all worked (section 8). The failure
  also showed FirebaseClient retrying a rejected stream ~5 times a second (section 9).
- **Added a status LED on GPIO 7** (the user's choice, kept because no onboard LED is known on
  this board): a blip every 2 s when online, plus a flash per successful request; a slow
  blink when not connected; a fast blink on error. That 401 case would have shown as a fast
  blink with no serial cable attached. Reasoning in section 5.8.
- `cloud::link()` and `cloud::okCount()` expose the link health; `CLOUD_CONNECT_GRACE_MS`
  (30 s) turns "still connecting" into an error. Firmware version 2.1.0.

### 2026-12-20: Commit as we go

- `CLAUDE.md` now says to commit work as it's done, not only on request. The rule that every
  commit updates this file is unchanged. Before this, nothing from the Firebase/app work had
  been committed, so the next commit covers all of the 2026-12-20 entries below.

### 2026-12-20: Apple sign-in removed; app analysed with Flutter 3.50

- Removed Apple sign-in (code and setup docs) at the user's request. Reasons in section 6,
  "Sign-in methods".
- Installed Flutter 3.50.3 (user-level, at `~/develop/flutter`; not on PATH) and generated
  the `android/` and `ios/` folders with `flutter create --org com.giplgwm`. That gives the
  Android package `com.giplgwm.door_lock`; Firebase and the SHA fingerprints are tied to it.
- The first `flutter analyze` found two problems in the never-compiled code. Our `LockState`
  enum clashed with Flutter's own `LockState` widget, so it's now `DoorState`. And
  `package:flutter/material.dart` is deprecated since Flutter 3.47: the app now imports
  `package:material_ui/material_ui.dart` and depends on `material_ui: ^1.1.0`, as Flutter's
  own project template does.
- Ran `flutterfire configure` against `door-lock-tracking`. It registered the Android and iOS
  apps in Firebase and wired the Google Services Gradle plugin into `android/`. Added the
  debug key's SHA-1 and SHA-256 to the Android app with the Firebase CLI, and re-ran the
  configure step so `google-services.json` has the OAuth clients. On Windows, FlutterFire
  doesn't write `GoogleService-Info.plist`, so the iOS Google URL scheme was added to
  `Info.plist` by hand, from `iosClientId`. The platform folders are now committed (section 2).
- The first APK build failed because Gradle couldn't install NDK 28.2. The newest Android
  command-line tools replaced `sdkmanager` with an `android` CLI, which spells packages with
  a `/` (`ndk/28.2.13676358`), and Gradle's automatic install still uses the old `ndk;…` form.
  Installing it with `android sdk install` fixed it (`app/README.md`). Debug APK builds.

### 2026-12-20: Google and Apple sign-in in the app

- Added Google (`google_sign_in` ^7.2.0) and Apple (FlutterFire `AppleAuthProvider`) sign-in
  next to email/password, in a new `app/lib/auth.dart`. Cancelling a sign-in sheet is silent,
  and known Firebase errors get readable messages.
- When the database denies access, the status screen now shows the account's UID with a copy
  button, because Google/Apple UIDs only exist after the first sign-in.
- `firebase/README.md` has the provider setup: Android SHA fingerprints, the iOS URL scheme,
  the Apple capability and App ID, the optional Android Services ID and key, and how to
  let a new account in while sign-up is disabled (section 6, "Sign-in methods").
- The device still uses email/password; nothing changed in the firmware.

### 2026-12-20: Phone app via Firebase; the device now classifies (firmware 2.0)

- **Why:** the goal changed from "readings to a C# server on the PC" to "an iOS + Android app
  that shows locked/unlocked from anywhere and runs a calibration flow". Push notifications
  weren't wanted. The C# server had never been written.
- **Firebase Realtime Database replaces the C# server** as the link between device and app.
  A phone can't receive HTTP, and away-from-home access needs a relay. RTDB on the free plan
  gives live updates both ways with nothing to host (section 2).
- **The device classifies** with stored reference vectors, hysteresis, debounce and an
  `unknown` state, and sends only state changes plus a 5-minute heartbeat. This reverses
  "server classifies" (section 2). Calibration still changes without reflashing, via
  `config/calibration`.
- **Calibration is declarative:** the app captures averaged live readings and writes the
  references; the device stores them in NVS (section 5.4). Commands were rejected because
  stale ones would run at the wrong time.
- **FirebaseClient** becomes the first library dependency. TLS uses the core's built-in CA
  bundle instead of the library examples' `setInsecure()`. Flash use went from 76% to 89.6%
  (section 7).
- **Removed:** the `change`/`settled`/10 s heartbeat logic, the raw-vector JSON payload,
  `SERVER_URL`/`API_KEY`, and the C# contract in `firmware/README.md`.
- **Added:** a Flutter app in `app/` (sign in, status, calibrate), and `firebase/` with the
  rules and setup steps. The app hasn't been compiled yet (section 8).
- `secrets.h` gained the Firebase settings, and `config.h` stops the build with an `#error` if
  they're missing. The `CLAUDE.md` rule changed from "never read or commit `secrets.h`" to
  "never commit": the file now needs editing when the setup changes, and the Wi-Fi password
  ending up in a session transcript was judged an acceptable trade-off.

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
