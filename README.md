# door-locked-track

Tells whether the front door is locked. A magnet on the lock's thumb-turn moves when the
lock turns. A magnetometer next to it, read by an ESP32-S3, picks up the change. The device
works out "locked" or "unlocked" itself and writes it to a Firebase Realtime Database. A
phone app (iOS + Android) shows it from anywhere and runs the calibration.

```
[magnet on thumb-turn] ~~field~~> [GY-271 (QMC5883P)] --I2C--> [ESP32-S3] --HTTPS--> [Firebase RTDB] <--> [Flutter app]
```

## Layout

| Path | What it is |
|------|------------|
| [firmware/](firmware/) | On-device code (PlatformIO, Arduino framework). Wiring, setup, flashing and the data it writes: [firmware/README.md](firmware/README.md). |
| [app/](app/) | Flutter phone app: status and calibration. Setup: [app/README.md](app/README.md). |
| [firebase/](firebase/) | Database security rules and the one-time Firebase setup steps: [firebase/README.md](firebase/README.md). |
| [DESIGN.md](DESIGN.md) | How the system works and **why** it was built this way. Start here before changing anything. |

## Quick start

1. [Set up Firebase](firebase/README.md).
2. Flash the firmware:

   ```sh
   cd firmware
   cp include/secrets.example.h include/secrets.h   # then fill in Wi-Fi + Firebase
   pio run -t upload
   pio device monitor
   ```

3. [Build the app](app/README.md), sign in and calibrate.

## Contributing

Every commit must also update [DESIGN.md](DESIGN.md). Record what changed and why, so the
document stays an accurate history of the project's decisions.
