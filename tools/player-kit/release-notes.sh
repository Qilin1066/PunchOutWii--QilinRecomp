#!/bin/sh
# The text of a release's page, the same whichever system's workflow makes
# the release first:
#   tools/player-kit/release-notes.sh <version>
set -eu
[ $# -eq 1 ] && [ -n "$1" ] || { echo "usage: release-notes.sh <version, as 1.2.3>" >&2; exit 2; }
version=${1#v}  # (the tag itself, v1.2.3, given: the downloads' names have no v)
cat <<TEXT
You need your own copy of the game: Punch-Out!!, the Europe/Australia release (disc R7PP01, revision 1). Another release (the USA's R7PE01, for example) is recognised but can't be built yet: it needs a library plan of its own (see the README). The disc can be an image (.rvz, .wia, .wbfs, .iso, .gcz or .ciso) or the folder you extracted it into with Dolphin (the one holding sys and files). The download reads .rvz and .wia itself; for the encrypted .wbfs, .iso, .gcz and .ciso, the launcher on Windows downloads Dolphin's disc tool once and runs it in the background; on Linux it uses an installed Dolphin; on a Mac, convert the image to .rvz in Dolphin first, or extract the disc there. Nothing is uploaded. On Linux, those four need an installed Dolphin (Flatpak or your distribution's package), or convert the image to .rvz once (Dolphin: right-click the game, Convert File). Choose it in the launcher (or drag it onto the window); the first start builds the game from it in a few minutes (longer on a Raspberry Pi). No game data is in the downloads.

- Windows: PunchOutWii--QilinRecomp-$version-windows-x64.zip. Unzip it, open the folder and double-click Play Punch-Out.exe.
- Linux: PunchOutWii--QilinRecomp-$version-linux-x86_64.tar.gz, or -linux-arm64.tar.gz for ARM computers such as a Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS only). Unpack it and double-click Play Punch-Out.
- Mac (macOS 14.5 or newer, Apple silicon or Intel): PunchOutWii--QilinRecomp-$version-macos.dmg. Open it and drag Punch-Out.app onto Applications, then open it. The app isn't signed by an Apple developer account, so the first time macOS stops it: open System Settings, Privacy & Security, click Open Anyway beside "Punch-Out was blocked" and confirm; macOS asks only once. The game is compiled with Apple's own compiler: if the Mac doesn't have Apple's command line tools yet, the app offers Apple's installer.
- Android (experimental: Android 13 or newer, an ARM64 phone or tablet with a Vulkan 1.3 driver): PunchOutWii--QilinRecomp-$version-android.apk. Install it on the phone (Android asks you to allow installs from your browser or file manager), choose your disc image (.rvz or .wia) or your extracted disc's folder (the one holding sys and files) and tap Build game: the phone builds the game from your disc with the compiler the app carries, which takes a while and needs several GB of free space. Then tap Play.

Changes: CHANGELOG.md.
TEXT
