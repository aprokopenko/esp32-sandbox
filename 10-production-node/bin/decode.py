#!/usr/bin/env python3
"""Decode one radio frame of the presence node (PROTOCOL.md) and check its CRC.

Usage:
  python3 bin/decode.py "50 01 01 29 00 0C 00 00 55 00 56 01 46 0A 00 B4 F8"
  python3 bin/decode.py 5001012900...          (the dev log "hex ..." line, no spaces)
  python3 bin/decode.py --test                 (check against the PROTOCOL.md examples)

Exit code: 0 = frame OK, 1 = bad frame.
"""
import binascii
import struct
import sys

MAGIC = 0x50
VERSION = 1
HEADER = struct.Struct("<BBBHH")  # MAGIC VER TYPE SRC SEQ

TYPES = {0x01: "REPORT", 0x02: "HEALTH", 0x03: "ALERT"}
ALERT_CODES = {
    0x01: ("SENSOR_LOST", "s since the last sensor frame"),
    0x02: ("SENSOR_OK", "s the sensor was lost"),
    0x03: ("POST_FAIL", "post_mask"),
    0x04: ("OTA_ROLLBACK", "fw_git of the rolled back image"),
}
POST_BITS = ["power", "nvs", "sensor", "radio"]
FAULT_BITS = ["sensor lost", "radio TX error", "config defaults", "OTA not confirmed"]

# Field lists: (name, struct format). The receiver reads as many fields as there are bytes
# (PROTOCOL.md, section 4: new fields only at the end).
PAYLOADS = {
    0x01: [("flags", "B"), ("dist_min_cm", "H"), ("dist_max_cm", "H"), ("presence_pct", "B"), ("period_s", "H")],
    0x02: [("fw_git", "I"), ("uptime_s", "I"), ("boot_count", "H"), ("reset_reason", "B"),
           ("post_mask", "H"), ("fault_mask", "H"), ("vbat_mv", "H"), ("cfg_version", "B")],
    0x03: [("code", "B"), ("arg", "I")],
}

EXAMPLES = [
    "50 01 01 29 00 0C 00 00 55 00 56 01 46 0A 00 B4 F8",
    "50 01 02 29 00 0D 00 7E 1C 9A 3F 80 51 01 00 03 00 01 00 00 00 00 00 00 02 34 A2",
    "50 01 03 29 00 0E 00 01 07 00 00 00 BB AB",
]


def crc16(data: bytes) -> int:
    """CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final XOR.

    binascii.crc_hqx is this CRC (standard library). An independent check of proto::crc16() in the firmware.
    """
    return binascii.crc_hqx(data, 0xFFFF)


def parse_hex(text: str) -> bytes:
    text = text.strip()
    if text.lower().startswith("hex "):  # a whole dev log line tail: "hex 5001..."
        text = text[4:]
    return bytes.fromhex(text.replace(" ", "").replace(":", ""))


def bits(mask: int, names) -> str:
    on = [names[i] if i < len(names) else f"bit{i}" for i in range(16) if mask & (1 << i)]
    return ", ".join(on) if on else "none"


def decode_payload(type_: int, payload: bytes) -> list:
    lines = []
    pos = 0
    for name, fmt in PAYLOADS.get(type_, []):
        size = struct.calcsize("<" + fmt)
        if pos + size > len(payload):
            lines.append(f"  {name:<14} (missing: short payload)")
            break
        (value,) = struct.unpack_from("<" + fmt, payload, pos)
        pos += size
        lines.append(f"  {name:<14} {describe(type_, name, value, payload)}")
    if pos < len(payload):
        lines.append(f"  (extra {len(payload) - pos} B ignored: newer fields)")
    return lines


def describe(type_: int, name: str, value: int, payload: bytes) -> str:
    if name == "flags":
        return f"0x{value:02X}" + (" (sampled)" if value & 0x04 else " (continuous)")
    if name == "fw_git":
        return f"{value:08x}"
    if name == "uptime_s":
        return f"{value} ({value // 86400} d {value % 86400 // 3600:02}:{value % 3600 // 60:02}:{value % 60:02})"
    if name == "post_mask":
        return f"0x{value:04X} ({bits(value, POST_BITS)} failed)" if value else "0x0000 (all OK)"
    if name == "fault_mask":
        return f"0x{value:04X} ({bits(value, FAULT_BITS)})" if value else "0x0000 (no faults)"
    if name == "vbat_mv":
        return f"{value} mV" if value else "0 (no battery)"
    if name == "code":
        return f"0x{value:02X} {ALERT_CODES.get(value, ('unknown', ''))[0]}"
    if name == "arg" and type_ == 0x03:
        meaning = ALERT_CODES.get(payload[0], ("", ""))[1]
        return f"{value} (0x{value:08X})" + (f": {meaning}" if meaning else "")
    if name.endswith("_cm"):
        return f"{value} cm"
    if name.endswith("_pct"):
        return f"{value} %"
    if name.endswith("_s"):
        return f"{value} s"
    return str(value)


def decode(frame: bytes) -> bool:
    print("frame:", " ".join(f"{b:02X}" for b in frame), f"({len(frame)} B)")
    if len(frame) < HEADER.size + 2:
        print("BAD: too short")
        return False

    body, (crc_got,) = frame[:-2], struct.unpack("<H", frame[-2:])
    crc_calc = crc16(body)
    magic, ver, type_, src, seq = HEADER.unpack_from(frame)

    ok = True
    if magic != MAGIC:
        print(f"BAD: magic 0x{magic:02X}, expected 0x{MAGIC:02X} (foreign packet)")
        ok = False
    if ver != VERSION:
        print(f"BAD: version {ver}, this decoder knows {VERSION}")
        ok = False
    crc_text = "OK" if crc_got == crc_calc else f"BAD, calculated 0x{crc_calc:04X}"
    if crc_got != crc_calc:
        ok = False

    print(f"  type           0x{type_:02X} {TYPES.get(type_, 'unknown (ignore)')}")
    print(f"  src            {src} (0x{src:04X})")
    print(f"  seq            {seq}")
    for line in decode_payload(type_, body[HEADER.size:]):
        print(line)
    print(f"  crc            0x{crc_got:04X} {crc_text}")
    return ok


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 1

    if sys.argv[1] == "--test":
        if crc16(b"123456789") != 0x29B1:
            print("CRC check value FAILED")
            return 1
        results = []
        for example in EXAMPLES:
            results.append(decode(parse_hex(example)))
            print()
        print("all OK" if all(results) else "FAILED")
        return 0 if all(results) else 1

    try:
        frame = parse_hex(" ".join(sys.argv[1:]))
    except ValueError as e:
        print("BAD: not hex:", e)
        return 1
    return 0 if decode(frame) else 1


if __name__ == "__main__":
    sys.exit(main())
