Punch-Out!! for Android: setup guide
====================================

Built from your own disc: the Europe/Australia release, R7PP01, revision 1.

START HERE: ON YOUR WINDOWS PC
Requires a 64-bit Intel/AMD Windows PC, an internet connection, several GB
of free storage, and your own disc extracted to a folder with Dolphin
(right-click the game, Properties, Filesystem, right-click the disc,
Extract Entire Disc). Your phone needs Android 13+, ARM64 and a Vulkan 1.3
GPU driver. This is an experimental Android build; physical-device testing
is needed.

1. Download the release's android-setup-windows-x64.zip and extract the
   WHOLE ZIP. Open "Set up Punch-Out for Android.exe".
2. Choose your extracted disc's folder (the one holding sys and files, or
   the DATA folder inside it). The disc is checked before anything is built.
3. Click Create Android app. Missing tools are installed automatically: the
   first setup downloads Python, Java and the Android build tools from their
   official sources; allow time for it to finish.
4. When the app is ready, click Save Android app (PunchOut-Android.apk),
   then copy it AND your extracted disc's folder to your phone.
5. On the phone, tap the APK to install it. Allow installation from your
   file manager if Android asks.
6. Open the game on the phone, tap Choose game folder and select the folder
   you copied. Wait for the copy to finish, then tap Play.

The PC creates the Android app; the phone installs and plays it.
Your game and the finished app stay local. No game data is uploaded.

OPTIONAL: INSTALL BY USB
After creating the app, connect one phone, enable USB debugging in its
Developer options and accept the phone's authorisation prompt. Click Install
by USB in the Windows window. Then open the game on the phone and choose
its folder as above. Save Android app is the simpler file-copy option.

IF YOU STOP OR SOMETHING FAILS
Your game selection is remembered. Click Try again (the Create Android app
button, renamed after a failure) to retry;
completed work is reused. New discs and kit versions get their own build
folder automatically. Options & build details contains logs, manual
Install dependencies, a custom build-folder option and the build-job limit.
Use one build job on a low-memory PC (about 2.4 GB RAM per compiler job).
If reporting a problem, include the log and say which step stopped.

PLAYING ON YOUR PHONE
Use touch controls or connect a controller. The touch controls are the Wii
Remote held sideways, as the game is played: the stick on the left is the
cross pad (left and right dodge, up blocks, down ducks), 1 and 2
on the right punch with the left and right hand, A above them throws a star
punch, and -, Home and + are along the top. A touch on the picture moves the
pointer only; switch Tap to A to have it press A as well. Tap Settings in-game, or go Back, for the touch-operated
settings menu, which has Quit the game too. The touch controls step aside while you use a controller and come back at the
next touch; the start screen sets their size and opacity, or switches them off. Controls & setup
help has the details. The game's reset, and restoring a save, close the
game for a moment; it opens again by itself.

MANUAL BUILD: WINDOWS, LINUX OR MACOS
Advanced users can download android-arm64.zip instead of the Windows setup.
1. Unpack the matching desktop release. Its kit/ folder supplies qilin.
   Use the same kit version on both.
2. Install Python 3.10+, JDK 17 and the Android SDK tools: Platform 35,
   Build Tools 35.0.0, NDK 29.0.14206865 and CMake 3.31.6. Set ANDROID_HOME
   and JAVA_HOME. Gradle 8.12 downloads on the first build. A separate NDK
   r29 can be supplied with --ndk.
3. From the folder containing build-apk.py:
   python build-apk.py "/path/to/extracted disc" --tools "/path/to/desktop/kit" --work "/path/to/android-build"
   Choose a new/empty build folder. To retry, add --resume with the same
   disc, kit and folder. --jobs 1 reduces memory use.
4. Your finished app is android-build/PunchOut-Android.apk. Install it on your phone, choose the same extracted
   disc's folder in the app and tap Play.

BUILDS, UPDATES AND PRIVACY
Build folders and verified tools live under
%LOCALAPPDATA%/qilin/punchout-android-builder. The app is a
non-debuggable personal build signed with your PC's local Android key
(normally %USERPROFILE%/.android/debug.keystore). Keep that key for future
app updates. No shared key is supplied in the download. Generated code and
personal APKs contain your game's code: keep them private. Public downloads
contain only the runtime, setup app, tools and notices.

DOWNLOADED TOOLS
The Windows setup uses the pinned URLs and SHA-256 digests in
dependencies.json: Python from python.org, Java (Eclipse Temurin OpenJDK
17) and the Android build tools, each from its official source and under
its own terms, which stay with its installation. These dependencies are
downloaded on your PC; they are not included in the ZIP. Android's SDK
Manager verifies the packages it installs. Gradle's download also has its
pinned checksum.

REPORTING RESULTS
Use Save troubleshooting log on the start screen. Report the phone/tablet
model, Android version, chipset/GPU, driver version if known, kit version,
and what worked or failed. Test launching, the menus, a fight with the
touch controls (dodging while punching: several fingers at once),
controller input, the settings menu, background/resume,
saving, and reopening the app. The copied disc is in the app's external
files folder; saves, settings and logs are private app files, which no other
app (nor a PC over USB) can reach and Android doesn't back up: they stay when
a newer release is installed over the app, and uninstalling deletes them.
Export saves on the start screen writes them (the game's saves, its Miis,
the copies kept from before each save, and the settings) into one zip you
keep wherever you choose, before uninstalling or to keep a copy.
Import saves puts such a zip back (after reinstalling, or on another phone):
the saves it holds replace those here, and the game uses them when it next
starts. What it replaces is kept until the next import: Import saves, Undo
the last import puts it back. Remove the game from this device frees the
disc's copy and keeps the saves.

Source: https://github.com/Qilin1066/PunchOutWii--QilinRecomp
The release's matching source archive/tag includes the runtime and build
scripts; dependency versions and licences are in CMakeLists.txt and
LICENSES/. See LICENSE.txt for this project's terms; third-party components
retain their own licence terms.
