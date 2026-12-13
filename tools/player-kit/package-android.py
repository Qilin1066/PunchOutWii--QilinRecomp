#!/usr/bin/env python3
"""Package the cross-built Android runtime; no game data or generated code.

The kit: the Gradle project (android/), the runtime
(lib/libpunchout_android_kit.a, from the build's android-kit), the headers the
lifted code includes, the library plan (plan.tsv), the game's description as
the desktop launcher has it (game.txt, from games.sh's write_game_txt:
--game-txt), SDL's Java activity and Gradle's wrapper (--sdl), and the
licences (--licenses).
"""
import argparse
from pathlib import Path
import re
import shutil
import tempfile
import zipfile


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("build", type=Path)
    p.add_argument("--sdl", type=Path, required=True)
    p.add_argument("--game-txt", type=Path, required=True, help="game.txt, as write_game_txt wrote it")
    p.add_argument("--licenses", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    a = p.parse_args()
    root = Path(__file__).resolve().parents[2]
    version = re.search(r"project\(PunchOutWiiQilinRecomp VERSION ([0-9.]+)", (root / "CMakeLists.txt").read_text())[1]
    with tempfile.TemporaryDirectory() as temporary:
        kit = Path(temporary) / f"PunchOutWii--QilinRecomp-{version}-android-arm64"
        shutil.copytree(root / "tools/player-kit/android", kit, ignore=shutil.ignore_patterns(
            "__pycache__", ".gradle", "build", "generated", "local.properties", "*.apk", "*.aab", "*.keystore", "*.jks"))
        shutil.copytree(a.build / "android-kit/lib", kit / "lib")
        shutil.copytree(root / "runtime/include", kit / "include")
        shutil.copy2(root / "data/R7PP01/plan.tsv", kit / "plan.tsv")
        shutil.copy2(a.game_txt, kit / "game.txt")
        shutil.copytree(a.sdl / "android-project/app/src/main/java/org", kit / "app/src/main/java/org")
        for name in ("gradlew", "gradlew.bat", "gradle"):
            src, dst = a.sdl / "android-project" / name, kit / name
            shutil.copytree(src, dst) if src.is_dir() else shutil.copy2(src, dst)
        properties = kit / "gradle/wrapper/gradle-wrapper.properties"
        properties.write_text("distributionBase=GRADLE_USER_HOME\ndistributionPath=wrapper/dists\n"
                              "distributionUrl=https\\://services.gradle.org/distributions/gradle-8.12-bin.zip\n"
                              "distributionSha256Sum=7a00d51fb93147819aab76024feece20b6b84e420694101f276be952e08bef03\n"
                              "zipStoreBase=GRADLE_USER_HOME\nzipStorePath=wrapper/dists\n")
        shutil.copytree(a.licenses, kit / "LICENSES")
        shutil.copy2(root / "LICENSE", kit / "LICENSE.txt")
        (kit / "VERSION").write_text(version + "\n")
        a.output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".qilin-package-", dir=a.output.parent) as archive_dir:
            archive = Path(archive_dir) / "package.zip"
            with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as z:
                for path in sorted(kit.rglob("*")):
                    if path.is_file():
                        z.write(path, path.relative_to(kit.parent))
            archive.replace(a.output)
    print(a.output)


if __name__ == "__main__":
    main()
