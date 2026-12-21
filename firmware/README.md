# Door-lock sensor firmware (ESP32-S3 + GY-271)

A magnet on the lock's thumb-turn changes the magnetic field at a GY-271 magnetometer
as the lock turns. The ESP32-S3 samples the field at 20 Hz and smooths it. It classifies
each reading as locked or unlocked against two calibrated reference readings, and writes
the state to a Firebase Realtime Database whenever it changes. The [phone app](../app/README.md)
reads the state from there and sets the calibration.

## Wiring

| GY-271 | ESP32-S3 |
|--------|----------|
| VCC    | 3V3      |
| GND    | GND      |
| SDA    | GPIO 8   |
| SCL    | GPIO 9   |
| DRDY   | not used |

Status LED (optional): GPIO 7 → 220 Ω–1 kΩ resistor → LED anode (long leg), LED cathode → GND.

| LED | Meaning |
|-----|---------|
| Short blip every 2 s | Online: Wi-Fi and Firebase connected. An extra flash means a request just went through. |
| Slow blink (1 per second) | On, but not connected: no Wi-Fi yet, or still connecting to Firebase |
| Fast blink (5 per second) | Error: Firebase is rejecting the device (rules, allow-list, password), sign-in has failed for 30 s, or the magnetometer is missing |
| Steady on | Receiving a firmware update over Wi-Fi |

You can change the pins in [include/config.h](include/config.h). The firmware detects which
chip your GY-271 carries: **QMC5883L** (0x0D, most common), **QMC5883P** (0x2C) or
**HMC5883L** (0x1E). All three run on their ~8 gauss range so that a nearby magnet doesn't
saturate them.

## Setup

1. Set up Firebase: [firebase/README.md](../firebase/README.md).
2. Install [PlatformIO](https://platformio.org/) (VS Code extension or `pip install platformio`).
3. Copy `include/secrets.example.h` to `include/secrets.h`. Fill in your Wi-Fi details, the
   Firebase Web API key and database URL, the device's Firebase account and an OTA password.
4. Build and flash over USB: `pio run -t upload`. Then watch the output: `pio device monitor`.
   You should see `[cloud] started`, `[led] online`, then `[cloud] state -> uncalibrated`.
5. Calibrate from the app.

If the serial monitor stays blank, see the `ARDUINO_USB_CDC_ON_BOOT` note in
[platformio.ini](platformio.ini).

## Updating over Wi-Fi (OTA)

Once a 2.6+ firmware has been flashed over USB, later updates can go over Wi-Fi from a PC
on the same network:

```
pio run -e ota -t upload --upload-port door-xxxxxx.local
```

- The device's name is its ID (in the serial log, or under `/devices` in the database). If
  `.local` names don't resolve on your PC, use the device's IP address (serial log
  `[wifi] connected, ip=…`, or your router's client list).
- Put `#define OTA_UPLOAD_PORT "door-xxxxxx.local"` in `secrets.h` to drop `--upload-port`.
- If it fails with "No response from device" after authenticating, the PC's firewall is
  blocking the device's connection back. With `ufw`, allow one port and pin the upload to it:
  `sudo ufw allow proto tcp from <device IP> to any port 47602`, then
  `PLATFORMIO_UPLOAD_FLAGS="--host_port=47602" pio run -e ota -t upload --upload-port <device IP>`.
- The password is `OTA_PASSWORD` from `secrets.h`; the upload reads it from there.
- The LED stays on during the transfer, then the device reboots into the new firmware.
- **Rollback:** a new firmware has to stay on Wi-Fi for 1 minute to be kept. If it crashes
  or reboots before that, or can't get onto Wi-Fi within 5 minutes, the device goes back
  to the previous firmware by itself. The serial log says `[ota] new firmware confirmed`.
- A USB flash is still needed to change the partition table (and after flashing anything
  older than 2.6, which has no OTA).

## What the device writes

Everything lives under `/devices/<deviceId>/`. The device ID is `door-` plus the last 3 MAC
bytes, unless `DEVICE_ID` is set in `config.h`.

| Path | When | Contents |
|------|------|----------|
| `state` | on boot and on every change | `{"lock": "locked", "since": <server ms>, "firmware": "2.7.0"}` |
| `lastSeen` | with every state write, and every 5 min | server timestamp (ms) |
| `live` | ~4 Hz, only during a calibration session | `{"x": 112.43, "y": -35.10, "z": 48.77, "overflow": false}` µT, smoothed. `overflow` is true if any sample since the previous write exceeded the sensor's range; x/y/z are then the last in-range smoothed value. |

`lock` is one of `locked`, `unlocked`, `unknown`, `uncalibrated` or `sensor_error`.

The device reads `/devices/<deviceId>/config`, which the app writes:

```json
{
  "calibration": {
    "unlocked": {"x": 40.1, "y": -12.0, "z": 30.5},
    "locked":   {"x": 180.7, "y": 60.2, "z": -20.9},
    "unlockedOverflow": false,
    "lockedOverflow": true,
    "savedAt": 1766200000000
  },
  "thresholds": {"lockAbove": 0.3, "unlockBelow": 0.15},
  "liveNonce": 1766200000
}
```

- The calibration is stored in flash (NVS), so the device classifies correctly after a reboot
  even before it's back online. The database is the source of truth: removing the calibration
  there makes the device report `uncalibrated`.
- `unlockedOverflow: false` (the unlocked capture stayed in range) makes the device count an
  overflowing reading as locked. Missing or `true`: overflow reads as `unknown`.
  `lockedOverflow` is only a record; the device ignores it.
- `thresholds` is optional. Without it, or if it isn't `0 < unlockBelow < lockAbove < 1`, the
  device uses the defaults in `config.h`. It's stored in NVS like the calibration.
- Changing `liveNonce` opens a calibration session: `live` readings for 45 s. Each further
  change extends it by 45 s, but a session is cut off 5 min after it opened, and then
  changes are ignored for 15 min. The app bumps it when the calibrate screen opens, when the
  lock state changes while it's open, and on a manual refresh.

## How it decides locked/unlocked

The reading is placed on the line from the unlocked reference (`t = 0`) to the locked
reference (`t = 1`), using the full 3-D vector:

- `t > 0.30` → locked, `t < 0.15` → unlocked by default. In between, it keeps the previous
  state (hysteresis). Both cutoffs sit well below 1 because the field grows with roughly the
  cube of how close the magnet is. The app's calibrate screen can change them.
- `t` above 1 (magnet closer than at calibration) is still locked.
- If the reading is far off that line, or well below the unlocked end (`t < −0.5`), it reports
  `unknown`.
- A sample that overflows the sensor's range (±8 G) is kept out of the smoothing. It counts
  as locked if the calibration says the unlocked reading didn't overflow, otherwise as
  `unknown`.
- A new state must hold for 500 ms before it's reported (debounce).

The serial monitor prints `t` and the off-line distance every 500 ms. Use them when mounting
the sensor. `OVERFLOW` means the field is beyond the sensor's range; that's fine at the
locked position, but not at unlocked.

Default thresholds are in [include/config.h](include/config.h). The reasoning is in
[DESIGN.md](../DESIGN.md#5-firmware-behaviour).
