#!/usr/bin/env python3
"""Write recomp/src/sdk_fingerprints.inc: what qilin's SDK matcher (recomp/src/
sdk_match.cpp) finds each place the runtime uses by, in any build of the game,
at lift time. Ported from Wii Sports + Wii Play QilinRecomp's script of the
same name: the same shapes and recipes, taken from the descriptions in
recomp/src/builds.cpp rather than a table of their own.

recomp/src/builds.cpp says where each place sits in each supported build
(R7PP01 revision 1). This script turns its functions into shapes: for every
function (Found::shape) of every supported build, the length and a 64-bit hash
of its code with the relocated fields masked out (branch targets, the low
halves of addresses, small-data offsets), and, for a function whose shape
isn't unique in its own build (a one-instruction stub, a function linked
twice), its distance from the nearest unique functions before and after it.
For every datum found from a function's code (Found::witness), the recipe that
gives it there (the N-th lis/addi pair the function builds, or its first
r13-relative access), checked to give the described address. No code is
copied: only lengths, hashes, distances and recipes.

`qilin lift` (and `qilin sdk`) then finds each place in the main.dol it is
given by those, the game's own builds' shapes first: a shape found exactly
once is the function; one next to a found function is checked where the
distance says; a site (a call's return address) is at its offset in its
function; what __start sets up comes from __start's shape. A main.dol that is a
supported build (by SHA-256) must come out exactly as its description says;
any other build of the game is taken unchecked, and lifting stops naming each
place it can't find.

  python tools/analysis/sdk_fingerprints.py --qilin <qilin> \\
      --dol R7PP01=<disc>/sys/main.dol [-o recomp/src/sdk_fingerprints.inc]

Each main.dol must be its supported build (the SHA-256 in builds.cpp).
"""
import argparse
import bisect
import hashlib
import json
import pathlib
import re
import struct
import subprocess
import tempfile

import numpy  # (the hashes of every window of the text, at once)

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
HASH_BASE = 0x100000001B3  # the polynomial hash's base (sdk_match.cpp's kBase)
MASK64 = (1 << 64) - 1
MIN_SEARCH_WORDS = 4  # shorter shapes are found only next to a found function (sdk_match.cpp's kMinSearchWords)
MAX_PAIRS = 64        # how far a pair:N recipe looks


def read_builds():
    """builds.cpp's supported builds: (disc ID, SHA-256, [places]), a place (kind, name, address, witness)."""
    text = (ROOT / "recomp/src/builds.cpp").read_text()
    arrays = {}
    for m in re.finditer(r"constexpr Place (\w+)\[\] = \{(.*?)\n\};", text, re.S):
        places = []
        for p in re.finditer(r'\b(fn|feature_fn|start_up|data|site)\("([^"]+)", 0x([0-9A-F]{8})u(?:, "([^"]*)")?', m.group(2)):
            places.append((p.group(1), p.group(2), int(p.group(3), 16), p.group(4) or ""))
        arrays[m.group(1)] = places
    builds = []
    block = re.search(r"constexpr Build kBuilds\[\] = \{(.*?)\n\};", text, re.S).group(1)
    for m in re.finditer(r'\{"(\w{6})", (\d+), "[^"]*", "([0-9a-f]*)", "[0-9a-f]*",\s*"[^"]*", (\w+),', block):
        builds.append((m.group(1), m.group(3), arrays[m.group(4)]))
    if not builds:
        raise SystemExit("recomp/src/builds.cpp: no builds")
    return builds


def mask_word(w):
    op = w >> 26
    ra = (w >> 16) & 31
    if op == 18:
        return w & 0xFC000003
    if op in (12, 13, 14, 15, 24, 25):
        return w if op == 14 and ra == 0 else w & 0xFFFF0000
    if 32 <= op <= 55:
        return w if ra == 1 else w & 0xFFFF0000
    if op in (56, 57, 60, 61):
        return w if ra == 1 else w & 0xFFFFF000
    return w


class Dol:
    def __init__(self, path):
        self.raw = pathlib.Path(path).read_bytes()
        h = self.raw
        offs = struct.unpack(">18I", h[0:72])
        addrs = struct.unpack(">18I", h[72:144])
        sizes = struct.unpack(">18I", h[144:216])
        self.sections = [(addrs[i], sizes[i], offs[i], i < 7) for i in range(18) if sizes[i]]
        self.sda = 0  # r13 as __init_registers sets it: its first lis r13 / ori r13 in the first text section
        a, s, o, t = self.sections[0]
        for i in range(o, o + s - 4, 4):
            w, lo = struct.unpack(">II", h[i:i + 8])
            if w >> 16 == 0x3DA0 and lo >> 16 == 0x61AD:
                self.sda = ((w & 0xFFFF) << 16) | (lo & 0xFFFF)
                break

    def read(self, addr, n):
        for a, s, o, t in self.sections:
            if a <= addr and addr + n <= a + s:
                return self.raw[o + addr - a:o + addr - a + n]
        return None

    def u32(self, addr):
        b = self.read(addr, 4)
        return struct.unpack(">I", b)[0] if b else None

    def text(self):
        return [(a, s, o) for a, s, o, t in self.sections if t]

    def in_text(self, addr):
        return any(a <= addr < a + s for a, s, o, t in self.sections if t)


def recipe_value(dol, start, how):
    """sdk_match.cpp's run_recipe."""
    n, counting, after = 0, True, None
    if how.startswith("pair:"):
        n = int(how[5:])
    elif how != "sda":
        return 0
    hi, pairs = {}, []
    a = start
    while a < start + 0x800 and dol.in_text(a):
        w = dol.u32(a)
        if w == 0x4E800020:
            break
        op, rd, ra, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        simm = imm - 0x10000 if imm & 0x8000 else imm
        if how == "sda":
            if 32 <= op <= 47 and ra == 13:
                return (dol.sda + simm) & 0xFFFFFFFF
        elif op == 15 and ra == 0:
            hi[rd] = imm << 16
        elif op == 14 and ra != 0 and ra in hi:
            pairs.append((hi.pop(ra) + simm) & 0xFFFFFFFF)
            if len(pairs) > n:
                return pairs[n]
        a += 4
    return 0


def poly(words):
    h = 0
    for w in words:
        h = (h * HASH_BASE + w) & MASK64
    return h


class Text:
    """A main.dol's text sections as masked words, with prefix hashes for any window."""

    def __init__(self, dol):
        self.sections = []
        for a, size, off in dol.text():
            n = size // 4
            prefix = [0] * (n + 1)
            for i, w in enumerate(struct.unpack(">%dI" % n, dol.raw[off:off + n * 4])):
                prefix[i + 1] = (prefix[i] * HASH_BASE + mask_word(w)) & MASK64
            self.sections.append((a, n, prefix, numpy.array(prefix, dtype=numpy.uint64)))

    def at(self, addr, n):
        for a, count, prefix, _ in self.sections:
            if a <= addr and addr + 4 * n <= a + 4 * count:
                i = (addr - a) // 4
                return (prefix[i + n] - prefix[i] * pow(HASH_BASE, n, 1 << 64)) & MASK64
        return None

    def count(self, n, h):
        """How many windows of n words hash to h (numpy's uint64 wraps as the hash does)."""
        hits = 0
        p = numpy.uint64(pow(HASH_BASE, n, 1 << 64))
        for a, count, _, prefix in self.sections:
            if n <= count:
                with numpy.errstate(over="ignore"):
                    hits += int(numpy.count_nonzero(prefix[n:] - prefix[:count - n + 1] * p == numpy.uint64(h)))
        return hits


def function_extents(qilin, dol_path):
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / "cfg.json"
        subprocess.run([qilin, "cfg", dol_path, "--json", str(out)], check=True, stdout=subprocess.DEVNULL)
        cfg = json.loads(out.read_text())
    return {int(f["start"], 16): int(f["end"], 16) for f in cfg["functions"]}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--qilin", required=True, help="the qilin program (for qilin cfg)")
    ap.add_argument("--dol", action="append", default=[], help="ID=main.dol, one for each supported build")
    ap.add_argument("-o", default=str(ROOT / "recomp/src/sdk_fingerprints.inc"))
    args = ap.parse_args()
    paths = dict(d.split("=", 1) for d in args.dol)
    builds = read_builds()

    out = ["// Generated by tools/analysis/sdk_fingerprints.py from recomp/src/builds.cpp and the supported",
           "// builds' main.dol: do not edit. What qilin's SDK matcher (sdk_match.cpp) finds each place by:",
           "// lengths, hashes of masked code, distances and recipes, no code. Included with these macros defined:",
           "//   SDK_SOURCE(build, id, sha256)                      the main.dol of builds()[build] the shapes are from",
           "//   SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance)",
           "//   SDK_VARIABLE(name, function, recipe)               a datum from the code of a function"]
    shape_lines, variable_lines = [], {}
    for i, (gid, sha256, places) in enumerate(builds):
        if not sha256:
            continue  # (a described build: no disc to take shapes from)
        dol_path = paths.get(gid)
        if not dol_path:
            raise SystemExit(f"--dol {gid}=<main.dol> is needed")
        dol = Dol(dol_path)
        sha = hashlib.sha256(dol.raw).hexdigest()
        if sha != sha256:
            raise SystemExit(f"{dol_path} isn't {gid}'s supported build (SHA-256 {sha})")
        out.append('SDK_SOURCE(%d, "%s", "%s")' % (i, gid, sha256))
        extents = function_extents(args.qilin, dol_path)
        starts = sorted(extents)
        text = Text(dol)
        shapes = []
        for kind, name, a, witness in places:
            if kind not in ("fn", "feature_fn"):
                continue
            end = extents.get(a)
            if end is None:
                raise SystemExit(f"{gid}: {name} ({a:08X}) is no function qilin cfg finds")
            while end > a + 4 and dol.u32(end - 4) == 0:  # the padding to the next function
                end -= 4
            n = (end - a) // 4
            h = text.at(a, n)
            unique = n >= MIN_SEARCH_WORDS and text.count(n, h) == 1
            shapes.append(dict(name=name, a=a, n=n, h=h, unique=unique))
        anchors = sorted((s["a"], s["name"]) for s in shapes if s["unique"])
        keys = [a for a, _ in anchors]
        for s in shapes:
            before = after = ("", 0)
            if not s["unique"]:
                k = bisect.bisect_left(keys, s["a"])
                if k > 0:
                    before = (anchors[k - 1][1], s["a"] - anchors[k - 1][0])
                k = bisect.bisect_right(keys, s["a"])
                if k < len(anchors):
                    after = (anchors[k][1], anchors[k][0] - s["a"])
                if not before[0] and not after[0]:
                    raise SystemExit(f"{gid}: {s['name']} has no unique function near it")
            shape_lines.append('SDK_SHAPE(%d, "%s", %d, 0x%016XULL, "%s", 0x%X, "%s", 0x%X)'
                               % (i, s["name"], s["n"], s["h"], before[0], before[1], after[0], after[1]))
        # The data: the recipe on its witness's code that gives the described address.
        where = {name: a for kind, name, a, witness in places}
        for kind, name, a, witness in places:
            if kind != "data":
                continue
            recipes = ["sda"] + ["pair:%d" % k for k in range(MAX_PAIRS)]
            how = next((r for r in recipes if recipe_value(dol, where[witness], r) == a), None)
            if how is None:
                raise SystemExit(f"{gid}: {name} ({a:08X}): no recipe on {witness}'s code gives it")
            if variable_lines.get(name, (witness, how)) != (witness, how):
                raise SystemExit(f"{name}: the supported builds need different recipes")
            variable_lines[name] = (witness, how)
        print(f"{gid}: {len(shapes)} functions, {sum(s['unique'] for s in shapes)} by their own shape, "
              f"the rest next to one; {sum(1 for p in places if p[0] == 'data')} data by a recipe")
    out += shape_lines
    for name, (fn, how) in variable_lines.items():
        out.append('SDK_VARIABLE("%s", "%s", "%s")' % (name, fn, how))
    pathlib.Path(args.o).write_text("\n".join(out) + "\n", newline="\n")
    print(f"wrote {args.o}")


if __name__ == "__main__":
    main()
