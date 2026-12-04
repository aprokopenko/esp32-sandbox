Import("env")

# Post-build: firmware.bin -> firmware.ota (header + image), next to firmware.bin.
# Format: src/proto/ota_package.h. Values come from the same build, never from git again:
#   FW_VER, GIT  <- include/version.h (written by bin/git_version.py)
#   HW_ID        <- OTA_HW_ID in include/config.h

import hashlib
import os
import re
import struct

MAGIC = b"PRSOTA"
HDR_VERSION = 1
HW_ID_LEN = 16
FW_VER_LEN = 16
HEADER_SIZE = 80


def read_define(path, name):
    with open(path) as f:
        m = re.search(r'#define\s+%s\s+"([^"]*)"' % name, f.read())
    if not m:
        raise RuntimeError(f"{name} not found in {path}")
    return m.group(1)


def read_hw_id(path):
    with open(path) as f:
        m = re.search(r'OTA_HW_ID\s*=\s*"([^"]*)"', f.read())
    if not m:
        raise RuntimeError(f"OTA_HW_ID not found in {path}")
    return m.group(1)


def git_u32(sha):
    # The same as BootInfo::fwGit(): up to 8 hex chars, not hex -> 0.
    s = sha[:8]
    return int(s, 16) if s and all(c in "0123456789abcdefABCDEF" for c in s) else 0


def fw_ver(version):
    # "v0.1.0-28-g75d4f13-dirty" -> "v0.1.0-28-dirty": the hash has its own field (GIT),
    # and the full string does not fit 16 bytes.
    short = re.sub(r"-g[0-9a-f]+", "", version)
    if len(short) > FW_VER_LEN:
        print(f"WARNING! FW_VER '{short}' is longer than {FW_VER_LEN} bytes, cut")
        short = short[:FW_VER_LEN]
    return short


def fixed(text, size):
    data = text.encode("ascii")
    if len(data) > size:
        raise RuntimeError(f"'{text}' is longer than {size} bytes")
    return data.ljust(size, b"\0")


def hexdump(data):
    for off in range(0, len(data), 16):
        row = data[off:off + 16]
        hexes = " ".join(f"{b:02x}" for b in row)
        text = "".join(chr(b) if 32 <= b < 127 else "." for b in row)
        print(f"  {off:3d}  {hexes:<47}  {text}")


def make_ota(source, target, env):
    bin_path = str(target[0])
    ota_path = os.path.splitext(bin_path)[0] + ".ota"

    version_h = os.path.join(env.subst("$PROJECT_INCLUDE_DIR"), "version.h")
    config_h = os.path.join(env.subst("$PROJECT_INCLUDE_DIR"), "config.h")

    version = read_define(version_h, "FW_VERSION")
    sha = read_define(version_h, "GIT_HASH")
    hw_id = read_hw_id(config_h)

    with open(bin_path, "rb") as f:
        image = f.read()

    ver = fw_ver(version)
    git = git_u32(sha)
    header = (MAGIC
              + struct.pack("<BB", HDR_VERSION, 0)
              + fixed(hw_id, HW_ID_LEN)
              + fixed(ver, FW_VER_LEN)
              + struct.pack("<II", git, len(image))
              + hashlib.sha256(image).digest())
    assert len(header) == HEADER_SIZE

    with open(ota_path, "wb") as f:
        f.write(header + image)

    print(f"OTA package: {ota_path}")
    print(f"  hw {hw_id}, fw {ver}, git {git:08x}, image {len(image)} bytes")
    print(f"  sha256 {header[48:80].hex()}")
    print("  header:")
    hexdump(header)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", make_ota)
