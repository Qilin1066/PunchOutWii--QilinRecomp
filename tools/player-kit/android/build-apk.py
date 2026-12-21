#!/usr/bin/env python3
"""Build a personal APK from an Android kit, desktop kit, and player's extracted disc."""
import argparse
import json
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

# This download's names: the setup program, the runtime's archive in lib/.
SETUP = "Set up Punch-Out for Android.exe"
KIT_LIBRARY = "libpunchout_android_kit.a"
# What a build copies from the kit (where present), and what its fingerprint covers.
KIT_FOLDERS = ("app", "gradle", "lib", "include", "games", "plans")
KIT_FILES = ("VERSION", "game.txt", "plan.tsv", "build.gradle", "settings.gradle", "gradle.properties")


def run(args, **kwargs):
    print("Running:", Path(str(args[0])).name, flush=True)
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def file_path(path):
    value = str(Path(path).absolute())
    if os.name == "nt" and not value.startswith("\\\\?\\"):
        value = "\\\\?\\UNC\\" + value[2:] if value.startswith("\\\\") else "\\\\?\\" + value
    return Path(value)


def game_folder(folder):
    """The extracted disc: the folder holding sys and files, or the DATA folder inside it."""
    folder = Path(folder)
    return folder / "DATA" if (folder / "DATA/sys/main.dol").is_file() else folder


def read_games(kit):
    """The games this kit builds: game.txt, with each games/<game>.txt over it (the desktop launcher's files)."""
    def parse(path):
        values = {}
        for line in path.read_text(encoding="utf-8").splitlines():
            if "=" in line and not line.lstrip().startswith("#"):
                key, value = line.split("=", 1)
                values[key.strip()] = value.strip()
        return values
    base = parse(Path(kit) / "game.txt")
    folder = Path(kit) / "games"
    if not folder.is_dir():
        return [base]
    return [dict(base, **parse(path)) for path in sorted(folder.glob("*.txt"))]


def command(template, game, values):
    """A game.txt command: its words, each with {name} and {game:key} filled in (paths may have spaces)."""
    words = []
    for word in template.split():
        word = re.sub(r"\{game:(\w+)\}", lambda m: game.get(m[1], ""), word)
        for name, value in values.items():
            word = word.replace("{" + name + "}", str(value))
        words.append(word)
    return words


def identify(kit, qilin, disc):
    """The game the extracted disc is, as `qilin identify` says: (game, None), or (None, the reason)."""
    reasons = []
    for game in read_games(kit):
        args = command(game["identify"], game, dict(qilin=qilin, input=disc))
        result = subprocess.run(args, capture_output=True, text=True, encoding="utf-8",
                                creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        try:
            answer = json.loads(result.stdout)
        except ValueError:
            reasons.append("The disc-checking tool could not read the folder. " + result.stderr.strip()[-500:])
            continue
        if result.returncode == 0 and answer.get("ok"):
            return game, None
        reasons.append(answer.get("message", "this is not a supported disc"))
    return None, (reasons[-1] if len(reasons) == 1 else " / ".join(dict.fromkeys(reasons)))


def apk_name(game):
    return re.sub(r"[^A-Za-z0-9]", "", game["title"]) + "-Android.apk"


def fingerprint(kit, disc, tools):
    kit = file_path(kit)
    h = hashlib.sha256()
    for name in KIT_FOLDERS:
        for path in sorted((kit / name).rglob("*")):
            if path.is_file():
                h.update(path.relative_to(kit).as_posix().encode("utf-8"))
                h.update(path.read_bytes())
    for name in KIT_FILES:
        if (kit / name).is_file():
            h.update(name.encode("utf-8"))
            h.update((kit / name).read_bytes())
    dol = game_folder(disc) / "sys/main.dol"
    stat = dol.stat()
    return dict(schema=1, kit=h.hexdigest(), disc=str(disc), size=stat.st_size,
                modified=stat.st_mtime_ns, tools=str(tools))


def generated_hash(folder):
    h = hashlib.sha256()
    for path in sorted(folder.rglob("*")):
        if path.is_file():
            h.update(path.relative_to(folder).as_posix().encode("utf-8"))
            h.update(path.read_bytes())
    return h.hexdigest()


def remove_generated(folder, work):
    # Only this builder's generated directory, never a junction out of it.
    if (folder.name != "generated" or folder.parent.resolve() != work.resolve() or
            folder.is_symlink() or (hasattr(folder, "is_junction") and folder.is_junction()) or
            not folder.resolve().is_relative_to(work.resolve())):
        raise RuntimeError("Refusing to remove a generated folder outside this build.")
    shutil.rmtree(folder)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("disc", type=Path, help="your extracted disc's folder (holding sys and files, or DATA)")
    p.add_argument("--tools", required=True, type=Path, help="kit/ from the matching desktop download")
    p.add_argument("--work", required=True, type=Path, help="a new, writable folder for the Android project")
    p.add_argument("--jobs", type=int, default=2, help="parallel compiles (about 2.4 GB RAM each; default 2)")
    p.add_argument("--resume", action="store_true", help="resume only a build created by this version of the script")
    p.add_argument("--ndk", type=Path, help="optional standalone NDK r29 folder (otherwise SDK Manager's NDK)")
    a = p.parse_args()
    kit = Path(__file__).resolve().parent
    tools, work = a.tools.resolve(), a.work.resolve()
    disc = game_folder(a.disc.resolve())
    if not (disc / "sys/main.dol").is_file():
        p.error("choose your extracted disc's folder: the one holding sys and files (Dolphin: Extract Entire Disc)")
    if a.jobs < 1:
        p.error("--jobs must be at least 1")
    if work.is_relative_to(kit):
        p.error("choose a build folder outside the downloaded kit")
    qilin = tools / ("qilin.exe" if os.name == "nt" else "qilin")
    if not qilin.is_file():
        p.error("--tools must contain qilin from the desktop kit")
    if not (tools / "VERSION").is_file() or not (kit / "VERSION").is_file():
        p.error("use the complete Android and desktop kits, including their VERSION files")
    if (tools / "VERSION").read_text().strip() != (kit / "VERSION").read_text().strip():
        p.error("the desktop and Android kits must have the same version")
    # Which game, before lifting or compiling anything.
    game, reason = identify(kit, qilin, disc)
    if not game:
        p.error(reason or "this is not a supported disc")
    if not (kit / "lib" / ("lib" + game["game"] + ".a")).is_file() and len(read_games(kit)) > 1:
        p.error("this kit has no runtime for " + game["title"])
    env = os.environ.copy()
    env["CMAKE_BUILD_PARALLEL_LEVEL"] = str(a.jobs)
    java_home = env.get("JAVA_HOME")
    sdk = env.get("ANDROID_HOME") or env.get("ANDROID_SDK_ROOT")
    # (Named: on Linux or macOS, following the manual steps, "open the setup .exe" helped nobody.)
    missing = [name for name, value in (("JAVA_HOME (a JDK 17)", java_home), ("ANDROID_HOME (the Android SDK)", sdk)) if not value]
    if missing:
        raise RuntimeError("Set " + " and ".join(missing) + " (README.txt, the manual build), or on Windows open " + SETUP +
                           " to prepare this PC.")
    java = Path(java_home) / "bin" / ("java.exe" if os.name == "nt" else "java")
    if not java.is_file():
        raise RuntimeError("Java was not found in JAVA_HOME (" + java_home + "): set it to a JDK 17, or on Windows click "
                           "Install dependencies in " + SETUP + ".")
    identity = fingerprint(kit, disc, tools)
    marker = work / ".qilin-android-build.json"
    if work.exists() and any(work.iterdir()):
        if not a.resume or not marker.is_file():
            p.error("choose a new build folder, or use --resume with a folder created by this builder")
        if json.loads(marker.read_text(encoding="utf-8")) != identity:
            p.error("this build folder belongs to a different disc or kit; choose a new folder")
    else:
        work.mkdir(parents=True, exist_ok=True)
        marker.write_text(json.dumps(identity, sort_keys=True), encoding="utf-8")
    # Retry repairs a cancelled copy, without overwriting another kit's build.
    for name in KIT_FOLDERS + KIT_FILES:
        src, dst = kit / name, work / name
        if not src.exists():
            continue
        if not dst.resolve().is_relative_to(work):
            raise RuntimeError("A project folder points outside this build. Choose a new build folder.")
        shutil.copytree(file_path(src), file_path(dst), dirs_exist_ok=True) if src.is_dir() else shutil.copy2(src, dst)
    generated = work / "generated"
    complete = work / ".qilin-generated.json"
    valid = (generated.is_dir() and complete.is_file() and
             complete.read_text(encoding="utf-8") == generated_hash(generated))
    if not valid:
        print("Reading and recompiling your disc (no upload)...", flush=True)
        with tempfile.TemporaryDirectory(prefix=".qilin-generated-", dir=work) as temporary:
            stage = Path(temporary)
            # The desktop launcher's steps for this game (game.txt's step.1, step.2...), with this kit.
            steps = sorted((k for k in game if re.fullmatch(r"step\.\d+", k)), key=lambda k: int(k[5:]))
            for step in steps:
                run(command(game[step], game, dict(qilin=qilin, input=disc, gen=stage, kit=work)))
            if not list(stage.glob("*.hpp")) or not list(stage.rglob("*.cpp")):
                raise RuntimeError("The game could not be prepared. Click Create Android app to retry.")
            digest = generated_hash(stage)
            if generated.exists():
                remove_generated(generated, work)
            # TemporaryDirectory removes its old, now absent name on exit.
            stage.rename(generated)
            complete.write_text(digest, encoding="utf-8")
    else:
        print("Reusing the completed recompilation; resuming the Android build...", flush=True)
    version = (work / "VERSION").read_text().strip()
    # Java directly also works with the portable Python distribution and paths
    # containing spaces, ampersands or non-ASCII characters: no shell/.bat.
    gradle = [java, "-Dfile.encoding=UTF-8", "-Dorg.gradle.appname=gradlew", "-classpath",
              work / "gradle/wrapper/gradle-wrapper.jar", "org.gradle.wrapper.GradleWrapperMain",
              "--no-daemon", "--max-workers", str(a.jobs), "-PqilinJobs=" + str(a.jobs),
              "-PqilinVersion=" + version,
              "-PqilinGame=" + game["game"], "-PqilinTitle=" + game["title"]]
    if a.ndk:
        gradle.append("-PqilinNdk=" + str(a.ndk.resolve()))
    run(gradle + ["assembleRelease"], cwd=work, env=env)
    apk = work / "app/build/outputs/apk/release/app-release.apk"
    if not apk.is_file():
        raise RuntimeError("Gradle returned successfully but did not produce the APK")
    destination = work / apk_name(game)
    temporary = destination.with_suffix(".apk.new")
    shutil.copy2(apk, temporary)
    temporary.replace(destination)
    print(f"\nYour Android app: {destination}\nCopy this file to your phone and tap it to install.\n"
          f"Copy your extracted disc's folder to the phone too, open {game['title']}, choose that folder, then tap Play.")
    print("Keep the APK and generated sources private: they contain code from your disc.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError, RuntimeError) as e:
        sys.exit(str(e))
