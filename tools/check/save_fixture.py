#!/usr/bin/env python3
"""Write a Punch-Out!! (R7PP01) save file of our own making, for test runs that need career
progress a fresh save doesn't have: Title Defence (the Circuit Select menu's second entry, with
World B, A and S).

    python tools/check/save_fixture.py <save folder>/nand/title/00010000/52375050/data/save_games \
        [--profile 1:13:Defender] [--profile 2:26:Late:1]

Nothing in it comes from the game or from anyone's save: it's built from the layout the game's own
code reads (recomp output, R7PP01), worked out for these runs:

- 22,048 bytes, big-endian. Word 0 is the CRC-32 (zlib's) of bytes 8 to 0x5600; word 1 is 0.
- Seven profile blocks of 0xC48 bytes from offset 8 (the game's six, and one it keeps for
  itself). In a block:
    +0x000  career progress: the next bout (0-3 Minor Circuit, 4-7 Major, 8-12 World, 13-25 Title
            Defense, 26 Mac's Last Stand)
    +0x004  a small number each new profile is given (13-16 seen)
    +0x008  losses left in Title Defence (3; 0: the profile shows "Retired", the gym its last
            opponent, and Circuit Select drops Mac's Last Stand)
    +0x010  -1
    +0x02C  32 pairs of bout records, 0x5C apart, each starting 3, 3, 180.0f
    +0xB98  six head-to-head records (-1: none)
    +0xBBC  1
    +0xBC8  the profile's Mii (-1, -2: none, a "New Game" slot); 0, 0 for one in use
    +0xBD0  1
    +0xBD8  the Mii's create ID (8 bytes)
    +0xBE0  the profile's name, UTF-16, up to 40 characters
    +0xC30  1
    +0xC34  -1 for an unused slot, 0 in use
- 0x5600-0x561F: a word of 0, then 0x8000 fourteen times (outside the CRC).

Checked in offscreen runs: the empty slots are byte for byte what the game writes, the CRC is
accepted, a profile at 13 or 26 has its belts and Title Defence. Mac's Last Stand stays greyed:
what unlocks it isn't known yet (not +0xC40, set alone). The profile's create ID is a port starter
Mii's (punchout/src/mii_db.cpp); the game loads the profile in slot 1 with its default Mii.
"""
import argparse
import struct
import sys
import zlib

SIZE = 0x5620
PROFILE_AT, PROFILE_SIZE, PROFILES = 8, 0xC48, 7
CRC_END = 0x5600

# punchout/src/mii_db.cpp: starter i's create ID is 0x80000000 | ((kMade - 1136073600) / 4 + 15 i)
# followed by the port's console ID.
K_MADE = 1796083200
CONSOLE_ID = bytes([0x9C, 0x4C, 0x49, 0x4E])  # mii_db.hpp, kConsoleId


def starter_create_id(i):
    hi = 0x80000000 | ((K_MADE - 1136073600) // 4 + 15 * i)
    return struct.pack(">I", hi) + CONSOLE_ID


def empty_profile(seed):
    p = bytearray(PROFILE_SIZE)
    struct.pack_into(">IIIII", p, 0, 0, seed, 3, 0, 0xFFFFFFFF)
    for k in range(32):
        for half in (0, 0x24):
            struct.pack_into(">IIf", p, 0x2C + k * 0x5C + half, 3, 3, 180.0)
    p[0xB98:0xBB0] = b"\xff" * 24
    p[0xBBC] = 1
    p[0xBC8:0xBD0] = b"\xff\xff\xff\xff\xff\xff\xff\xfe"
    p[0xBD0] = 1
    p[0xBE0:0xBE0 + 16] = "New Game".encode("utf-16-be")
    p[0xC30] = 1
    struct.pack_into(">I", p, 0xC34, 0xFFFFFFFF)
    return p


def used_profile(seed, progress, name, mii, losses=3):
    p = empty_profile(seed)
    struct.pack_into(">I", p, 0, progress)
    struct.pack_into(">I", p, 8, losses)
    p[0xBC8:0xBD0] = bytes(8)
    p[0xBD8:0xBE0] = starter_create_id(mii)
    p[0xBE0:0xC30] = bytes(0x50)
    text = name[:40].encode("utf-16-be")
    p[0xBE0:0xBE0 + len(text)] = text
    struct.pack_into(">I", p, 0xC34, 0)
    return p


def build(profiles):
    out = bytearray(SIZE)
    for i in range(PROFILES):
        block = empty_profile(13 + i % 4)
        for slot, progress, name, losses in profiles:
            if slot == i:
                block = used_profile(13 + i % 4, progress, name, slot % 8, losses)
        out[PROFILE_AT + i * PROFILE_SIZE:PROFILE_AT + (i + 1) * PROFILE_SIZE] = block
    for k in range(14):
        struct.pack_into(">H", out, CRC_END + 4 + 2 * k, 0x8000)
    struct.pack_into(">I", out, 0, zlib.crc32(bytes(out[8:CRC_END])))
    return bytes(out)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("out")
    ap.add_argument("--profile", action="append", default=[], help="slot:progress:name[:losses left] (slot 0-5)")
    args = ap.parse_args(argv)
    profiles = []
    for text in args.profile or ["1:13:Defender"]:
        slot, progress, name, *rest = text.split(":", 3)
        losses = int(rest[0]) if rest else 3
        if not (0 <= int(slot) < 6 and 0 <= int(progress) <= 26 and 0 <= losses <= 3):
            ap.error(f"--profile {text}: slot 0-5, progress 0-26, losses left 0-3")
        profiles.append((int(slot), int(progress), name, losses))
    with open(args.out, "wb") as f:
        f.write(build(profiles))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
