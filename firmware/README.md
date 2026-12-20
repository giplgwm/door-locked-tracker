# Door-lock sensor firmware (ESP32-S3 + GY-271)

A magnet on the lock's thumb-turn changes the magnetic field at a GY-271 magnetometer
as the lock turns. The ESP32-S3 samples the field at 20 Hz, smooths it, and POSTs JSON
readings over HTTP to a C# server on the home LAN.

## Wiring

| GY-271 | ESP32-S3 |
|--------|----------|
| VCC    | 3V3      |
| GND    | GND      |
| SDA    | GPIO 8   |
| SCL    | GPIO 9   |
| DRDY   | not used |

You can change the pins in [include/config.h](include/config.h). The firmware detects which
chip your GY-271 carries: **QMC5883L** (0x0D, most common), **QMC5883P** (0x2C) or
**HMC5883L** (0x1E). All three run on their ~8 gauss range so that a nearby magnet doesn't
saturate them.

## Setup

1. Install [PlatformIO](https://platformio.org/) (VS Code extension or `pip install platformio`).
2. Copy `include/secrets.example.h` to `include/secrets.h` and set your Wi-Fi details and
   `SERVER_URL` (use the PC's LAN IP, for example `http://192.168.1.50:5000/api/door/readings`).
3. Build and flash: `pio run -t upload`. Then watch the output: `pio device monitor`.

If the serial monitor stays blank, see the `ARDUINO_USB_CDC_ON_BOOT` note in
[platformio.ini](platformio.ini).

### Server-side requirements

- Kestrel must listen on the LAN, not only on localhost. For example
  `app.Run("http://0.0.0.0:5000")` or `"urls": "http://0.0.0.0:5000"` in `appsettings.json`.
- Windows Firewall must allow inbound TCP on that port (Private network profile).
- Give the PC a DHCP reservation so that its IP doesn't change.

## When readings are sent

| `reason`    | Trigger |
|-------------|---------|
| `boot`      | First report after power-up. A reset `seq` also shows the device restarted. |
| `change`    | The smoothed field moved at least `CHANGE_THRESHOLD_UT` (15 µT) from the last value sent. At most one every 250 ms while the latch turns. |
| `settled`   | 1 s after the last `change`, so the server gets the resting value. |
| `heartbeat` | Nothing was sent for 10 s. If heartbeats stop, the device is offline. |

A failed POST is retried every 2 s. Only the latest reading matters, so nothing is queued.

## Payload

`POST {SERVER_URL}` with `Content-Type: application/json` (and `X-Api-Key` if `API_KEY` is set):

```json
{
  "deviceId": "door-a1b2c3",
  "firmware": "1.0.0",
  "seq": 42,
  "uptimeMs": 123456,
  "reason": "change",
  "rssi": -58,
  "sensorOk": true,
  "sensor": "QMC5883L",
  "x": 112.43, "y": -35.10, "z": 48.77,
  "magnitude": 127.48,
  "rawX": 3373, "rawY": -1053, "rawZ": 1463,
  "overflow": false
}
```

- `x`, `y`, `z` and `magnitude` are in **microtesla** and smoothed. `raw*` are the last
  unsmoothed ADC counts.
- If the sensor is missing or failing, `sensorOk` is `false` and the field values are `null`.
- If `overflow` is `true`, the magnet is too close for the sensor's range. Move it further away.
- The device has no clock, so the server should timestamp readings when they arrive.

A matching C# type (camelCase, ASP.NET Core's default JSON naming):

```csharp
public record DoorReading(
    string DeviceId, string Firmware, uint Seq, uint UptimeMs, string Reason, int Rssi,
    bool SensorOk, string Sensor,
    float? X, float? Y, float? Z, float? Magnitude,
    int? RawX, int? RawY, int? RawZ, bool Overflow);

// app.MapPost("/api/door/readings", (DoorReading r) => { ...; return Results.Ok(); });
```

Return any 2xx status for success. Any other status counts as a failure and is retried.

## Calibrating locked/unlocked

The device sends only the field vector. The server decides whether the door is locked:

1. Mount the sensor and magnet. Watch the serial monitor (it prints the field every 500 ms)
   while you turn the lock to check that the reading changes a lot and `OVERFLOW` doesn't appear.
2. On the server, record the `(x, y, z)` reading in each position as `lockedRef` and `unlockedRef`.
3. Classify each reading by the nearest reference vector. Report "unknown" or "ajar" if the
   reading is far from both, for example when the lock is part-turned or the magnet fell off.

Use the whole vector, not just `magnitude`. Turning a magnet can change its direction more
than its strength.

## Test without the server

```sh
curl -X POST http://localhost:5000/api/door/readings -H "Content-Type: application/json" \
  -d '{"deviceId":"test","firmware":"1.0.0","seq":1,"uptimeMs":1,"reason":"boot","rssi":-50,"sensorOk":true,"sensor":"QMC5883L","x":1,"y":2,"z":3,"magnitude":3.74,"rawX":30,"rawY":60,"rawZ":90,"overflow":false}'
```
