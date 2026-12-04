# TTGO LoRa32: presence node

A battery node that watches a room with an **HLK-LD2410S** 24 GHz radar and sends short reports over **LoRa**. For each report period it sends the smallest and the largest distance to a person and how long somebody was present. It also sends its own health, alerts when the sensor stops working, and updates its firmware over Wi-Fi.

The project is an exercise in a "production-ready" device: version from git, ring log with levels, config with limits and migrations, power-on self-test, a documented radio protocol, and OTA with rollback.

> **Status:** in development. The stages are in [IMPLEMENTATION.md](IMPLEMENTATION.md#development-plan).

## How it works

```mermaid
flowchart LR
    S["LD2410S radar"] -->|"UART frames, 2 Hz"| N["TTGO LoRa32<br/>min/max distance,<br/>presence time"]
    S -->|"OUT: HIGH = somebody"| N
    N -->|"LoRa 868.3 MHz<br/>REPORT · HEALTH · ALERT"| R(["any LoRa receiver"])
    PC["laptop / phone"] -.->|"Wi-Fi AP, only after 'ota ap'"| N
    PC -.->|"USB serial: commands, log"| N
```

1. The sensor sends a small frame 2 times per second (`sensor_rate_dhz`): state (somebody or nobody) and distance in cm. The distance is updated about every 2 s and is the nearest target. The sensor does not tell motion from a static person, and moving machines also count as presence.
2. While somebody is present, the node collects the smallest and largest distance and how long the presence was.
3. At the end of each report period (10 s by default) it sends a **REPORT**. If nobody was there, it sends nothing.
4. At start-up and every 15 min it sends **HEALTH**: firmware hash, uptime, reboots, self-test result, faults, battery.
5. When the sensor stops sending frames, it sends an **ALERT** at once.

The radio frames are described in [PROTOCOL.md](PROTOCOL.md).

## Hardware

| Part | Notes |
|---|---|
| TTGO LoRa32 v2.1 (T3 v1.6) | ESP32 + SX1276 868 MHz. The onboard OLED is not used |
| HLK-LD2410S | low power 24 GHz radar, **3.3 V only** |
| 868 MHz antenna | on the TTGO SMA/IPEX connector |

### Wiring

```
        TTGO LoRa32 v2.1                  HLK-LD2410S
      ┌──────────────────┐            ┌──────────────────┐
      │              3V3 ├────────────┤ 3V3              │
      │              GND ├────────────┤ GND              │
      │          GPIO 36 ├────────────┤ OT1  (UART TX)   │
      │          GPIO 14 ├────────────┤ RX   (UART RX)   │
      │          GPIO 34 ├────────────┤ OT2  (presence)  │
      └──────────────────┘            └──────────────────┘
```

| Signal | ESP32 pin | Notes |
|---|---|---|
| Sensor UART TX → ESP RX | GPIO 36 | input only pin, **external 10 kΩ pull-up to 3V3 is required** (see below) |
| ESP TX → sensor UART RX | GPIO 14 | also SD card `SCK` (keep the slot empty) and JTAG `TMS` |
| Sensor `OT2` (presence) | GPIO 34 | input only, HIGH = somebody |
| Battery voltage | GPIO 35 | onboard divider, do not connect anything |
| SX1276 | 5, 19, 27, 18, 26, 23 | onboard |

Pins are defined in [include/config.h](include/config.h).

**Pull-up on GPIO 36.** Between frames the sensor TX pin goes to high impedance. GPIO 34–39 have no internal pull-up, so without a resistor the RX line floats and the UART receives noise bytes (`00`, `FF`, `FE`, `FC` …) while the radar measures. A 10 kΩ resistor from GPIO 36 to 3V3 keeps the line HIGH, and the noise is gone.

### Power

> ⚠️ **Always connect the antenna before you power the board.** The radio can be damaged if it transmits without an antenna.

> ⚠️ **The battery connector (JST) is for one Li-ion/LiPo cell (3.7 V) only.** Never connect 5 V or 9 V to it.

> ⚠️ **The LD2410S takes 3.0–3.6 V.** Connect it to **3V3**, not to 5V.

Without a battery, power the board from USB or with 5 V on the **5V** pin.

### Measured current

Board current at 5 V on the 5V pin, USB disconnected, multimeter in series (mA range ≥ 200 mA). This is the whole board (regulator, charger, USB-UART bridge), not only the ESP32.

| State | Current |
|---|---|
| Nobody present, waiting | _TODO_ |
| Somebody present, collecting | _TODO_ |
| OTA AP on | _TODO_ |
| Light sleep (phase 2) | _TODO_ |

Datasheet values for reference: ESP32 at 80 MHz ≈ 20–30 mA, LD2410S 45–446 µA, SX1276 TX ≈ 30–90 mA for ~30 ms per frame.

## Build and flash

Two build environments, one code base:

| Env | Use | Log | Test commands |
|---|---|---|---|
| `ttgo-lora32-dev` (default) | on the desk | all levels, default DEBUG, hex of every TX | yes |
| `ttgo-lora32-prod` | the image that goes out | INFO and higher, default WARN | not compiled |

```sh
pio run -e ttgo-lora32-dev -t upload
pio device monitor
```

The version comes from `git describe` at build time. With uncommitted changes the version gets a `-dirty` suffix. A `prod` build of a dirty tree asks for confirmation; in a non-interactive build it fails unless `ALLOW_DIRTY=1` is set:

```sh
ALLOW_DIRTY=1 pio run -e ttgo-lora32-prod
```

The partition table is `ota_nofs_4MB.csv`.

Every build also makes `firmware.ota` (the OTA package) next to `firmware.bin` in `.pio/build/<env>/`.

## Console commands

The console is on the USB serial port, 115200 baud. Send `help` for the list.

| Command | What it does | In prod |
|---|---|---|
| `help` | list of the commands | yes |
| `version` | firmware version and git hash, build time, hardware, protocol version, serial, uptime, reboots and last reset reason, OTA state, config version | yes |
| `log dump [n]` | last `n` log records from the ring (`0..64`, no `n` or `0` = all). Console answers are not in the dump | yes |
| `log level [n]` | without `n`: the current log level; `n` = `1..5`: set the runtime log level. Until `config set log_level` (stage 4) | dev only |
| `config get` | all settings with their limits | yes |
| `config set <name> <value>` | change one setting; answers `OK old -> new` or `ERR <reason>` | yes |
| `config reset` | defaults of this firmware; serial number and boot counter stay | yes |
| `self-test` | runs the power-on self-test again and sends HEALTH | yes |
| `sensor calib` | auto threshold of the sensor: nobody in the room for 2 min, see [Installation](#installation) | yes |
| `ota ap [ip]` | starts the OTA Wi-Fi access point, see [OTA update](#ota-update) | yes |
| `serial set <id>` | sets the device id (`SRC` in frames) | dev only |
| `sensor raw [on\|off]` | prints every sensor frame | dev only |
| `post fail <bit>` | makes one self-test block fail at the next boot | dev only |
| `config ver <n>` | writes a config version into NVS, to test migrations after a reboot | dev only |
| `config stress` | saves the config in a loop (two values one after the other), to test a power cut during a save | dev only |
| `crash` | causes a panic, to test the crash path | dev only |

Example:

```
> config set report_period_s 5
ERR range: report_period_s must be 10..3600
> config set report_period_s 30
OK report_period_s 10 -> 30 (saved)
```

### Settings

| Name | Limits | Default | Applied |
|---|---|---|---|
| `report_period_s` | 10..3600 | 10 | at once |
| `check_period_s` | 60..600 | 60 | at once |
| `health_period_min` | 1..1440 | 15 | at once |
| `tx_power_dbm` | 2..14 | 14 | at once |
| `log_level` | 0..5 | dev 4, prod 2 | at once |
| `sensor_lost_s` | 2..60 | 5 | at once |
| `sensor_max_gate` | 1..16 (~0.7 m per gate) | 8 | written to the sensor |
| `sensor_delay_s` | 10..120 | 10 | written to the sensor |
| `sensor_rate_dhz` | 5..80 (0.1 Hz) | 20 | written to the sensor |

- `sensor_max_gate`: how far the sensor looks. Set it to the room size (room depth in m / 0.7), else it sees through the walls and never reports "nobody".
- `sensor_delay_s`: how long the sensor keeps "somebody" after the last detection (its unmanned delay).
- `sensor_rate_dhz`: how often the sensor sends a frame (0.1 Hz). The distance inside the frame is updated about every 2 s, whatever this value is.
- The sensor keeps its settings in its own flash. The node remembers what it wrote and writes again only when a value changed.

### Installation

At every new place:

1. Point the sensor to the room: nothing in front of it closer than ~0.7 m, no machines (fans, printers) in the beam (±60°).
2. `config set sensor_max_gate <n>`, n = room depth in m / 0.7, rounded up.
3. `sensor calib`, then leave the room for 2 min. The log shows the progress. The sensor measures the empty room and sets its own thresholds.

Details about the sensor: [docs/LD2410S.md](docs/LD2410S.md).

## OTA update

1. Build the new image: `pio run -e ttgo-lora32-prod`. The package is `.pio/build/ttgo-lora32-prod/firmware.ota`.
2. In the console: `ota ap` (or `ota ap 10.0.0.1` for another address).
3. Connect the laptop or phone to the Wi-Fi network `PRS-<serial>-OTA`. It has no password.
4. Open `http://192.168.4.1` (or the address from step 2), choose `firmware.ota`, upload.
5. The node checks the package header (board, size), writes the image to the free slot, checks the SHA-256 and reboots. A wrong file gets an error on the page with the reason; the access point stays on for a new try.
6. The new image must run 60 s without problems: pass the self-test, get a sensor frame, send a radio frame, and have no sensor or radio fault at the end. Only then it is confirmed. If not (or if it crashes, or the power goes off in these 60 s), the node goes back to the old image and writes an ERROR with the failed git hash to the log.
7. Check the result with `version`: the `ota` line shows `verifying`, then `confirmed`, or `rolled back (failed <git>)` in the old image.

The access point turns off after 5 min without an upload. While a new image is in its 60 s check, `ota ap` is refused: the old image in the other slot is the way back.

## Check the radio without a receiver

- The `dev` log prints every frame in hex, for example `TX REPORT seq=12 17B: 50 01 01 …`.
- Decode a line: `python3 bin/decode.py "50 01 01 29 00 0C 00 00 55 00 56 01 46 0A 00 B4 F8"`.
- With an RTL-SDR and SDR++ at 868.3 MHz you see a ~250 kHz burst for every frame, and three bursts for an ALERT.

## Known limits

- **Firmware images are not signed.** SHA-256 proves that the image arrived complete, not who made it. Anybody near the open access point during the 5 min window can upload an image.
- **The radio frames have no encryption and no authentication**, see [PROTOCOL.md](PROTOCOL.md#security).
- **No ACK:** the radio link is one way, a lost REPORT is not sent again.
- **Older firmware is accepted** by OTA (no anti-rollback).
- **The radar distance has ±0.35 m accuracy.**

## Code structure

Three layers, dependencies only go down (see [ARCH_GUIDE.md](../ARCH_GUIDE.md)). The details are in [IMPLEMENTATION.md](IMPLEMENTATION.md).

| Path | What it does |
|---|---|
| [src/main.cpp](src/main.cpp) | start-up order, creates the objects and tasks, then deletes its own task |
| `src/app/` | `App` task, the only owner of the device state, and its modules: presence reports, health, OTA verify; `PresenceStats` |
| `src/services/` | console, config, self-test, radio link, OTA, boot info |
| `src/drivers/` | one folder per device class, interface + implementations: `presence/` (LD2410S), `radio/` (SX1276), `storage/` (NVS); battery ADC |
| `src/core/` | log, used by every layer |
| `src/proto/` | radio frame and OTA package formats |
| `bin/` | build scripts (`git_version.py`, `make_ota.py`) and `decode.py` |
| `docs/` | [LD2410S.md](docs/LD2410S.md): how to connect and use the sensor module (datasheet + real tests). Vendor PDFs are local only |

## References

- HLK-LD2410S [user manual V1.2](https://www.tinytronics.nl/product_files/006002_HLK-LD2410S_datasheet.pdf) and [serial communication protocol V1.00](https://www.tinytronics.nl/product_files/006002_HLK-LD2410S%20serial%20communication%20protocol-V1.00.pdf) (Tinytronics)
- [RadioLib](https://github.com/jgromes/RadioLib)
- [ESP-IDF OTA and app rollback](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/system/ota.html)
