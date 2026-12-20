# door-locked-track

Tells whether the front door is locked. A magnet on the lock's thumb-turn moves when the
lock turns. A magnetometer next to it, read by an ESP32-S3, picks up the change and sends
readings over Wi-Fi to a C# server on the home PC.

```
[magnet on thumb-turn] ~~field~~> [GY-271 (QMC5883P)] --I2C--> [ESP32-S3] --HTTP POST JSON--> [C# server on home PC]
```

## Layout

| Path | What it is |
|------|------------|
| [firmware/](firmware/) | On-device code (PlatformIO, Arduino framework). See [firmware/README.md](firmware/README.md) for wiring, setup, flashing and the HTTP payload. |
| [DESIGN.md](DESIGN.md) | How the system works and **why** it was built this way. Start here before changing anything. |

The C# server isn't in this repo yet. The payload it must accept is documented in
[firmware/README.md](firmware/README.md#payload).

## Quick start (firmware)

```sh
cd firmware
cp include/secrets.example.h include/secrets.h   # then edit Wi-Fi + server URL
pio run -t upload
pio device monitor
```

## Contributing

Every commit must also update [DESIGN.md](DESIGN.md). Record what changed and why, so the
document stays an accurate history of the project's decisions.
