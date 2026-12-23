#!/usr/bin/env python3
"""Run scripted scenes deterministically and compare their pictures and sound, hash for hash.

    tools/check/replay_check.py run --game <punchout> --disc <extracted disc> --save <user folder>
                                    --out <dir> [--only name,...] [--times n]
    tools/check/replay_check.py compare <hashes or dir> <hashes or dir>

`run` plays each scene in replay_scenes.json (beside this script) with
PUNCHOUT_REPLAY=1 (docs/runtime.md: guest time, as fast as the host runs it, the
scripted input sampled by retrace), from a fresh copy of --save (a user folder
whose save has the players the scenes expect; it is only read), --offscreen,
with PUNCHOUT_PICTURE_HASHES: every frame's picture and every retrace's sound,
hashed. A scene with "after" starts instead from the save the scene it names
left (run earlier in the same `run`). A scene with "career" has its save_games replaced by one
written by save_fixture.py (a list of "slot:progress:name[:chances]" profiles, last played on its
"played" date, 2026-01-01 by default, so the pictures stay the same from run to run): Title Defence
and Mac's Last Stand without a player's save. "settings" is written as the copy's punchout.ini (the
Balance Board's scenes turn it on there). Each scene ends at its retrace count. The hashes go to
<out>/<scene>.txt, sorted; with --times 2 the scene runs twice and the two
must match (the mode's own check). It prints each run's time and CPU time.

`compare` checks two such files (or two --out folders, scene by scene): the
same build twice, or a build before and after a change that must not change
what the game does (the recompiler's register syncs, shared functions). It
names the first retrace where they part, and how many lines differ.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SAVE_GAMES = Path("nand") / "title" / "00010000" / "52375050" / "data" / "save_games"


def load_scenes(only: str | None) -> dict:
    scenes = json.loads((HERE / "replay_scenes.json").read_text(encoding="utf-8"))
    scenes = {k: v for k, v in scenes.items() if not k.startswith("_")}
    if only:
        names = only.split(",")
        missing = [n for n in names if n not in scenes]
        if missing:
            sys.exit(f"no scene called {', '.join(missing)} (scenes: {', '.join(scenes)})")
        scenes = {n: scenes[n] for n in names}
    return scenes


def read_hashes(path: Path) -> list[str]:
    return sorted(line.rstrip("\n") for line in path.read_text(encoding="utf-8").splitlines() if line.strip())


def compare_lines(a: list[str], b: list[str]) -> tuple[bool, str]:
    if a == b:
        pictures = sum(1 for line in a if " picture " in line)
        return True, f"identical: {pictures} pictures, {len(a) - pictures} sound lines"
    first = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
    at = (a[first] if first < len(a) else b[first]).split()[0]
    differ = len(set(a) ^ set(b))
    return False, f"they part at retrace {int(at)} ({differ} lines differ; {len(a)} and {len(b)} lines)"


def cpu_seconds(proc: subprocess.Popen) -> float:
    """The child's CPU time once it has exited (user + system)."""
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        k32 = ctypes.windll.kernel32
        k32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
        times = [wintypes.FILETIME() for _ in range(4)]
        if not k32.GetProcessTimes(wintypes.HANDLE(int(proc._handle)), *[ctypes.byref(t) for t in times]):  # type: ignore[attr-defined]
            return -1.0
        to_s = lambda t: ((t.dwHighDateTime << 32) | t.dwLowDateTime) / 1e7
        return to_s(times[2]) + to_s(times[3])
    return -1.0  # (POSIX: run() reads it from os.wait4 instead)


def load_fixture():
    import importlib.util

    spec = importlib.util.spec_from_file_location("save_fixture", HERE / "save_fixture.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def prepare_save(name: str, scene: dict, save: Path) -> None:
    """The scene's own career save and settings, over the copy of --save in `save`."""
    if "career" in scene:
        fixture = load_fixture()
        profiles = []
        for text in scene["career"]:
            slot, progress, profile, *rest = text.split(":", 3)
            profiles.append((int(slot), int(progress), profile, int(rest[0]) if rest else 3))
            if not (0 <= profiles[-1][0] < 6 and 0 <= profiles[-1][1] <= 26 and 0 <= profiles[-1][3] <= 3):
                sys.exit(f"{name}: career profile {text}: slot 0-5, progress 0-26, chances 0-3")
        played = fixture.datetime.datetime.fromisoformat(scene.get("played", "2026-01-01"))
        target = save / SAVE_GAMES
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(fixture.build(profiles, played))
    if "settings" in scene:
        (save / "punchout.ini").write_text(scene["settings"], encoding="utf-8")


def run_scene(args, name: str, scene: dict, out: Path, keep_save: bool) -> tuple[Path, float, float]:
    with tempfile.TemporaryDirectory(prefix="replay-") as tmp:
        save = Path(tmp) / "save"
        source = Path(args.save)
        if "after" in scene:
            source = out / f"{scene['after']}.save"
            if not source.is_dir():
                sys.exit(f"{name}: starts after {scene['after']}, whose save isn't in {out} (run that scene first, in the same run)")
        shutil.copytree(source, save, ignore=shutil.ignore_patterns("*.log", "*.lock"))
        if "after" not in scene:
            prepare_save(name, scene, save)
        raw = Path(tmp) / "hashes.raw"
        env = dict(os.environ)
        env.update({
            "PUNCHOUT_SAVE_DIR": str(save),
            "PUNCHOUT_REPLAY": "1",
            "PUNCHOUT_REPLAY_RETRACES": str(scene["retraces"]),
            "PUNCHOUT_PICTURE_HASHES": str(raw),
            "PUNCHOUT_INPUT": scene.get("input", ""),
            "PUNCHOUT_POINTER": scene.get("pointer", "0,0"),
        })
        env.update(scene.get("env", {}))
        log = out / f"{name}.log"
        start = time.monotonic()
        with open(log, "wb") as lf:
            proc = subprocess.Popen([args.game, "--offscreen", args.disc], env=env, stdout=lf, stderr=subprocess.STDOUT)
            if os.name == "nt":
                code = proc.wait()
                cpu = cpu_seconds(proc)
            else:
                _, status, usage = os.wait4(proc.pid, 0)
                proc.returncode = code = os.waitstatus_to_exitcode(status)
                cpu = usage.ru_utime + usage.ru_stime
        wall = time.monotonic() - start
        if code != 0:
            sys.exit(f"{name}: the game exited with {code} (its log: {log})")
        if keep_save:  # (another scene starts from it)
            shutil.rmtree(out / f"{name}.save", ignore_errors=True)
            shutil.copytree(save, out / f"{name}.save", ignore=shutil.ignore_patterns("*.log", "*.lock"))
        target = out / f"{name}.txt"
        target.write_text("\n".join(read_hashes(raw)) + "\n", encoding="utf-8")
        return target, wall, cpu


def cmd_run(args) -> int:
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    failed = False
    starts = {s["after"] for s in load_scenes(None).values() if "after" in s}
    for name, scene in load_scenes(args.only).items():
        runs = []
        for n in range(args.times):
            path, wall, cpu = run_scene(args, name, scene, out, keep_save=name in starts and n == 0)
            if args.times > 1:
                keep = out / f"{name}.run{n + 1}.txt"
                path.replace(keep)
                path = keep
            runs.append(path)
            print(f"{name}: {scene['retraces']} retraces in {wall:.1f} s, CPU {cpu:.1f} s -> {path}")
        for other in runs[1:]:
            same, text = compare_lines(read_hashes(runs[0]), read_hashes(other))
            print(f"{name}: run 1 and {other.name}: {text}")
            failed |= not same
        if args.times > 1:
            shutil.copyfile(runs[0], out / f"{name}.txt")
    return 1 if failed else 0


def cmd_compare(args) -> int:
    a, b = Path(args.a), Path(args.b)
    pairs = []
    if a.is_dir() and b.is_dir():
        for f in sorted(a.glob("*.txt")):
            if ".run" not in f.name and (b / f.name).exists():
                pairs.append((f.stem, f, b / f.name))
        if not pairs:
            sys.exit("no scene's hashes in both folders")
    else:
        pairs.append((a.name, a, b))
    failed = False
    for name, x, y in pairs:
        same, text = compare_lines(read_hashes(x), read_hashes(y))
        print(f"{name}: {text}")
        failed |= not same
    return 1 if failed else 0


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--game", required=True)
    r.add_argument("--disc", required=True)
    r.add_argument("--save", required=True)
    r.add_argument("--out", required=True)
    r.add_argument("--only")
    r.add_argument("--times", type=int, default=1)
    c = sub.add_parser("compare")
    c.add_argument("a")
    c.add_argument("b")
    args = p.parse_args()
    return cmd_run(args) if args.cmd == "run" else cmd_compare(args)


if __name__ == "__main__":
    sys.exit(main())
