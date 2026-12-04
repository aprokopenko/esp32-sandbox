# Radio protocol

This document describes the radio frames that the presence node sends. It is for the person who writes a receiver. The protocol version described here is **1**.

The protocol version is not the firmware version. Firmware 0.3.0 can send protocol 1.

## 1. Transport and frame

The node sends **LoRa point-to-point** frames. It does not use LoRaWAN.

| Setting | Value |
|---|---|
| Frequency | 868.3 MHz (EU sub-band 868.0–868.6 MHz, 1 % duty cycle) |
| Bandwidth | 250 kHz |
| Spreading factor | 7 |
| Coding rate | 4/5 |
| Sync word | `0x22` (private network) |
| Preamble | 8 symbols |
| Header | explicit (the PHY sends the length) |
| LoRa CRC | on |
| TX power | 14 dBm |

These settings are fixed in the firmware now. They are never changed over the radio. A later version may let you change them on the node (for example when the channel is busy): save the new values, then reboot. The receiver must use the same settings.

One LoRa packet holds exactly one frame. The LoRa PHY gives the preamble, the sync word and the length. Because of this, the frame has no sync bytes and no length field.

The frame has its own CRC-16 in addition to the LoRa CRC. The frame is self-contained: a hex line from a log can be checked without the radio, and the same frame can go over another transport later.

```
┌───────┬─────┬──────┬─────┬─────┬──────────────┬─────┐
│ MAGIC │ VER │ TYPE │ SRC │ SEQ │ PAYLOAD (N)  │ CRC │
└───────┴─────┴──────┴─────┴─────┴──────────────┴─────┘
   1      1     1      2     2       0..N          2      bytes
```

## 2. Field table

All multi-byte fields are **little-endian**.

| Offset | Size | Field | Type | Description |
|---|---|---|---|---|
| 0 | 1 | `MAGIC` | u8 | always `0x50` (`'P'`). Drop the frame if it is different: it is a foreign LoRa packet with the same sync word |
| 1 | 1 | `VER` | u8 | protocol version, now `1` |
| 2 | 1 | `TYPE` | u8 | message type, see [section 3](#3-message-types-and-payloads) |
| 3 | 2 | `SRC` | u16 | device id. From NVS; if it is not set, the 2 low bytes of the ESP32 MAC |
| 5 | 2 | `SEQ` | u16 | sequence number. +1 for every new frame, wraps from `0xFFFF` to `0x0000`. Goes on after a reboot, with a jump forward of up to 256 (see [section 5](#5-errors-ack-retries-and-timeouts)) |
| 7 | N | `PAYLOAD` | — | depends on `TYPE` |
| 7+N | 2 | `CRC` | u16 | CRC-16/CCITT-FALSE over bytes `0 .. 7+N-1` |

**CRC-16/CCITT-FALSE:** polynomial `0x1021`, initial value `0xFFFF`, no reflection, no final XOR. Check value: the ASCII string `123456789` gives `0x29B1`.

## 3. Message types and payloads

| `TYPE` | Name | When | Payload size |
|---|---|---|---|
| `0x00` | — | invalid, never sent | — |
| `0x01` | `REPORT` | at the end of each report period, **only if somebody was present** in it | 8 |
| `0x02` | `HEALTH` | at start-up (after the self-test) and every `health_period_min` | 18 |
| `0x03` | `ALERT` | at once, when a fault happens or goes away | 5 |
| `0x04–0x7F` | — | reserved for new messages from the node | — |
| `0x80–0xFF` | — | reserved for messages to the node (config, OTA) | — |

### REPORT (`0x01`), 8 bytes

| Offset | Size | Field | Type | Description |
|---|---|---|---|---|
| 0 | 1 | `flags` | u8 | bits 0–1: reserved, 0 · bit 2: values are sampled (sleep between samples) · bits 3–7: 0 |
| 1 | 2 | `dist_min_cm` | u16 | smallest distance in the period, cm |
| 3 | 2 | `dist_max_cm` | u16 | largest distance in the period, cm |
| 5 | 1 | `presence_pct` | u8 | part of the period with presence, 0..100 |
| 6 | 2 | `period_s` | u16 | length of the period, s |

The sensor measures distance in gates of about 0.7 m, with ±0.35 m accuracy. Do not expect centimetre precision.

The sensor reports only "something is there" and the distance to the nearest target: no motion / static information (checked with bench tests, see [docs/LD2410S.md](docs/LD2410S.md#state-values)). Moving machines in the beam also count as presence.

### HEALTH (`0x02`), 18 bytes

| Offset | Size | Field | Type | Description |
|---|---|---|---|---|
| 0 | 4 | `fw_git` | u32 | first 8 hex characters of the firmware git hash |
| 4 | 4 | `uptime_s` | u32 | seconds since the last boot |
| 8 | 2 | `boot_count` | u16 | number of boots since the counter was cleared |
| 10 | 1 | `reset_reason` | u8 | ESP-IDF `esp_reset_reason_t` of the last boot |
| 11 | 2 | `post_mask` | u16 | self-test result at boot, see [bit masks](#bit-masks). `0` = all OK |
| 13 | 2 | `fault_mask` | u16 | faults now, see [bit masks](#bit-masks). `0` = no faults |
| 15 | 2 | `vbat_mv` | u16 | battery voltage, mV. `0` = no battery found |
| 17 | 1 | `cfg_version` | u8 | config layout version in the firmware |

### ALERT (`0x03`), 5 bytes

| Offset | Size | Field | Type | Description |
|---|---|---|---|---|
| 0 | 1 | `code` | u8 | alert code, see below |
| 1 | 4 | `arg` | u32 | depends on the code |

| `code` | Name | `arg` |
|---|---|---|
| `0x01` | `SENSOR_LOST` | seconds since the last sensor frame |
| `0x02` | `SENSOR_OK` | seconds the sensor was lost |
| `0x03` | `POST_FAIL` | `post_mask` |
| `0x04` | — | reserved (was `OTA_ROLLBACK`: an update is done at the serial console, the rollback is in the log there; the receiver sees the old `fw_git` in HEALTH) |
| `0x05` | — | reserved (was `RADIO_BUDGET`: a runtime air time budget may come back later) |

### Bit masks

`post_mask` (self-test at boot):

| Bit | Block | Fail means |
|---|---|---|
| 0 | power | battery voltage out of range |
| 1 | nvs | config could not be read, the node runs on defaults |
| 2 | sensor | no answer from the LD2410S |
| 3 | radio | SX1276 version register is wrong |

`fault_mask` (state now):

| Bit | Fault |
|---|---|
| 0 | sensor lost (no frames) |
| 1 | radio TX error |
| 2 | config defaults in use |
| 3 | new firmware not confirmed yet (OTA verify) |

## 4. Version rules

- **Add a field at the end of a payload:** `VER` stays the same. The receiver reads as many fields as there are bytes and ignores extra bytes at the end.
- **Change the size, order, type or meaning of a field:** `VER` + 1.
- **Add a new `TYPE`:** `VER` stays the same. The receiver ignores types it does not know.
- **Remove a field:** not allowed. Keep it and send 0.
- A receiver must drop frames with a `VER` it does not support.

## 5. Errors, ACK, retries and timeouts

The link is **one way**. The node does not listen for answers, so there is **no ACK**.

| Case | What the node does | What the receiver does |
|---|---|---|
| REPORT or HEALTH lost | nothing, no repeat | sees a gap in `SEQ` |
| ALERT | sends it **3 times with the same `SEQ`**, random pause 1–3 s | drops duplicates by `(SRC, SEQ)` |
| Channel busy | CAD (channel activity detection) before every TX. Busy → random pause 50–200 ms, max 3 tries, then skip this frame | — |
| TX does not finish | no "TX done" from the radio in 2 × time on air → `fault_mask` bit 1, ERROR in the log, radio init again | — |
| Bad frame | — | drop if `MAGIC`, `VER` or `CRC` is wrong |
| Node reboots | `SEQ` goes on from the saved value: it is saved in NVS in blocks of 256, so after a reboot it jumps forward by up to 256 | a `SEQ` gap together with a new `HEALTH` means a reboot, not a loss. `SEQ` never goes back, so duplicates by `(SRC, SEQ)` stay correct after a reboot |

## 6. Example

> This example is calculated by hand. It will be replaced by a real frame from the dev log.

A REPORT from node 41, frame number 12:

```
50 01 01 29 00 0C 00 00 55 00 56 01 46 0A 00 B4 F8
```

| Bytes | Field | Value |
|---|---|---|
| `50` | MAGIC | `'P'` |
| `01` | VER | 1 |
| `01` | TYPE | REPORT |
| `29 00` | SRC | 41 |
| `0C 00` | SEQ | 12 |
| `00` | flags | all 0: continuous values (not sampled) |
| `55 00` | dist_min_cm | 85 cm |
| `56 01` | dist_max_cm | 342 cm |
| `46` | presence_pct | 70 % |
| `0A 00` | period_s | 10 s |
| `B4 F8` | CRC | `0xF8B4` |

More examples for a decoder test:

| Message | Hex |
|---|---|
| HEALTH, git `3f9a1c7e`, uptime 1 day, 3 boots, power-on reset, all OK, no battery, cfg v2 | `50 01 02 29 00 0D 00 7E 1C 9A 3F 80 51 01 00 03 00 01 00 00 00 00 00 00 02 34 A2` |
| ALERT `SENSOR_LOST`, 7 s without frames | `50 01 03 29 00 0E 00 01 07 00 00 00 BB AB` |

`bin/decode.py` decodes a hex line from the log and checks the CRC:

```sh
python3 bin/decode.py "50 01 01 29 00 0C 00 00 55 00 56 01 46 0A 00 B4 F8"
```

## 7. Limits

| Limit | Value |
|---|---|
| Max frame size | 27 bytes (HEALTH). The LoRa limit is 255 bytes |
| Time on air (SF7, BW250) | REPORT 17 B ≈ 26 ms · HEALTH 27 B ≈ 33 ms · ALERT 14 B ≈ 23 ms |
| Duty cycle | 1 % of each hour = 36 s. A REPORT every 10 s uses about 9 s/hour (0.26 %) |
| Air time budget | not counted at runtime. The limits below keep the node under 1 % by design: worst case (REPORT every 10 s ≈ 9.4 s/h, HEALTH every minute ≈ 2 s/h, every ALERT code once per minute × 3 sends ≈ 16.6 s/h) is ≈ 28 s/h, about 0.8 % |
| `report_period_s` | 10..3600 s, default 10 |
| `health_period_min` | 1..1440 min, default 15 |
| ALERT rate | the same `code` not more than once per 60 s |

With SF9/BW125 a REPORT takes ≈ 165 ms. A REPORT every 10 s would then use about 1.6 % of air time and break the 1 % limit. If you change the PHY settings or the limits above, calculate the worst case again.

## Security

There is no encryption and no message authentication. Anybody can read the frames, and anybody with a LoRa radio can send a frame with a correct CRC. The CRC only detects random errors, it does not protect against a person who changes a frame on purpose.

For this example project that is accepted. The next step would be a MAC (for example AES-CMAC, 8 bytes) over the whole frame and a nonce against replay, with a key per device in NVS. The header (`SRC`, `SEQ`) stays readable, so the receiver can find the right key.
