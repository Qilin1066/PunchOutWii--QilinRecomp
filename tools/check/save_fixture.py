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
            Defense, 26 Mac's Last Stand). The circuit is looked up from the last bout of each
            (3, 7, 12, 16, 20, 25, 26); at 26 the Circuit Select menu's Last Stand entry is lit.
    +0x004  a small number each new profile is given (13-16 seen)
    +0x008  Mac's Last Stand chances left (3; a loss there takes one; 0: Mac has retired, the
            profile shows "Retired" and the circuit is the last Title Defense one)
    +0x00C  Last Stand bouts won (at 10 the game sets +0x014 to 2 and bit 0 of +0xBB4)
    +0x010  the Last Stand opponent who last beat Mac (-1: none), fought again next
    +0x014  1 while a circuit's completion is still to be shown (the circuit is then the last one)
    +0x018  32 bout records of 0x5C bytes (+0x14 and +0x18: 3, +0x1C: 180.0f, and the same again
            at +0x38)
    +0xB98  six head-to-head records (-1: none)
    +0xBBC  1
    +0xBC8  -1, -2 for a "New Game" slot; 0, 0 for one in use
    +0xBD0  1
    +0xBD8  when the profile was last played: the console's time base (OSTime, 60.75 MHz ticks
            from 1 January 2000), shown on Profile Select as "Last Played"
    +0xBE0  the profile's name, UTF-16, up to 40 characters
    +0xC30  1
    +0xC34  -1 for an unused slot, 0 in use
- 0x5600-0x561F: a word of 0, then 0x8000 fourteen times (outside the CRC).

Checked in offscreen runs: the empty slots are byte for byte what the game writes, the CRC is
accepted, a profile at 13 or 26 has its belts and Title Defence. Field meanings are from the
code that reads them (the career functions around 800A6438-800A8F28 in R7PP01). The profile's Mii
is the game's default one.
"""
import argparse
import datetime
import struct
import sys
import zlib

SIZE = 0x5620
PROFILE_AT, PROFILE_SIZE, PROFILES = 8, 0xC48, 7
CRC_END = 0x5600

TIMER_HZ = 60_750_000  # the time base: a quarter of the 243 MHz bus clock


def os_time(when):
    """A local date and time as the console's time base (ticks from 1 January 2000, local)."""
    return int((when - datetime.datetime(2000, 1, 1)).total_seconds()) * TIMER_HZ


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


def used_profile(seed, progress, name, played, losses=3):
    p = empty_profile(seed)
    struct.pack_into(">I", p, 0, progress)
    struct.pack_into(">I", p, 8, losses)
    p[0xBC8:0xBD0] = bytes(8)
    struct.pack_into(">q", p, 0xBD8, os_time(played))
    p[0xBE0:0xC30] = bytes(0x50)
    text = name[:40].encode("utf-16-be")
    p[0xBE0:0xBE0 + len(text)] = text
    struct.pack_into(">I", p, 0xC34, 0)
    return p


def build(profiles, played=None):
    played = played or datetime.datetime.now().replace(microsecond=0)
    out = bytearray(SIZE)
    for i in range(PROFILES):
        block = empty_profile(13 + i % 4)
        for slot, progress, name, losses in profiles:
            if slot == i:
                block = used_profile(13 + i % 4, progress, name, played, losses)
        out[PROFILE_AT + i * PROFILE_SIZE:PROFILE_AT + (i + 1) * PROFILE_SIZE] = block
    for k in range(14):
        struct.pack_into(">H", out, CRC_END + 4 + 2 * k, 0x8000)
    struct.pack_into(">I", out, 0, zlib.crc32(bytes(out[8:CRC_END])))
    return bytes(out)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("out")
    ap.add_argument("--profile", action="append", default=[], help="slot:progress:name[:Last Stand chances left] (slot 0-5)")
    ap.add_argument("--played", help="last played, YYYY-MM-DD[THH:MM] local time (default: now)")
    args = ap.parse_args(argv)
    profiles = []
    for text in args.profile or ["1:13:Defender"]:
        slot, progress, name, *rest = text.split(":", 3)
        losses = int(rest[0]) if rest else 3
        if not (0 <= int(slot) < 6 and 0 <= int(progress) <= 26 and 0 <= losses <= 3):
            ap.error(f"--profile {text}: slot 0-5, progress 0-26, chances left 0-3")
        profiles.append((int(slot), int(progress), name, losses))
    played = None
    if args.played:
        try:
            played = datetime.datetime.fromisoformat(args.played)
        except ValueError:
            ap.error(f"--played {args.played}: not a date")
        if played.year < 2000:
            ap.error(f"--played {args.played}: the console's clock starts at 2000")
    with open(args.out, "wb") as f:
        f.write(build(profiles, played))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
