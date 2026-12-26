#!/bin/bash
# Builds the Android APK that recompiles the player's own extracted disc on the
# phone: the game's runtime and the recompiler cross-built for Android (ARM64),
# zig's compiler for ARM64 Linux to compile the generated code there, and the
# app (tools/player-kit/android, with package-android.py's device builder) that
# runs them (DeviceBuild.java).
#
#   build-android-apk.sh <version> <output folder>
#
# Writes <PACKAGE>-<version>-android.apk (ARM64, release, signed when QILIN_KEYSTORE is set) and
# <PACKAGE>-<version>-android-selftest.apk (x86_64, debug: CI's emulator check,
# LauncherActivity's qilin.selftest extra, which runs without ARM translation;
# under it zig's static compiler doesn't start) to the output folder.
#
# Environment:
#   ANDROID_HOME   the Android SDK, with build-tools 35.0.0 and platform 35
#   ANDROID_NDK    NDK r29 (29.0.14206865), the one the runtime is built with
#   DEVICE_ZIG     zig 0.17.1's executable for aarch64 Linux, in its unpacked release
#                  (its lib/include beside it; checked by package-android.py)
#   DEVICE_ZIG_X86_64  the same for x86_64 Linux, for the self-test APK
#   QILIN_KEYSTORE, QILIN_KEYSTORE_PASSWORD, QILIN_KEY_ALIAS, QILIN_KEY_PASSWORD
#                  the release key (app/build.gradle); unset, the release APK is unsigned
set -euo pipefail
[ $# = 2 ] || { echo "usage: $0 <version> <output folder>" >&2; exit 2; }
version=$1; out=$(mkdir -p "$2" && cd "$2" && pwd)
root=$(cd "$(dirname "$0")/../.." && pwd)
here=$root/tools/player-kit
builds=${QILIN_ANDROID_BUILD:-$root/build-android}

# This project's part: the kit's targets (the runtime, linked whole as a check, and
# the recompiler), the game's description for package-android.py and the app's names.
. "$here/games.sh"
kit_targets="punchout_android_link_check qilin"
apk_games=punchout
game_descriptions() {
    mkdir -p "$1"
    write_game_txt "$1/game.txt" punchout android-ndk
    descriptions=(--game-txt "$1/game.txt")
}
game_properties() { properties=("-PqilinGame=$1" "-PqilinTitle=$FULL_TITLE"); }
apk_name() { echo "$PACKAGE-$version-android.apk"; }
# Gradle's licence, as the PC kit's (player-kit-android.yml)
gradle_licence() {
    bash "$here/fetch-pinned.sh" https://raw.githubusercontent.com/gradle/gradle/v8.12.0/LICENSE "$1/Gradle-LICENSE.txt" \
      9536d88ea948603d18e232a13f5958d67807cd80828036b082bff171d2cf0703
}
case $version in
    *[!0-9.]*|"") code=1 ;;  # a development build
    # (In base ten: a part with a leading zero, "0.13.08", was read as octal and stopped the build;
    # a fourth part landed in patch as "3.4".)
    *) IFS=. read -r major minor patch extra <<< "$version"
       if [ -n "$extra" ] || [ "${minor:-0}" -ge 1000 ] 2>/dev/null || [ "${patch:-0}" -ge 1000 ] 2>/dev/null; then
           echo "version $version: an Android versionCode needs major.minor.patch with minor and patch under 1000" >&2; exit 1
       fi
       code=$(( 10#${major:-0} * 1000000 + 10#${minor:-0} * 1000 + 10#${patch:-0} )) ;;
esac

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT

# The Android project for one ABI, its runtime built and its kit unpacked in
# $stage/project-<abi>: kit <abi> <zig>
kit() {
    abi=$1; zig=$2
    build=$builds/$abi
    "$here/try-again.sh" cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-33 -DANDROID_STL=c++_static \
        -DQILIN_PLAYER_KIT=ON -DQILIN_WERROR=ON
    # shellcheck disable=SC2086
    cmake --build "$build" --target $kit_targets --parallel "$(nproc)"
    for g in $apk_games; do checked=$build/lib${g}_android_link_check.so; python3 "$here/check-android-libs.py" --ndk "$ANDROID_NDK" --abi "$abi" "$checked"; done
    python3 "$here/check-kit-includes.py" "$root/runtime/include"
    licences=$stage/licences-$abi
    rm -rf "$licences"
    (. "$here/licenses.sh"; project_licenses "$licences")
    gradle_licence "$licences"
    rm -rf "$stage/kit-$abi" "$stage/project-$abi"
    game_descriptions "$stage/games-$abi"
    python3 "$here/package-android.py" "$build" --sdl "$build/_deps/sdl3-src" --licenses "$licences" \
        ${descriptions[@]+"${descriptions[@]}"} \
        --ndk "$ANDROID_NDK" --device-zig "$zig" --abi "$abi" --output "$stage/kit-$abi.zip"
    mkdir "$stage/kit-$abi"
    (cd "$stage/kit-$abi" && unzip -q "$stage/kit-$abi.zip")
    mv "$stage/kit-$abi"/* "$stage/project-$abi"
    project=$stage/project-$abi
    if [ "$abi" = x86_64 ]; then  # the self-test APK: its tracer, for a program the system call filter stops
        "$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android33-clang" -O2 -Wall -Werror \
            "$here/android/selftest-trace.c" -o "$project/device-builder/jniLibs/x86_64/libqilin_trace.so"
    fi
    chmod +x "$project/gradlew"
}

# One game's APK from the project for an ABI, built with gradle's tasks: apk <abi> <game> <tasks...>
apk() {
    abi=$1; g=$2; shift 2
    game_properties "$g"
    (cd "$stage/project-$abi" && "$here/try-again.sh" ./gradlew --no-daemon --max-workers 2 -PqilinDeviceBuilder=device-builder \
        ${properties[@]+"${properties[@]}"} -PqilinVersion="$version" -PqilinVersionCode="$code" \
        -PqilinNdk="$ANDROID_NDK" -PqilinAbi="$abi" "$@")
}

kit arm64-v8a "$DEVICE_ZIG"
apks=$stage/project-arm64-v8a/app/build/outputs/apk
for g in $apk_games; do
    rm -rf "$apks"
    apk arm64-v8a "$g" assembleRelease
    release=$apks/release/app-release.apk
    [ -f "$release" ] || release=$apks/release/app-release-unsigned.apk
    name=$(apk_name "$g")
    cp "$release" "$out/$name"
    # (As merged: a library's own manifest can bring permissions along.)
    asked=$("$ANDROID_HOME/build-tools/35.0.0/aapt2" dump permissions "$out/$name" | tr -d '\r' | sed '/^package: /d')
    asked=$(printf '%s\n' "$asked" | sed "s/^uses-permission: name='android\.permission\.\(.*\)'\$/\1/" | LC_ALL=C sort | tr '\n' ' ')
    [ "$asked" = "FOREGROUND_SERVICE FOREGROUND_SERVICE_DATA_SYNC POST_NOTIFICATIONS VIBRATE WAKE_LOCK " ] || { echo "the APK asks for other permissions than its manifest's: $asked" >&2; exit 1; }
    "$ANDROID_HOME/build-tools/35.0.0/zipalign" -c -P 16 4 "$out/$name"
    if [ -n "${QILIN_KEYSTORE:-}" ]; then
        "$ANDROID_HOME/build-tools/35.0.0/apksigner" verify --print-certs "$out/$name"
    fi
done
# The self-test: the toolchain is the same for every game, so one game's APK checks it.
kit x86_64 "$DEVICE_ZIG_X86_64"
set -- $apk_games
apk x86_64 "$1" assembleDebug
cp "$stage/project-x86_64/app/build/outputs/apk/debug/app-debug.apk" "$out/$PACKAGE-$version-android-selftest.apk"
ls -l "$out"
