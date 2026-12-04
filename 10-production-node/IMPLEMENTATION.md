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
 app/          App (task): event loop, routes events to the modules, settings, commands, calibration
               PresenceReporter · HealthMonitor · OtaVerifier: modules, each owns its state and its timer
               EventBus: the app event queue
               PresenceStats: pure logic, min/max, presence %, no hardware
   ↓
 services/     Console · ConfigStore · SensorSetup · SelfTest · Link · Ota · OtaAp · BootInfo
   ↓
 drivers/      presence/  PresenceSensor ← Ld2410s (UART1, OUT pin)
               radio/     Radio          ← Sx1276Radio (RadioLib, SPI, DIO0)
               storage/   BlobStore      ← NvsStore
               Battery (ADC)
   ↓
 core/         Log: infrastructure, used by every layer

 proto/        packet.{h,cpp}: frame, CRC-16, payload structs
               ota_package.h: firmware.ota header
```

Check with grep: no "report", "alert" or "period" in `drivers/`; no `Serial1`, pin numbers or RadioLib in `app/`.

Drivers have one folder per device class. In a folder, the file named after the role is the interface (`radio/radio.h`), and the file named after the chip or technology is an implementation (`radio/sx1276_radio.h`). All drivers stay in one `namespace drivers`: the folders only sort the files, the class names are unique. Use a nested namespace only when two names really clash.

`core/` is not a service: it knows no domain and no hardware, it only takes text lines. Every layer can use it, and the rule "dependencies only go down" still holds, because `core/` is below the drivers. It is the same place that `esp_log` has in ESP-IDF.

| Module | Layer | Responsibility |
|---|---|---|
| `Ld2410s` | driver | UART1 at 115200, frame parser, sensor commands, own task. Gives frames `{t_ms, present, dist_cm}` and auto threshold progress through callbacks |
| `Sx1276Radio` | driver | RadioLib init, `send(bytes)`, CAD, sleep, version register, DIO0 "TX done" callback |
| `Battery` | driver | ADC on GPIO 35, voltage in mV and level in %, "no battery" detection |
| `NvsStore` | driver | blob get/set per namespace |
| `Log` | core | ring of log records, levels, tags, `log` task as the only writer to `Serial` |
| `Console` | service | reads lines from UART0, command table, dev-only commands behind `#if` |
| `ConfigStore` | service | config blob, limits table, get/set/reset, migrations, `ConfigChanged` event |
| `SensorSetup` | service | brings the module to the wanted params with few writes: `sens/applied` record, `calibrated` flag |
| `SelfTest` | service | POST table, returns the bit mask |
| `Link` | service | builds frames from `proto/`, `SEQ`, CAD and back-off, ALERT repeats, TX timeout, own task |
| `Ota` | service | takes a byte stream: header checks, write to the free slot, SHA-256, switch; at boot: `ota_pending` and rollback detection, confirm / roll back |
| `OtaAp` | service | SoftAP + web server with the upload page, 5 min timeout, feeds `Ota` |
| `BootInfo` | service | reset reason, boot counter, device id |
| `EventBus` | app | owns the event queue, `post()` from other tasks, drop counter. Services get the raw `queue()` |
| `PresenceReporter` | app | `report` timer, `PresenceStats`, REPORT; pause / resume for calibration |
| `HealthMonitor` | app | `check` timer, POST and fault masks, sensor monitoring, HEALTH, ALERTs about faults |
| `PresenceStats` | app | min/max distance, presence time for one period (no motion / static in phase 1) |
| `App` | app | event loop, timers, decisions, OTA verify |

### Tasks

| Task | Prio | Core | Waits on | Owns | TWDT (phase 1) |
|---|---|---|---|---|---|
| `link` | 5 | 1 | `txq` queue and DIO0 notify | radio, `SEQ` | yes |
| `sensor` (in `Ld2410s`) | 4 | 1 | UART1 events (bytes came) | UART1 | yes |
| `app` | 3 | 1 | `events` queue | `DeviceState` | yes |
| `cli_handler` (in `Console`) | 2 | 1 | notify from `Serial.onReceive()` (bytes came on UART0) | UART0 RX | no |
| `ota_ap` (only while the AP is on) | 2 | 1 | `WebServer.handleClient()` + 2 ms delay | web server | no |
| `log_printer` (in `Log`) | 1 | 1 | notify "ring not empty" or "dump" | UART0 TX | no |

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
 [ota_ap] ────────────────── OtaDone ────────────┘

 anybody ─ LOG_x() ─► ring ─► [log] ─► Serial
```

`Event` stays 12 bytes, as in 09:

```cpp
struct Event {
  EventType_t type;
  uint32_t t_ms;   // monotonic time
  int32_t val;     // SensorFrame: present << 16 | dist_cm; SensorCalib: state << 8 | progress
};
```

The queue copies the struct, so a producer does not wait for the consumer and never shares memory with it.

### Device state

The device state is split between the app modules. Each module owns its part. All modules run in the `app` task, so only this task writes the state and no locks are needed. Other tasks get copies through events or read-only snapshots (for example HEALTH payload fields). The modules do not know each other: every link between them is in `App::process()`.

| Owner | State | Why |
|---|---|---|
| `PresenceReporter` | `PresenceStats`, timer on, paused | the current report period; no REPORT during calibration |
| `HealthMonitor` | `lastFrameMs`, `sensorLost` | sensor monitoring; `SENSOR_LOST` / `SENSOR_OK` once, on change |
| `HealthMonitor` | `postMask`, `faultMask`, `lastHealthMs`, TX counters | HEALTH and ALERT |
| `App` | `AppSettings` | the settings now, to see what changed |
| `OtaVerifier` | `pending`, `postOk`, `gotFrame`, `gotTxDone`, verify timer | confirm a new image or roll it back |

### Timers

`app` never wakes up "just in case". There is no 1 Hz tick. Each job has its own FreeRTOS software timer, and the callback only puts an event into the queue.

| Timer | Active when | Does |
|---|---|---|
| `report` (`report_period_s`) | only while somebody is present, and one more period after | `stats.finish()`; sends REPORT if `seenInPeriod`; stops when a full period had no presence and nobody is `presentNow`; a frame older than `sensor_lost_s` → `SENSOR_LOST` |
| `check` (`check_period_s`) | always | sensor alive (a fresh frame within 2 s)? HEALTH when `health_period_min` is due |
| `ota_verify` (60 s, auto reload) | only when the image is `PENDING_VERIFY`, until confirmed | the end of the minimal run time: confirm or roll back. Auto reload: an event dropped on a full queue comes again |

When nobody is present, only `check` runs. This is what makes phase 2 possible: the board can sleep until the nearest active timer.

### What `app` does on each event

| Event | Action |
|---|---|
| `SensorFrame` | `stats.feed(present, dist)`, `lastFrameMs = t`; first presence in a period → start `report`; sensor was lost → `SENSOR_OK` |
| `PresencePin` | log (phase 2: sleep decisions) |
| `report` timer | see [Timers](#timers) |
| `check` timer | see [Timers](#timers) |
| `SensorFrame` / `TxDone` (while verifying) | `OtaVerifier` notes it |
| `ota_verify` timer | all three seen (POST critical OK, frame, TxDone) and no `FAULT_SENSOR_LOST` / `FAULT_RADIO` now → `ota.confirm()`, clear `FAULT_OTA_PENDING`; else `ota.rollback()` (reboot into the old image) |
| `TxDone` / `TxFailed` | counters, `faultMask` radio bit, `gotTxDone` |
| `SensorCalib` | counts as "sensor alive"; `Done` → `sensor.apply(params)` → save `applied` with `calibrated`; `Failed` → log |
| `ConfigChanged` | apply: periods → timers, `tx_power_dbm` → link, sensor params → `sensor.apply()`, `log_level` → log |
| `Cmd` | `self-test` → POST again + HEALTH; `sensor calib` → `sensor.calibrate()` |
| `OtaApStart` (`ota ap [ip]`) | `OtaAp.start(ip)`; refused while a new image waits for its confirm (the other slot is the way back) |
| `OtaDone` | log, reboot. A failed upload has no event: `OtaAp` logs the reason, no ALERT (the user is at the console) |

### Start-up

```
 1. Log.begin()                    ring + log task; from now on everything is logged
 2. NvsStore.begin(), BootInfo.begin()   reset reason, boot_count++, dev_id (NVS, else from the MAC),
                                   ota.checkBoot(): slot state + ota_pending → Normal / Verifying / RolledBack
 3. ConfigStore.load()             read blob, migrate, validate (bad data → defaults + POST bit)
 4. Watchdog, event queue
 5. Drivers begin                  Sx1276Radio.begin() (3 tries), Battery.begin(), Ld2410s.begin() (version, minimal mode)
 6. SelfTest.scan()                post_mask: power · nvs · sensor · radio. Before link.begin(): the radio is still free
 7. Tasks link / app / console
 8. vTaskDelete(nullptr)
 ── app at start: sensor sync (`sens/applied` → `sensor.apply()` if different); HEALTH at once;
    ALERT if a critical POST bit is set; check timer on
```

## Sensor driver

**How the module works is in [docs/LD2410S.md](docs/LD2410S.md):** wiring, frames, every command with real request and ACK bytes, thresholds, auto threshold, known problems and a checklist. It is a summary of the vendor datasheet and of bench tests with the real module; the datasheet is not exact. This section has only what our driver does with it.

### Bench test results (stage 2)

The module was tested with a bench sketch in several rooms: walking, standing still, sitting, leaving the room, with and without working 3D printers. Short results:

- **`farthest gate` must match the room.** With the factory value (12, ~8.4 m) the module looks through the walls and never says "nobody".
- **Auto threshold is required at every new place.** The factory thresholds are below the far gate background. After auto threshold in the empty room the module reports "nobody" about 17 s after the person left. Thresholds and params stay in the module flash, so it is a one-time step per place.
- **No motion / static information.** `state` 2 and 3 are both just "somebody"; `state 3` did not come in 2 minutes of standing still. The module reports only **that something is there and the distance to the nearest target**.
- **Not only people.** Moving machines (3D printers at 1–1.5 m) are "somebody" too, also after auto threshold with them working. The module must be pointed away from them.
- The distance is the **nearest** target, smoothed, and updated only every ~2 s (frames come at 4 Hz).
- The datasheet is wrong in some places (version ACK layout, output mode value). Config mode closes ~3 s after the last command.

### Rules for our driver

- **One parser** (byte state machine) for all frame types. The frame end comes from the length, never from a byte value.
- **A command = enable config → command(s) → end config**, each one less than 3 s after the previous one. Wait for the ACK with `cmd | 0x0100` from the parser, with a timeout. A report frame before the ACK breaks nothing.
- **At least 1 s between `end config` (or power-on) and the next `enable config`.** With a shorter gap the module answers the next command only after it gets one more frame. `enterConfig()` waits for the rest of this gap itself.
- **Check the ACK `cmd` word.** `0x01FF` as the answer to another command = config mode was closed: enter again and repeat once.
- **Version** = the last 6 bytes of the version ACK. Read it at start and log it.
- **Output mode:** set minimal at start (auto threshold also returns the module to minimal). Energy per gate is not needed.
- **Settings from our config:** farthest gate (`0x05`), unmanned delay (`0x06`), status rate (`0x02`). They are written only when they differ from the last written values, see [Settings sync](#settings-sync-with-the-module).
- **Auto threshold** is an installation step: enable config → `0x0009` → end config at once, then progress frames (type `0x03`) until 100. Nobody in the room for the scan time.
- **A silent module is a fault**, also when it has power (seen after a wrong auto threshold sequence). `SENSOR_LOST` covers it.
- No busy waits: the task blocks on UART1 events and timeouts.
- Hardware: 10 kΩ pull-up on GPIO 36 (sensor TX), see [README](README.md#wiring).

The library `phuongnamzz/HLK-LD2410S` was a useful reference, but it is not used: `begin()` writes hard-coded settings every time (farthest gate 1, about 1 m), commands read fixed-size ACKs with busy waits, and `isMotionDetected()` really means "somebody is present".

### Presence only

The bench tests showed that the module gives no motion / static information (see above). So the node reports **presence only**: `PresenceStats` collects min/max distance and presence time. Motion / static is not part of this project.

### Settings sync with the module

The module keeps its params and thresholds in its own flash. Writing them at every start is not needed and wears that flash. So the node remembers what it wrote:

- NVS namespace `sens`, key `applied`: one blob `{max_gate, delay_s, rate_dhz, fw_major, fw_minor, fw_patch}`. These are the values written to the module last time, and the module firmware version they were written to.
- The `SensorSetup` service owns this record. `app` only decides when: at start, after `ConfigChanged` with new sensor params, after auto threshold `Done`. It calls `sensorSetup.apply(params)` from its own task.
- `SensorSetup` compares the params with `applied`. Different (or no record, or another module firmware version) → `sensor.apply(params)` → on success save the new `applied`. Same → nothing is written.
- The wanted params are config fields (`ConfigStore`). `applied` is not config: it is a cache of what the module has. Nobody edits it, `config get` does not show it.
- `apply()` writes the params and reads them back (`0x0071`). The record is saved only when the read-back values are equal.
- `config reset` does not clear `applied`: the next start compares and writes what changed.
- Limit: a new module with the same firmware version and the same values in our record is not detected. `sensor calib` (or any change of a sensor setting) writes everything again.

### Calibration (`sensor calib`)

Auto threshold of the module is needed at every new place, so `sensor calib` is in dev **and** prod.

1. `console` → `Cmd` event → `app` → `sensor.calibrate(scan_s)` (scan time 120 s).
2. Driver: enable config → `0x0009` (trigger factor 2, hold factor 1, scan time) → end config at once.
3. Progress frames (type `0x03`) come in work mode. The driver logs INFO every 10 % and calls the `onCalib` callback (`Running`) for each frame. `app` counts them as "sensor alive" (no `SENSOR_LOST` during calibration).
4. Progress 100 → the driver logs the result and calls `onCalib` (`Done`). `app` writes the params again with `sensor.apply()` (auto threshold sets the module to minimal output, and a full write keeps everything known) and saves `applied` with a `calibrated` flag. The driver does not do this itself: the callback runs in the sensor task, and a command from that task waits for an ACK that only the same task can deliver (deadlock).
5. No progress for 10 s or no 100 after scan time + 30 s → ERROR in the log and `onCalib` (`Failed`). The console answer is already sent by then, so the result is only in the log.
6. During calibration `app` sends no REPORT: the module gives no presence frames.

The console answers at once (`OK calibration started, leave the room for 2 min`); the progress and the result are in the log.

### Sensor monitoring

The sensor sends frames all the time, also when nobody is there. No fresh frame for `sensor_lost_s` → `faultMask` bit 0, ALERT `SENSOR_LOST`. Frames again → ALERT `SENSOR_OK`.

The check runs on the `report` timer (while somebody is present) and on the `check` timer (always). The delay is ≤ `report_period_s` or ≤ `check_period_s`. This covers task item 5B: a sensor disconnected at runtime, not only at boot.

## Log

`core::Log` has only static members: there is one log for the whole firmware.

- A record is `{t_ms, lvl, tag[16], text[64]}`. The text is formatted at the call (`vsnprintf`), a longer text is cut. The ring has 64 records and lives in RAM.
- `_head` and `_printed` count up forever, the slot is `pos % RING_SIZE`. A short critical section (`portMUX`) protects them and the slot copy.
- Levels: `0 off`, `1 ERROR`, `2 WARN`, `3 INFO`, `4 DEBUG`, `5 TRACE`. One more internal level, `Out`, is for console answers (see below).
- Tags: `app`, `report`, `health`, `sens`, `link`, `cfg`, `post`, `ota`, `boot`, `console`, `main`, `log`.
- **No logging from an ISR.** `vwrite()` returns at once in an ISR. An ISR only gives an event to a queue.
- The `log_printer` task is the only writer to `Serial`. `Serial.setTxBufferSize()` is called before `begin()`, so a write does not wait for the 128-byte hardware FIFO.

### Two levels: compile and runtime

| Flag | When | What it does | dev / prod |
|---|---|---|---|
| `LOG_COMPILE_LEVEL` | build time | a `LOG_x()` above it is not compiled (`do {} while (0)`): no format string in flash, no call | 5 / 3 |
| `LOG_DEFAULT_LEVEL` | start-up | runtime filter after `Log::begin()`; can change without a new image | 4 / 2 |

- The compile level is the upper limit. A runtime level above it does nothing: `DEBUG` and `TRACE` are not in the prod image at all (slide 23: "otherwise they switch on by themselves one day").
- The runtime level changes with `log level <n>` (dev). From stage 4 it is `config set log_level`.

### Console answers

- `Log::out()` puts a record with level `Out` into the same ring. It is never filtered and is printed without a prefix, so answers work in the prod build too.
- `log dump [n]` prints the last `n` log records, oldest first. `Out` records are skipped and not counted, so `log dump 5` gives 5 log records also after console commands.

### Lost records

- When the ring is full before the log task printed a record, the oldest one is lost and `_dropped` grows.
- The log task reads `_dropped` together with the next record. If it changed, it prints `[W][log]: N records dropped (total M)` before that record, so the line shows where the gap is. This line is not in the ring.
- `version` shows the total.

## Console

- `Serial.onReceive()` notifies the `cli_handler` task. The task reads all bytes and builds a line in `_line` (95 chars). A longer line is dropped up to the end of the line, with one `ERR line too long`.
- A command table: `{name, handler, help}`. A name can have a space (`log dump`). Dev-only rows are inside `#if BUILD_DEV`, so they do not exist in the prod image.
- All answers go through `Log::out()`. The console never writes to `Serial`.
- A handler does not touch the device state. It calls a service (for example `ConfigStore.set()`), or puts a `Cmd` event into the `app` queue.
- Every command answers: `OK …`, `ERR …` or the data. Silence never means "accepted" (slide 19).

### Arguments

- `dispatch()` finds the command by name (whole words only: `help`, not `helpme`).
- The rest of the line is split by `strtok_r` on spaces and tabs into `char *argv[MAX_ARGS]` (`MAX_ARGS` = 4). `strtok_r` writes `'\0'` into `_line`, so `argv` points into `_line`. There are no copies.
- `_line` is a class member and `reset()` runs only after the handler, so the pointers are valid during the whole handler call.
- More than `MAX_ARGS` arguments → `ERR` with the usage line, the handler is not called.
- Handler: `void cmdX(uint8_t argc, char *argv[])`. It checks `argc` and the values itself.
- Numbers: `parseLong()` with `strtol` and `end` / `errno`. `"abc"`, `"12x"` and an overflow are errors (not `0` as with `atoi`). The range check comes before a cast to a smaller type.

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
| `sens` | `applied`: params last written to the sensor, its firmware version, `calibrated` flag (see [Settings sync](#settings-sync-with-the-module)) |

### Load and migrations

```
 load():
   1. cfg = defaults()                       all fields from code
   2. copy min(size, sizeof(cfg)) bytes      old fields in place
      fields with ver > stored → default     again: the copy may have covered them (padding)
   3. for v from stored to CFG_VERSION-1:    migrate(v): empty by default; a real function
                                             only when a field changes meaning or order
   4. validate()                             a field out of range → default + WARN
   5. cfg_version = CFG_VERSION, save()
```

- Rule: **fields are only added at the end** of the struct. Rename or reorder only together with a `migrate_N()`.
- "Just increment the version" is not enough: when the firmware adds a field, the old blob is shorter than the new struct. Copying the whole old struct into the new one gives random values (slide 21).
- New fields get their defaults from the code, never zero from flash.
- The old blob can be longer than its fields: v1 `Config` is 8 bytes, but its fields end at byte 7, the last byte is padding. The v2 field `log_level` sits exactly in that byte. A copy of 8 bytes gives it the padding value (0 = log off), and `validate()` does not see it: 0 is in range. That is why step 2 sets the new fields by the `ver` column, not by the blob size.
- `log_level` from the config replaces the dev command `log level` (removed in stage 7).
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

| Bit | Block | Check | Critical | Quick | On fail |
|---|---|---|---|---|---|
| 0 | power | battery level ≥ 5 %, or "no battery" (USB power) | no | yes | flag only |
| 1 | nvs | config load result `Ok` or `Migrated` | no | no | defaults, `faultMask` bit 2 |
| 2 | sensor | enable config → ACK in 500 ms → end config | yes | yes | ALERT `POST_FAIL`, monitoring goes on |
| 3 | radio | SX1276 version register = `0x12` | yes | no | 3 tries of init, then the node runs without radio |

- `scan()` runs all rows once, in `setup()`. `quickCheck()` runs only the "quick" rows. The other rows keep their result from the boot:
  - nvs: the config is loaded once;
  - radio: after `link.begin()` the radio belongs to the link task. Its state at runtime is `faultMask` bit 1 (TX timeout or driver error).
- A failed block never stops the start-up. It sets a bit and writes an ERROR line.
- The mask goes into the log and into HEALTH. A critical bit (sensor, radio) also sends ALERT `POST_FAIL`.
- `self-test` is a `Cmd` event to `app`: `quickCheck()` → HEALTH (+ ALERT). The same code as at the start.
- The battery driver gives mV and % from one reading (`read()`). POST checks %, HEALTH sends mV. A voltage that is too high (for example a broken divider) shows as 100 %, so POST does not see it. Look at `vbat_mv` in HEALTH.
- The first start with an empty NVS sets the nvs bit once: `load()` cannot tell "no blob yet" from "bad blob".
- Dev command `post fail <bit>` forces one block to fail until the next reboot (RAM only). It then runs as `self-test`, so the whole path is tested: mask → HEALTH → ALERT.

## Radio link

The frame format is in [PROTOCOL.md](PROTOCOL.md). The `link` task:

- builds the frame with `proto/packet` and adds `SEQ` (reserved in NVS in blocks of 256, so it goes on after a reboot);
- does CAD before TX, with a random back-off;
- waits for DIO0 "TX done" with a timeout of 2 × time on air;
- sends each ALERT 3 times with the same `SEQ`;
- puts the radio to `sleep()` after each frame;
- in the dev build, writes the frame as hex to the log.

The PHY settings (frequency, SF, BW, sync word) come from `config.h` and go to the driver constructor. They never change at runtime. A later change on the node (for example when the channel is busy) will be "save the new values, reboot", not a re-init at runtime: no hand-over between tasks, no half-applied state, less code. On boot, a saved PHY that fails `begin()` must fall back to the `config.h` values (POST radio bit). They are not changed over the radio: the link is one way, a wrong frequency set from far away cannot be fixed without a cable. `tx_power_dbm` is runtime config.

There is no runtime air time budget. The 1 % duty cycle holds by design: the config limits (`report_period_s` ≥ 10, `health_period_min` ≥ 1) and the ALERT rate limit keep the worst case at about 0.8 % with SF7/BW250 (the calculation is in PROTOCOL.md, section 7). A change of the PHY or of these limits needs a new calculation (PROTOCOL.md, section 7).

## OTA

### Package

A post-build script (`bin/make_ota.py`) makes `firmware.ota` = header + `firmware.bin`:

```
 off  size  field
 0    6     MAGIC    "PRSOTA"
 6    1     HDR_VER  1
 7    1     reserved
 8    16    HW_ID    "TTGO-LORA32-V21" (zero padded)
 24   16    FW_VER   FW_VERSION without "-g<hash>": "v0.1.0-28-dirty" (zero padded)
 40   4     GIT      first 8 hex chars of the git hash, u32 LE
 44   4     SIZE     image size, u32 LE
 48   32    SHA256   of the image
 80   …     IMAGE
```

`HW_ID` comes from `OTA_HW_ID` in `include/config.h`. The script prints the header bytes after each build.

### Service and transport

`Ota` takes a byte stream and does not know where it comes from:

1. Read the header. Check `MAGIC`, `HDR_VER`, `HW_ID`, `SIZE` ≤ slot size. Any fail → `ERR` and **the slot is not touched**.
2. `esp_ota_begin()` on the free slot, write the image, count SHA-256 on the fly.
3. SHA-256 matches and `esp_ota_end()` is OK → save `ota_pending = new git` in NVS.
4. `esp_ota_set_boot_partition()` (fail → clear `ota_pending`), reboot.

The record is saved before the switch: then a lost save cannot hide a rollback.

`OtaAp` is the first transport: `ota ap [ip]` starts a SoftAP `PRS-<serial>-OTA` without a password, `WiFi.softAPConfig(ip, ip, 255.255.255.0)`, and a `WebServer` with one page. The HTML page is a string constant in the firmware, not a file system: app OTA writes only the app slot, so a page in a file system would drift away from the code that serves it. No captive portal. The AP turns off after 5 min without an upload.

A UART transport can be added later with no change in `Ota`.

### Confirm or roll back

- `bool verifyRollbackLater() { return true; }` stops the Arduino core from marking the image valid at start.
- 60 s (`OTA_VERIFY_MS`) is the minimal run time of a new image, not a deadline: the decision is made only at the end of it, by the `ota_verify` timer. ESP-IDF has no such timer: the bootloader only rolls back when a pending image reboots.
- At the end: POST critical blocks OK, a sensor frame came, a `TxDone` came, and no sensor / radio fault now → `esp_ota_mark_app_valid_cancel_rollback()`. Else → `esp_ota_mark_app_invalid_rollback_and_reboot()`.
- A crash or a hang in the window reboots the pending image, and the bootloader rolls back.
- A power loss in the window rolls back a good image too. This is the price of the minimal run time; an update is done at the console, so it is accepted.
- A hang without a reboot never rolls back. The task watchdog turns a hang into a reboot, and the reboot into a rollback.
- `Verifying` comes from the slot state (`PENDING_VERIFY`) alone.
- After a rollback, the old image sees `ota_pending` and an invalid slot (`esp_ota_get_last_invalid_partition()`) → ERROR in the log with the git from the record, clear `ota_pending`. No ALERT: an update is done at the serial console. `ota_pending` without an invalid slot (a lost clear, a USB flash) → clear.
- Why NVS and not the slot state alone: the slot stays invalid until the next update (every boot would report it again), and it does not hold our git hash.
- Why NVS and not `RTC_NOINIT_ATTR`: RTC memory is lost on a power loss in the verify window, and its address can differ between two builds.
- An image flashed over USB is not `PENDING_VERIFY`, so `mark_valid` does nothing for it.

Checked in the installed framework: `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, and `initArduino()` calls the weak hooks `verifyRollbackLater()` and `verifyOta()`.

### Partitions

`board_build.partitions = ota_nofs_4MB.csv`: two app slots of 1.94 MB and a coredump partition, no file system. Wi-Fi, web server, RadioLib and our code take about 1.1–1.3 MB, which is too close to the 1.25 MB slot of `default.csv`. The partition table can only be changed over the cable.

## Build

| | `dev` | `prod` |
|---|---|---|
| Env name | `ttgo-lora32-dev` (default) | `ttgo-lora32-prod` |
| `build_type` | debug | release |
| `BUILD_DEV` (in `version.h`, from `build_type`) | 1 | 0 |
| `LOG_COMPILE_LEVEL` / `LOG_DEFAULT_LEVEL` | 5 TRACE / 4 DEBUG | 3 INFO / 2 WARN |
| TX hex in the log | yes | no |
| Test commands | yes | not compiled |
| Dirty tree | `-dirty` suffix | interactive: ask `[y/N]`; not interactive: error unless `ALLOW_DIRTY=1` |

Common settings: `board = ttgo-lora32-v21`, `board_build.f_cpu = 80000000L`, `board_build.partitions = ota_nofs_4MB.csv`, `lib_deps = jgromes/RadioLib`.

The HLK-LD2410S library is still in `lib_deps` for now. It goes away with our own driver (stage 2).

`bin/git_version.py` (pre script) writes `include/version.h`. Nobody writes the version by hand. The file is in `.gitignore`.

| Define | Value |
|---|---|
| `FW_VERSION` | `git describe --tags --always --dirty`, for example `v0.1.0-20-gaa10412-dirty` |
| `GIT_HASH` | `git rev-parse --short HEAD` |
| `BUILD_TIME` | local time of the build, `YYYY-MM-DD HH:MM:SS` |
| `BUILD_ENV` | the PlatformIO env name |
| `BUILD_DEV` | `0` when `build_type = release`, else `1` |

- The file is written only when its content changed, so a build without changes stays incremental. The content changes when you switch between `dev` and `prod`, so this causes a full rebuild.
- `bin/make_ota.py` reads `FW_VERSION` and `GIT_HASH` from this file, so the package always matches the image. `GIT` is counted like `BootInfo::fwGit()`.
- "Dirty" means changes in this project folder only (`git status --porcelain -- .`).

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
| PHY fixed until a reboot; a change = save + reboot (later) | re-init at runtime; config over the radio | less code, no half-applied state; a wrong remote change cannot be undone |
| `SEQ` saved in NVS in blocks of 256 | `SEQ` from 0 after a reboot; a write per frame | dedup by `(SRC, SEQ)` stays correct in a boot loop; one flash write per 256 frames |
| OTA over a SoftAP page | ArduinoOTA, HTTP pull, BLE, LoRa | no variable IP, no Wi-Fi credentials, Wi-Fi on only for minutes |
| HTML page in the firmware | a file system | OTA does not update the file system |
| `ota_nofs_4MB.csv` | `default.csv` | room for Wi-Fi in both slots |

## Development plan

Each stage ends with a check on the board.

| # | Stage | Check |
|---|---|---|
| 0 ✅ | `platformio.ini` (`dev`/`prod`, partitions, 80 MHz) · `bin/git_version.py` · `include/config.h` · `main.cpp` without `loop` | both envs build; the start-up log shows the version with the hash; a dirty `prod` build asks |
| 1 ✅ | `Log` (ring, levels) + `Console` + `help`, `version`, `log dump`, `log level` | levels filter; `version` shows hash, uptime, reset reason (as a number until `BootInfo`) |
| 2 | **Sensor bench test** ✅ (results in [Sensor driver](#bench-test-results-stage-2), guide in [docs/LD2410S.md](docs/LD2410S.md)) → `Ld2410s` driver (parser, commands, firmware version, `apply()` with read-back, `calibrate()`) + `sensor raw`, `sensor calib` | frames come; the sensor version is in the log; params written and read back; `sensor calib` runs to 100 % |
| 3 | `App` + `PresenceStats` + `report` timer + TWDT | every 10 s the log shows a REPORT (no radio yet) with min/max distance and presence time |
| 4 ✅ | `ConfigStore` v1: get/set/reset, limits, blob in NVS | `ERR` out of range; values survive a reboot; **5A:** power off during `config set` → the old value |
| 5 ✅ | `Sx1276Radio` + `Link` + `proto/packet` + `bin/decode.py` | the hex in the log and the `decode.py` output agree; SEQ goes on after a reboot; `tx_power_dbm` applied; a burst in the SDR every 10 s (**not checked yet**) |
| 6 ✅ | `SelfTest` + `BootInfo` + HEALTH + `check` timer + `SENSOR_LOST`; `App` split into `PresenceReporter` + `HealthMonitor` + `EventBus` | POST mask in the log and in HEALTH; **5B:** sensor disconnected → ALERT over the radio. Open: USB without a battery reads 4.1–4.3 V, so "no battery" is not detected (shows as 95–100 %), see `AdcBattery` |
| 7 ✅ | Config v2 (`log_level` + sensor fields at the end) + migration | `config ver 1` → reboot → `cfg migrated 1 -> 2`, old values in place |
| 8 ✅ | `bin/make_ota.py` + `Ota` + `OtaAp` + `OtaVerifier` (verify/rollback) | update through the page, confirmed after 60 s of run time; a broken image on purpose (sensor unplugged) → rollback after 60 s + ERROR in the log after the reboot. Found on the board: `verifyRollbackLater()` needs `extern "C"`, else the weak core hook stays and marks every image valid at start |
| 9 | Documents: real hex in PROTOCOL.md, measured current in README.md | — |
| — | Phase 2: light sleep, watchdog supervisor | later |

The sensor test was at stage 2 on purpose: what the module really reports changes `PresenceStats`. The answer: presence and distance only, no motion / static (see [Presence only](#presence-only)).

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
