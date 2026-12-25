#!/usr/bin/env python3
"""The Android app's two processes, checked in its sources (no build, no device).

The launcher and the game run in separate processes (GameActivity's ":game",
in both kinds of APK), and each holds its own copy of a SharedPreferences
file: a setting both of them wrote, the launcher's stale copy overwrote the
game's. So the game's settings (Tap) live in a file only GameActivity writes,
and the launcher's touch switch reaches the game as an intent extra. The game's
process ends when its screen closes, after the game's own ending has been
waited for, and the launcher waits longer than that for it before the next
game starts. Back opens the game's settings menu (SDL's surface would take it
as a key of its own otherwise).
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / "tools" / "player-kit" / "android" / "app"
JAVA = APP / "src" / "main" / "java" / "io" / "github" / "qilin1066" / "punchout"


def code(path: Path) -> str:
    """The Java source without its comments."""
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def main() -> int:
    failures = []

    def check(ok: bool, what: str) -> None:
        if not ok:
            failures.append(what)

    game = code(JAVA / "GameActivity.java")
    launcher = code(JAVA / "LauncherActivity.java")
    build = code(JAVA / "DeviceBuild.java")
    manifest = (APP / "src" / "main" / "AndroidManifest.xml").read_text(encoding="utf-8")
    gradle = (APP / "build.gradle").read_text(encoding="utf-8")

    # Tap: written by the game alone, to its own file; never in the launcher.
    check("tapA" not in launcher, "LauncherActivity mentions tapA (the game's setting)")
    check(re.search(r'GAME_CONTROLS\s*=\s*"game-controls"', game) is not None, "GameActivity has no game-controls file")
    check(re.search(r'getSharedPreferences\(GAME_CONTROLS, MODE_PRIVATE\)\.edit\(\)\.putBoolean\("tapA"', game) is not None,
          "GameActivity doesn't write tapA to game-controls")
    check(re.search(r'getSharedPreferences\("controls"[^;]*\.edit\(\)', game) is None,
          "GameActivity writes the launcher's controls file")
    check(game.count(".edit()") == 1, "GameActivity writes preferences other than Tap")
    # Touch: from the launcher as an extra, not from the launcher's file.
    check(re.search(r'getIntent\(\)\.getBooleanExtra\(TOUCH, true\)', game) is not None,
          "GameActivity doesn't take touch from the intent")
    check(re.search(r'getBoolean\("touch"', game) is None, "GameActivity reads touch from preferences")
    check(re.search(r'putExtra\(GameActivity\.TOUCH,', launcher) is not None, "LauncherActivity doesn't pass touch")

    # One game process for every kind of APK, ended on finishing in all.
    activity = re.search(r'<activity android:name="\.GameActivity"[^>]*>', manifest)
    check(activity is not None and 'android:process=":game"' in activity.group(0), "GameActivity isn't in :game")
    check("qilinGameProcess" not in gradle, "build.gradle still chooses the game's process")
    destroy = re.search(r"void onDestroy\(\) \{(.*?)\n    \}", game, re.S)
    check(destroy is not None and "installed(" not in destroy.group(1) and "killProcess" in destroy.group(1),
          "GameActivity.onDestroy doesn't end the process for every APK")
    # The game's ending waited for before SDL's onDestroy (1 s, then its natives freed), and the
    # launcher's wait longer than that.
    if destroy:
        body = destroy.group(1)
        check(body.find("join(EXIT_WAIT_MS)") != -1 and body.find("join(EXIT_WAIT_MS)") < body.find("super.onDestroy()"),
              "GameActivity.onDestroy doesn't wait for the game before SDL's onDestroy")
    wait = re.search(r"EXIT_WAIT_MS\s*=\s*(\d+)", game)
    check(wait is not None and 1000 < int(wait.group(1)) <= 8000, "GameActivity.EXIT_WAIT_MS missing or out of range")
    end = re.search(r"static boolean endGameProcess\(.*?\n    \}", build, re.S)
    check(end is not None and "GameActivity.EXIT_WAIT_MS + " in end.group(0), "endGameProcess's wait isn't past the game's")
    check(end is not None and "installed(" not in end.group(0), "endGameProcess skips a kind of APK")
    check(re.search(r"DeviceBuild\.endGameProcess\(", launcher) is not None, "LauncherActivity doesn't wait for the last game's process")
    # Back: taken before SDL's surface (which holds the focus) and opening the settings menu.
    dispatch = re.search(r"boolean dispatchKeyEvent\(KeyEvent event\) \{(.*?)\n    \}", game, re.S)
    check(dispatch is not None and "KEYCODE_BACK" in dispatch.group(1) and "openSettings()" in dispatch.group(1),
          "GameActivity doesn't take Back before SDL's surface")
    check(re.search(r"void openSettings\(\) \{[^}]*nativeSettings\(\)", game) is not None, "openSettings doesn't open the menu")

    if failures:
        for failure in failures:
            print("android app:", failure, file=sys.stderr)
        return 1
    print("android app: Tap the game's own, touch passed with the game, one :game process ended in every APK, its ending waited for, Back opens the menu")
    return 0


if __name__ == "__main__":
    sys.exit(main())
