# Implementation

This document is for the person who writes or changes the firmware. It describes the architecture, the decisions and why they were made, and the development plan step by step. What the device does and how to use it is in [README.md](README.md). The radio frames are in [PROTOCOL.md](PROTOCOL.md).

## Task coverage

| Task item | Where |
|---|---|
| 1. `version` with a build hash from build flags | [Build](#build), [Console](#console) |
| 1. Ring log with levels | [Log](#log) |
| 2. `config get/set/reset`, limits, NVS, `cfg_version`, a migration | [Config](#config) |
| 3. POST, 4 blocks, bit mask to log and telemetry | [Self-test](#self-test-post) |
| 4. Protocol spec, 7 sections | [PROTOCOL.md](PROTOCOL.md) |
| 5A. Power off while the config is saved | [Config](#config), stage 4 |
| 5B. Sensor disconnected → radio alert | [Sensor monitoring](#sensor-monitoring), stage 6 |
| Extra: OTA with rollback | [OTA](#ota) |

## Architecture

The same style as [09-watchdog](../09-watchdog): three layers, `namespace drivers / services / app`, driver interfaces as abstract classes, one `Event` queue, and `app` as the only owner of the device state. The general rules are in [ARCH_GUIDE.md](../ARCH_GUIDE.md).

### Layers

```
 app/          App (task): the only owner of DeviceState
               PresenceStats: pure logic, min/max, motion/static, presence %, no hardware
   ↓
 services/     Console · ConfigStore · SelfTest · Link · Ota · OtaAp · BootInfo
   ↓
 drivers/      PresenceSensor ← Ld2410s (UART1, OUT pin)
               Radio          ← Sx1276Radio (RadioLib, SPI, DIO0)
               Battery (ADC) · NvsStore
   ↓
 core/         Log: infrastructure, used by every layer

 proto/        packet.{h,cpp}: frame, CRC-16, payload structs
               ota_package.h: firmware.ota header
```

Check with grep: no "report", "alert" or "period" in `drivers/`; no `Serial1`, pin numbers or RadioLib in `app/`.

`core/` is not a service: it knows no domain and no hardware, it only takes text lines. Every layer can use it, and the rule "dependencies only go down" still holds, because `core/` is below the drivers. It is the same place that `esp_log` has in ESP-IDF.

| Module | Layer | Responsibility |
|---|---|---|
| `Ld2410s` | driver | UART1 at 115200, frame parser, sensor commands, own task. Gives frames `{t_ms, state, dist_cm}` through a callback |
| `Sx1276Radio` | driver | RadioLib init, `send(bytes)`, CAD, sleep, version register, DIO0 "TX done" callback |
| `Battery` | driver | ADC on GPIO 35, voltage in mV, "no battery" detection |
| `NvsStore` | driver | blob get/set per namespace |
| `Log` | core | ring of log records, levels, tags, `log` task as the only writer to `Serial` |
| `Console` | service | reads lines from UART0, command table, dev-only commands behind `#if` |
| `ConfigStore` | service | config blob, limits table, get/set/reset, migrations, `ConfigChanged` event |
| `SelfTest` | service | POST table, returns the bit mask |
| `Link` | service | builds frames from `proto/`, `SEQ`, air time budget, CAD and back-off, ALERT repeats, TX timeout, own task |
| `Ota` | service | takes a byte stream: header checks, write to the free slot, SHA-256, switch |
| `OtaAp` | service | SoftAP + web server with the upload page, 5 min timeout, feeds `Ota` |
| `BootInfo` | service | reset reason, boot counter, `ota_pending` and rollback detection |
| `PresenceStats` | app | min/max distance, motion/static flags, presence time for one period |
| `App` | app | event loop, timers, decisions, OTA verify |

### Tasks

| Task | Prio | Core | Waits on | Owns | TWDT (phase 1) |
|---|---|---|---|---|---|
| `link` | 5 | 1 | `txq` queue and DIO0 notify | radio, `SEQ` | yes |
| `sensor` (in `Ld2410s`) | 4 | 1 | UART1 events (bytes came) | UART1 | yes |
| `app` | 3 | 1 | `events` queue | `DeviceState` | yes |
| `console` | 2 | 1 | a line from UART0 RX | UART0 RX | no |
| `ota_ap` (only while the AP is on) | 2 | 1 | `WebServer.handleClient()` + 2 ms delay | web server | no |
| `log` | 1 | 1 | notify "ring not empty" | UART0 TX | no |

- The Wi-Fi stack runs on core 0. Our tasks run on core 1, as in 09.
- The radio has the highest priority: the CAD window, the TX timeout and DIO0 handling have the tightest timing. Sensor bytes wait safely in the UART driver RX buffer: at 2 Hz × 5 bytes there are minutes of margin.
- Stack sizes are a first guess. Measure them with `uxTaskGetStackHighWaterMark()` and fix them (the same TODO as in 09).
- `setup()` creates everything and ends with `vTaskDelete(nullptr)`. The Arduino `loopTask` is gone and its 8 KB stack is free. `loop()` stays empty.

### Events and data flow

```
 LD2410S ─UART─► [sensor] ─ SensorFrame (2 Hz) ──┐
 OUT 34 ─ISR──────────────── PresencePin ────────┤
 timers report / check / ota_verify ─────────────┤        ┌──► txq ──► [link] ─► SX1276
 [link] ──────────────────── TxDone / TxFailed ──┼► events ► [app] ─┤
 ConfigStore.set() ───────── ConfigChanged ──────┤        ├──► sensor.apply(params)
 [console] ───────────────── Cmd ────────────────┤        └──► Ota / OtaAp
 [ota_ap] ────────────────── OtaDone / OtaFailed ┘

 anybody ─ LOG_x() ─► ring ─► [log] ─► Serial
```

`Event` stays 12 bytes, as in 09:

```cpp
struct Event {
  EventType_t type;
  uint32_t t_ms;   // monotonic time
  int32_t val;     // SensorFrame: state << 16 | dist_cm
};
```

The queue copies the struct, so a producer does not wait for the consumer and never shares memory with it.

### Device state

`DeviceState` lives inside `App`. Only the `app` task writes it. Other tasks get copies through events or read-only snapshots (for example HEALTH payload fields).

| Field | Why |
|---|---|
| `stats` (`PresenceStats`) | the current report period |
| `lastFrameMs` | sensor monitoring |
| `sensorLost` | to send `SENSOR_LOST` / `SENSOR_OK` once, on change |
| `postMask`, `faultMask` | HEALTH and ALERT |
| `pendingVerify`, `gotFrame`, `gotTxDone` | OTA verify |
| `lastHealthMs` | when HEALTH is due |

### Timers

`app` never wakes up "just in case". There is no 1 Hz tick. Each job has its own FreeRTOS software timer, and the callback only puts an event into the queue.

| Timer | Active when | Does |
|---|---|---|
| `report` (`report_period_s`) | only while somebody is present, and one more period after | sends REPORT if `stats.any()`, resets `stats`; stops when a full period had no presence; a frame older than `sensor_lost_s` → `SENSOR_LOST` |
| `check` (`check_period_s`) | always | sensor alive (a fresh frame within 2 s)? HEALTH when `health_period_min` is due |
| `ota_verify` (60 s, one shot) | only when the image is `PENDING_VERIFY` | deadline for `mark_valid`, else roll back |

When nobody is present, only `check` runs. This is what makes phase 2 possible: the board can sleep until the nearest active timer.

### What `app` does on each event

| Event | Action |
|---|---|
| `SensorFrame` | `stats.feed(state, dist)`, `lastFrameMs = t`; first presence in a period → start `report`; sensor was lost → `SENSOR_OK` |
| `PresencePin` | log (phase 2: sleep decisions) |
| `report` timer | see [Timers](#timers) |
| `check` timer | see [Timers](#timers) |
| `ota_verify` timer | not valid yet → `esp_ota_mark_app_invalid_rollback_and_reboot()` |
| `TxDone` / `TxFailed` | counters, `faultMask` radio bit, `gotTxDone` |
| `ConfigChanged` | apply: periods → timers, `tx_power_dbm` → link, sensor params → `sensor.apply()`, `log_level` → log |
| `Cmd` | `self-test` → POST again + HEALTH; `ota ap [ip]` → `OtaAp.start(ip)` |
| `OtaDone` / `OtaFailed` | log; `OtaDone` → reboot |

### Start-up

```
 1. Log.begin()                    ring + log task; from now on everything is logged
 2. BootInfo.begin()               reset reason, boot_count++ (RTC + NVS), ota_pending → maybe OTA_ROLLBACK
 3. ConfigStore.load()             read blob, migrate, validate (bad data → defaults + POST bit)
 4. Drivers begin                  Ld2410s.begin(params), Sx1276Radio.begin(), Battery.begin()
 5. SelfTest.run()                 post_mask: power · nvs · sensor · radio
 6. Queues, tasks app / link / console, watchdog
 7. vTaskDelete(nullptr)
 ── app at start: HEALTH at once; ALERT if POST failed or after a rollback; start timers
```

## Sensor driver

The protocol is from the Hi-Link documents (see [README](README.md#references)). Where the user manual V1.2 and the protocol V1.00 differ, V1.00 wins.

**Frames from the sensor:**

| Format | Bytes |
|---|---|
| Minimal (factory default) | `6E` `state u8` `dist_cm u16` `62` |
| Standard (type `0x01`) | `F4 F3 F2 F1` `len u16` `01` `state u8` `dist_cm u16` `2 B reserved` `64 B energy per gate` `F8 F7 F6 F5` |
| Auto threshold progress (type `0x03`) | `F4 F3 F2 F1` `len u16` `03` `progress u16` `F8 F7 F6 F5` |
| Command ACK | `FD FC FB FA` `len u16` `cmd \| 0x0100` `status u16` `value …` `04 03 02 01` |

`state`: `0`/`1` = nobody, `2`/`3` = somebody. The documents do not say what the difference between 2 and 3 is. Stage 2 finds it by test.

**Rules for the driver:**

- **One parser** (byte state machine) for all four frame types. It uses the `len` field, never a fixed size. The two documents give different ACK layouts for the same command, so a fixed size breaks.
- A command sends its frame and **waits for the ACK with `cmd | 0x0100` from the parser**, with a timeout. A report frame that comes before the ACK does not break anything.
- Commands work only in config mode: enable config (`0x00FF`) → commands → end config (`0x00FE`).
- Settings come from our config: farthest gate (`0x05`), unmanned delay (`0x06`), status and distance report rate (`0x02`, `0x0C`). `apply()` writes them at start and after `config set`.
- At start the driver reads the sensor firmware version (`0x0000`) and logs it. The threshold commands differ between sensor firmware versions.
- No busy waits: the task blocks on UART1 events and timeouts.

The library `phuongnamzz/HLK-LD2410S` is a useful reference, but it is not used: `begin()` writes hard-coded settings every time (farthest gate 1, about 1 m), commands read fixed-size ACKs with busy waits, and `isMotionDetected()` really means "somebody is present".

### Static detection

Decided after stage 2:

- If `state` 2 and 3 separate motion and rest, `PresenceStats` uses it directly.
- If not, `PresenceStats` decides by itself: somebody is present and the distance stays inside one gate (±0.35 m) for `N` seconds → static.
- Last option: standard mode (energy per gate) and our own analysis. Only if the first two are not good enough.

### Sensor monitoring

The sensor sends frames all the time, also when nobody is there. No fresh frame for `sensor_lost_s` → `faultMask` bit 0, ALERT `SENSOR_LOST`. Frames again → ALERT `SENSOR_OK`.

The check runs on the `report` timer (while somebody is present) and on the `check` timer (always). The delay is ≤ `report_period_s` or ≤ `check_period_s`. This covers task item 5B: a sensor disconnected at runtime, not only at boot.

## Log

- A record is `{t_ms, lvl, tag, text[64]}`. The text is formatted at the call (`vsnprintf`). The ring lives in RAM.
- Levels: `0 off`, `1 ERROR`, `2 WARN`, `3 INFO`, `4 DEBUG`, `5 TRACE`. Runtime level = `log_level` from config.
- Compile-time cut: the prod build does not compile `DEBUG` and `TRACE` at all (slide 23: "otherwise they switch on by themselves one day").
- Tags: `app`, `sens`, `link`, `cfg`, `post`, `ota`, `boot`, `con`.
- **No logging from an ISR.** An ISR only gives an event to a queue.
- The `log` task is the only writer to `Serial`. `Serial.setTxBufferSize()` is called before `begin()`, so a write does not wait for the 128-byte hardware FIFO.
- Console answers go into the same output stream without the level filter, so they work in the prod build too.
- `log dump [n]` prints the last `n` records from the ring.

## Console

- The `console` task reads lines from UART0. A command table: `{name, handler, help, devOnly}`. Dev-only rows are inside `#if BUILD_DEV`, so they do not exist in the prod image.
- A handler does not touch the device state. It calls a service (for example `ConfigStore.set()`), or puts a `Cmd` event into the `app` queue.
- Every command answers. Silence never means "accepted" (slide 19).

## Config

### Storage

One blob, one NVS key, namespace `cfg`:

```
 [cfg_version u16][size u16][payload …]
```

NVS survives a power loss inside **one** write: after a reboot there is the old value or the new value, never half of it. That is why the config is one blob and not a key per field: separate keys could give a mix of old and new fields after a power loss (task item 5A).

Other namespaces, not touched by `config reset`:

| Namespace | Keys |
|---|---|
| `ident` | `dev_id` (the `SRC` in frames) |
| `boot` | `boot_count`, `ota_pending` |

### Load and migrations

```
 load():
   1. cfg = defaults()                       all fields from code
   2. copy min(size, sizeof(cfg)) bytes      old fields in place, new fields keep defaults
   3. for v from stored to CFG_VERSION-1:    migrate(v): empty by default; a real function
                                             only when a field changes meaning or order
   4. validate()                             a field out of range → default + WARN
   5. cfg_version = CFG_VERSION, save()
```

- Rule: **fields are only added at the end** of the struct. Rename or reorder only together with a `migrate_N()`.
- "Just increment the version" is not enough: when the firmware adds a field, the old blob is shorter than the new struct. Copying the whole old struct into the new one gives random values (slide 21).
- New fields get their defaults from the code, never zero from flash.
- Test without code changes: dev command `config ver <n>` writes another `cfg_version`. Reboot → `cfg migrated 1 -> 2` in the log.

### Fields

| Field | cfg v | Limits | Default | Applied |
|---|---|---|---|---|
| `report_period_s` | 1 | 10..3600 | 10 | at once |
| `check_period_s` | 1 | 60..600 | 60 | at once |
| `health_period_min` | 1 | 1..1440 | 15 | at once |
| `tx_power_dbm` | 1 | 2..14 | 14 | at once |
| `log_level` | 2 | 0..5 | dev 4 / prod 2 | at once |
| `sensor_lost_s` | 2 | 2..60 | 5 | at once |
| `sensor_max_gate` | 2 | 1..16 | 8 | written to the sensor |
| `sensor_delay_s` | 2 | 10..120 | 10 | written to the sensor |
| `sensor_rate_dhz` | 2 | 5..80 | 20 | written to the sensor |

The limits live in one table next to the struct: `{name, offset, size, min, max, default}`. `config get`, `config set` and `validate()` all use this table.

## Self-test (POST)

A table, not a chain of `if`s (slide 33). Adding a check is one line.

| Bit | Block | Check | Critical | On fail |
|---|---|---|---|---|
| 0 | power | battery voltage in 3.3..4.3 V, or "no battery" (USB power) | no | flag only |
| 1 | nvs | config blob read and valid | no | defaults, `faultMask` bit 2 |
| 2 | sensor | enable config → ACK in 500 ms → end config | yes | ALERT `POST_FAIL`, monitoring goes on |
| 3 | radio | SX1276 version register = `0x12` | yes | 3 tries of init, then the node runs without radio |

- A failed block never stops the start-up. It sets a bit and writes an ERROR line.
- The mask goes into the log, into HEALTH and, if not zero, into ALERT `POST_FAIL`.
- `self-test` runs the table again at any time.
- Dev command `post fail <bit>` forces one block to fail at the next boot, to test the whole path.

## Radio link

The frame format is in [PROTOCOL.md](PROTOCOL.md). The `link` task:

- builds the frame with `proto/packet` and adds `SEQ`;
- checks the air time budget (36 s per sliding hour, from `getTimeOnAir()`);
- does CAD before TX, with a random back-off;
- waits for DIO0 "TX done" with a timeout of 2 × time on air;
- sends each ALERT 3 times with the same `SEQ`;
- puts the radio to `sleep()` after each frame;
- in the dev build, writes the frame as hex to the log.

The PHY settings (frequency, SF, BW, sync word) are **build constants**, not runtime config. The link is one way: a wrong frequency set from far away cannot be fixed without a cable. `tx_power_dbm` is runtime config.

## OTA

### Package

A post-build script (`bin/make_ota.py`) makes `firmware.ota` = header + `firmware.bin`:

```
 off  size  field
 0    6     MAGIC    "PRSOTA"
 6    1     HDR_VER  1
 7    1     reserved
 8    16    HW_ID    "TTGO-LORA32-V21" (zero padded)
 24   16    FW_VER   "0.3.0" (zero padded)
 40   4     GIT      first 8 hex chars of the git hash, u32 LE
 44   4     SIZE     image size, u32 LE
 48   32    SHA256   of the image
 80   …     IMAGE
```

### Service and transport

`Ota` takes a byte stream and does not know where it comes from:

1. Read the header. Check `MAGIC`, `HDR_VER`, `HW_ID`, `SIZE` ≤ slot size. Any fail → `ERR` and **the slot is not touched**.
2. `esp_ota_begin()` on the free slot, write the image, count SHA-256 on the fly.
3. SHA-256 matches and `esp_ota_end()` is OK → `esp_ota_set_boot_partition()`.
4. Save `ota_pending = {new git, old git}` in NVS, reboot.

`OtaAp` is the first transport: `ota ap [ip]` starts a SoftAP `PRS-<serial>-OTA` without a password, `WiFi.softAPConfig(ip, ip, 255.255.255.0)`, and a `WebServer` with one page. The HTML page is a string constant in the firmware, not a file system: app OTA writes only the app slot, so a page in a file system would drift away from the code that serves it. No captive portal. The AP turns off after 5 min without an upload.

A UART transport can be added later with no change in `Ota`.

### Confirm or roll back

- `bool verifyRollbackLater() { return true; }` stops the Arduino core from marking the image valid at start.
- The new image calls `esp_ota_mark_app_valid_cancel_rollback()` only when: POST critical blocks are OK, a sensor frame came, a `TxDone` came.
- The `ota_verify` timer (60 s) rolls back if this does not happen. ESP-IDF has no such timer: the bootloader only rolls back when a pending image reboots.
- A hang without a reboot never rolls back. The task watchdog turns a hang into a reboot, and the reboot into a rollback.
- After a rollback, the old image sees `ota_pending` with another git hash → ALERT `OTA_ROLLBACK`, ERROR in the log, clear `ota_pending`.
- An image flashed over USB is not `PENDING_VERIFY`, so `mark_valid` does nothing for it.

Checked in the installed framework: `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, and `initArduino()` calls the weak hooks `verifyRollbackLater()` and `verifyOta()`.

### Partitions

`board_build.partitions = ota_nofs_4MB.csv`: two app slots of 1.94 MB and a coredump partition, no file system. Wi-Fi, web server, RadioLib and our code take about 1.1–1.3 MB, which is too close to the 1.25 MB slot of `default.csv`. The partition table can only be changed over the cable.

## Build

| | `dev` | `prod` |
|---|---|---|
| `build_type` | debug | release |
| `BUILD_DEV` | 1 | 0 |
| Log compiled / default level | all / DEBUG | INFO and higher / WARN |
| TX hex in the log | yes | no |
| Test commands | yes | not compiled |
| Dirty tree | `-dirty` suffix | interactive: ask `[y/N]`; not interactive: error unless `ALLOW_DIRTY=1` |

Common settings: `board = ttgo-lora32-v21`, `board_build.f_cpu = 80000000L`, `board_build.partitions = ota_nofs_4MB.csv`, `lib_deps = jgromes/RadioLib`.

`bin/git_version.py` (pre script, as in 06-crash-dump) adds `-D FW_VERSION`, `-D FW_GIT_HASH`, `-D FW_GIT_HASH_U32`, `-D FW_BUILD_UTC`. Nobody writes the version by hand.

`bin/make_ota.py` (post script) makes `firmware.ota` next to `firmware.bin`.

**Why 80 MHz:** the load is tiny (a few frames per second), and 80 MHz takes about half the current of 240 MHz. 80 MHz is the lowest speed that keeps the APB bus at 80 MHz (UART, SPI unchanged) and allows Wi-Fi for OTA.

## Power

Radio at one frame per 10 s is a small part of the average current. Most of the battery goes to the CPU that does not sleep, and to the board itself. The LD2410S takes only 45–446 µA.

**Phase 1 (this project):**

- CPU at 80 MHz.
- Every task blocks on a queue or a notify. No polling loops.
- Timers per job, no periodic tick.
- Radio `sleep()` between frames.

**Phase 2 (later):**

- Light sleep when nobody is present. Wake on `OT2` HIGH (GPIO 34) or on the nearest active timer.
- While somebody is present: wake every `sample_interval`, wait for one fresh sensor frame, sleep again; wake on `OT2` LOW. Min/max become sampled (REPORT flag bit 2).
- UART does not receive in light sleep. After a wake-up the parser waits for the next full frame.
- Watchdog: the 1 s feeding timeout is also a wake-up. It changes to a supervisor: a task marks "busy since X" when it takes an event and clears it when done; the `check` timer looks for a task busy longer than Y s and calls `abort()`. A task that waits on an empty queue is not hung.
- Not deep sleep: it loses RAM and restarts FreeRTOS and POST on every wake-up.
- Not automatic light sleep (tickless idle): it breaks UART RX and needs a rebuilt sdkconfig in Arduino (`CONFIG_PM_ENABLE` is off in the precompiled libraries).

## Decisions

| Decision | Instead of | Why |
|---|---|---|
| Own LD2410S driver | the library | hard-coded 1 m range, busy waits, fixed-size ACK reads |
| Sensor frames go to `app` through the queue | a service with a mutex | one owner of the state, no locks |
| Timers per job | a 1 Hz tick | nothing wakes the board without a reason (phase 2) |
| Config as one blob | a key per field | power-loss safety (task 5A) |
| Size-aware migration | only a version number | the old blob is shorter when a field is added |
| Text log records | binary codes + dictionary | simpler; the log is read over USB, not over the radio |
| Own CRC-16 in the frame | only the LoRa CRC | the frame checks itself on any transport and in a log |
| No ACK | ACK + retries | there is no receiver that can answer |
| PHY settings at build time | runtime config | a wrong remote change cannot be undone |
| OTA over a SoftAP page | ArduinoOTA, HTTP pull, BLE, LoRa | no variable IP, no Wi-Fi credentials, Wi-Fi on only for minutes |
| HTML page in the firmware | a file system | OTA does not update the file system |
| `ota_nofs_4MB.csv` | `default.csv` | room for Wi-Fi in both slots |

## Development plan

Each stage ends with a check on the board.

| # | Stage | Check |
|---|---|---|
| 0 | `platformio.ini` (`dev`/`prod`, partitions, 80 MHz) · `bin/git_version.py` · `include/config.h` · `main.cpp` without `loop` | both envs build; the start-up log shows the version with the hash; a dirty `prod` build asks |
| 1 | `Log` (ring, levels) + `Console` + `version`, `log dump` | levels filter; `version` shows hash, uptime, reset reason |
| 2 | **Sensor bench test** (a small sketch) → `Ld2410s` driver (parser, commands, firmware version) + `sensor raw` | the meaning of states 2/3 is known; frames come; the sensor version is in the log |
| 3 | `App` + `PresenceStats` + `report` timer + TWDT | every 10 s the log shows a REPORT (no radio yet) with min/max and motion/static |
| 4 | `ConfigStore` v1: get/set/reset, limits, blob in NVS | `ERR` out of range; values survive a reboot; **5A:** power off during `config set` → the old value |
| 5 | `Sx1276Radio` + `Link` + `proto/packet` + `bin/decode.py` | the hex in the log and the `decode.py` output agree; a burst in the SDR every 10 s |
| 6 | `SelfTest` + `BootInfo` + HEALTH + `check` timer + `SENSOR_LOST` | POST mask in the log and in HEALTH; **5B:** sensor disconnected → ALERT over the radio |
| 7 | Config v2 (sensor fields at the end) + migration | `config ver 1` → reboot → `cfg migrated 1 -> 2`, old values in place |
| 8 | `bin/make_ota.py` + `Ota` + `OtaAp` + verify/rollback | update through the page; a broken image on purpose → rollback in 60 s + ALERT `OTA_ROLLBACK` |
| 9 | Documents: real hex in PROTOCOL.md, measured current in README.md | — |
| — | Phase 2: light sleep, watchdog supervisor | later |

The sensor test is at stage 2 on purpose: the meaning of states 2/3 changes `PresenceStats`, so it must be known early.

### How to test 5A

One NVS write takes a few milliseconds, so it is hard to cut the power exactly inside one `config set` by hand. A dev command makes the window large:

1. `config stress`: saves the config in a loop, with `report_period_s` 30 and 60 one after the other, and logs each save.
2. Cut the power while the loop runs. Do it several times.
3. Power on, `config get`.
4. Expected: `30` or `60` every time, never another value and never defaults. The log shows no `cfg defaults` warning.

### How to test 5B

1. Normal work, HEALTH shows `fault_mask = 0`.
2. Disconnect the sensor TX wire (or its power).
3. Within `report_period_s` (somebody present) or `check_period_s` (nobody): ALERT `SENSOR_LOST` in the log and in the radio hex.
4. Connect it again → ALERT `SENSOR_OK`.
