#!/usr/bin/env python3
"""One Windows download: Android runtime, the desktop recompiler and the build UI."""
import argparse
from pathlib import Path
import shutil
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent / "android"))
from android_setup import extract_zip, SETUP, TOOLS


def tools_version_matches(tools, version):
    """Whether the desktop tools are this kit's version: qilin.exe holds "qilin <version>" (its
    --version text, compiled in). The VERSION written beside them was the kit's own, so setup's
    check that the tools match the kit always passed, whichever tools were packed."""
    marker = b"qilin " + version.encode("ascii") + b"\x00"
    return all(marker in (tools / (name + ".exe")).read_bytes() for name in TOOLS if name == "qilin")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kit", type=Path)
    parser.add_argument("--tools", type=Path, required=True)
    parser.add_argument("--builder", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        extract_zip(args.kit, root)
        folders = list(root.iterdir())
        if len(folders) != 1 or not folders[0].is_dir():
            raise RuntimeError("Expected one Android kit folder.")
        kit = folders[0]
        version = (kit / "VERSION").read_text().strip()
        if not tools_version_matches(args.tools, version):
            raise RuntimeError(f"{args.tools / 'qilin.exe'} isn't version {version}, the Android kit's: build both from one checkout")
        desktop = kit / "desktop-tools"
        desktop.mkdir()
        for name in TOOLS:
            shutil.copy2(args.tools / (name + ".exe"), desktop / (name + ".exe"))
        (desktop / "VERSION").write_text(version + "\n")
        shutil.copy2(args.builder, kit / SETUP)
        source = Path(__file__).resolve().parent / "android-builder"
        shutil.copytree(source, kit / "builder-source")
        name = "Punch-Out Android setup"
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".qilin-package-", dir=args.output.parent) as archive_dir:
            archive = Path(archive_dir) / "package.zip"
            with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as output:
                for path in sorted(kit.rglob("*")):
                    if path.is_file():
                        output.write(path, Path(name) / path.relative_to(kit))
            archive.replace(args.output)


if __name__ == "__main__":
    main()
