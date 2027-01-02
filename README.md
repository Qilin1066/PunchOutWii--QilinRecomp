# PunchOutWii--QilinRecomp

**Plays on Windows, macOS, Linux and iPad / iPhone (iOS).** The Mac download installs it on your iPad or iPhone. An experimental Android (ARM64) app builds the game on the phone itself from your extracted disc; physical-device testing is still needed.

A static recompilation of **Punch-Out!!** (Next Level Games / Nintendo, Wii, 2009) into portable C++23 with a Vulkan 1.3 renderer, for 64-bit Windows, Linux and macOS on x86-64 or ARM64, and for the iPad through the Mac download. Any GPU with a Vulkan 1.3 driver is in scope, down to the Raspberry Pi 4 (Mesa 24.3+). Macs run it through MoltenVK: the Mac download needs macOS 14.5 or later (it compiles the game with Apple's command line tools from Xcode 16).

> **No game data is included, and none ever will be.** You need your own copy of the game: the Europe/Australia release, disc `R7PP01`, **revision 1**. The tools read `main.dol` and the disc files from a path you give them.

## Your disc

**Expanded disc inputs.** RVZ and WIA support bzip2 compression, and the launcher accepts the extracted `DATA` folder or `sys/main.dol`. Revisions of the supported European disc can reuse its build when `main.dol` matches exactly. New executables need their own library plans.

WIA and RVZ images support bzip2 compression.

Point the launcher at the extracted folder with `sys/` and either `files/` or `root/`, or its enclosing folder if the data is in `DATA/`.

Another revision of a supported disc ID can use the existing build if its `main.dol` matches exactly. This verifies the executable. Other disc files in that revision may differ.

| Game | Release | Disc ID | Revision | Standing | `main.dol` SHA-256 |
|---|---|---|---|---|---|
| Punch-Out!! | Europe, Australia | `R7PP01` | 1 | **supported**: played and checked | `6ae3388ff644758f030bb28de28f898885dc7c2da76bff082faae9eb60e66137` |
| Punch-Out!! | USA | `R7PE01` | any | **recognised**: not officially supported, not yet buildable | not yet known |
| Punch-Out!! | another region or a revision with a different executable | `R7P..` | any | not officially supported, and not buildable yet | |

The European release is the one this port is made from and played on. Any other build of the game (the USA's R7PE01, Japan's R7PJ01, another revision) is **not officially supported**: `qilin identify` names it with its disc ID, revision and `main.dol`'s SHA-256 and SHA-1, and looks for every place the runtime uses in its `main.dol` by its shape (`qilin sdk main.dol` lists them). It can't be built yet, because it needs a library plan of its own, made from its `main.dol` (`data/<disc ID>_<revision>/plan.tsv`, with `tools/analysis/identify_libraries.py --plan-out`): until someone makes one, such a disc is named as recognised but not yet supported. Once a plan is in `data/`, identify takes the disc (`"checked": false`) and the download lifts it with its own plan (`qilin lift --plans kit/plans`); a place its shape isn't found for stops the lift and names it. Please report a USA or other disc with its SHA-256.

- **Saves are shared:** every region's disc keeps its save in one folder, `nand/title/00010000/52375050` (the European disc's), so a save made with one release is there with another.
- **Language:** the game's language follows the disc: the European disc's five (English, German, French, Spanish, Italian), the USA disc's English, French and Spanish (the console's language in the settings, when the disc has it). The console's region, video (NTSC, or PAL in EuRGB60) and area come from the disc ID too.
- **60 Hz everywhere:** every region's disc runs at 60 Hz, a European console in EuRGB60, as a modern television takes it.

- **File types:** a disc image (`.rvz`, `.wia`, `.wbfs`, `.iso`, `.gcz` or `.ciso`), or the folder you extracted the disc into with Dolphin (the one holding `sys` and `files`). Nothing to install, and nothing is uploaded.
- **How they are read:** `.rvz` and `.wia` images keep the game's data unencrypted, and this download reads them itself; for the encrypted ones (`.wbfs`, `.iso`, `.gcz`, `.ciso`), which this project never decrypts, the launcher downloads Dolphin's disc tool once (Dolphin 2609 from dolphin-emu.org, checked against its SHA-256 and kept in `qilin/tools` in your data folder for every QilinRecomp game) and runs it in the background, Dolphin being free software under the [GPL, version 2 or later](https://github.com/dolphin-emu/dolphin/blob/master/COPYING) ([source](https://github.com/dolphin-emu/dolphin)) and no part of this download. That is on Windows. On Linux, which has no Dolphin download to fetch, those four need an installed Dolphin (Flatpak or your distribution's package). On a Mac, whose Dolphin comes without the disc tool, convert the image to `.rvz` once (Dolphin: right-click the game, Convert File), or extract the disc in Dolphin; both work on Linux too.
- **From your own console:** dump your disc with your Wii as in [Dolphin's guide to ripping games](https://dolphin-emu.org/docs/guides/ripping-games/) (Dolphin's Properties, Info tab, shows the disc's ID and revision).
- **Checking a dump:** the launcher checks it when you choose it, and so can you, in the download folder: `kit\qilin.exe identify <image or folder> --json --build "Punch-Out!! (Europe, Australia)"` (`kit/qilin` on Linux and macOS). An image is checked by its disc header (ID and revision), the unpacked disc by `sys/main.dol`'s SHA-256 (above). The right disc says `This is Punch-Out!! (Europe, Australia), disc R7PP01 revision 1: the right disc.`; anything else says what it is and what is needed, for example `This is Punch-Out!! (North America), disc R7PE01 revision 0, a WBFS image: a build that isn't officially supported (this project supports Punch-Out!! (Europe, Australia), disc R7PP01 revision 1). It is recognised, but can't be built yet: it needs a library plan of its own (data/R7PE01_00/plan.tsv, ...)`. An unpacked disc's answer also gives its `main.dol`'s SHA-256 and SHA-1 and whether every place the runtime uses was found in it. The revision is the disc header's (`disc/header.bin` in Dolphin's layout, or the image's header): the European revision 1 disc's partition `sys/boot.bin` says 0.

## Features

**Picture**

- **Ultrawide:** the game's own 16:9 and beyond it, 21:9, 32:9 or anything up to 4:1, or the screen's own; fights show more of the ring at the sides, with the HUD at the edges, in the middle or stretched, and moved in from the screen's edges by up to a quarter each way if you like.
- **Higher resolution:** the game drawn at 1x to 8x the Wii's 640x528, or at whatever fills the screen line for line.
- **Anti-aliasing and upscaling:** multisample anti-aliasing (MSAA, 2x, 4x or 8x: polygons' and alpha-tested cut-outs' edges smoothed), SMAA, AMD FSR 1 upscaling with adjustable sharpening, and AMD FSR 3 (temporal anti-aliasing and upscaling of the 3D scene, and its frame generation for the pictures between frames) at internal resolutions of 2x and up.
- **Sharper textures and colour:** anisotropic filtering up to 16x, and 24-bit colour in place of the console's 18-bit dither.
- **Texture packs:** replacement textures as PNG files at any size, with a dump of the game's own to start from and a reload while the game runs.
- **Picture size and look:** whole multiples for the sharpest picture, fit or fill, and an optional CRT look with raster lines and phosphor stripes.

**Performance**

- **High frame rates:** your display's own refresh (120, 144 Hz and above) or unlimited, with pictures drawn between the game's frames; the fight's timing stays the game's own 60 steps a second.
- **Even frame pacing:** switches a 144 or 165 Hz display to a multiple of 60 Hz in full screen, or follows a G-Sync, FreeSync or VRR display.

**Play**

- **Controllers:** any gamepad, or the keyboard and mouse, in place of a sideways Wii Remote, every button rebound by pressing, with rumble and the Wii Remote speaker's sounds through the PC.
- **Two players:** Head-to-Head with a second controller.
- **Save protection:** the newest five earlier copies of each changed save, and the newest of each of the seven days before them, restored from the menu.
- **Settings menu:** in the game (F1 or Esc), pausing it, for the options above (24-bit colour, and aspect ratios other than the menu's, such as 24:10, are set in `punchout.ini`).
- **Platforms:** Windows, Linux on x86-64 and ARM64 (Raspberry Pi 4 and 5 included), macOS on Apple silicon and Intel, iPad or iPhone through the Mac download, and experimental Android (ARM64): an app that builds the game on the phone, or (the older way) a personal app built on your PC.

In F1, tick **Original** to compare the original picture with your current display settings. Untick it to restore your settings.

## Status

The game runs, with sound, from boot through the menus into fights at 60 frames a second. The front end, Exhibition and practice fights are played and tested (`docs/runtime.md`, "Where the game stands").

| Part | State |
|---|---|
| DOL loader | ✅ sections, BSS, entry point; the PAL Rev 1 build recognised by SHA-256 |
| Broadway decoder | ✅ all 222 instructions of the 750CL with paired singles; 0 unexplained disagreements with GNU binutils over all 799,200 words of the game's code |
| Function discovery and CFG | ✅ 13,487 functions, all 187 jump tables proven; every word of the code accounted for (`qilin coverage`) |
| Library boundary | ✅ 40 ranges, 1,988 SDK and runtime functions named; 84% of the code lifted, 15% replaced, 1% dropped (`docs/code-analysis.md`) |
| Hardware, exceptions, timing | ✅ no hardware register touched by lifted code except the GX FIFO; no C++ exception can be thrown; one frame per retrace (`docs/runtime-analysis.md`) |
| Lifter and differential test | ✅ 13,392 of 13,487 functions lifted (the 95 stubs are all in replaced or dropped code); 323,904 differential runs, 0 differences (`docs/recompiler-core.md`) |
| Runtime | ✅ OS, DVD, VI, NAND saves, input and sound (AI/AX/DSP lifted, AX microcode emulated, out through SDL3) (`docs/runtime.md`) |
| Renderer (GX on Vulkan) | ✅ menus, movies and fights at 1x to 8x; five scenes, a fight among them, within 8 of 255 of Dolphin on every pixel |
| Two players | ✅ a second controller is a second Wii Remote; Head-to-Head fights run |
| CI | ✅ Linux x64 (GCC 14, Clang 19), Linux ARM64, macOS ARM64 and x64, Windows x64, warnings as errors |

## Playing

### The downloads

Each [release](https://github.com/Qilin1066/PunchOutWii--QilinRecomp/releases) has a download for each system:

| System | Download | Then |
|---|---|---|
| Windows 10 or 11, 64-bit | `PunchOutWii--QilinRecomp-<version>-windows-x64.zip` | unzip it, double-click **`Play Punch-Out.exe`** |
| Linux on x86-64 (glibc 2.35 or later) | `PunchOutWii--QilinRecomp-<version>-linux-x86_64.tar.gz` | unpack it, double-click **`Play Punch-Out`** |
| Linux on ARM64: Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS, Trixie or later) | `PunchOutWii--QilinRecomp-<version>-linux-arm64.tar.gz` | unpack it, double-click **`Play Punch-Out`** |
| macOS 14.5 or newer, Apple silicon or Intel | `PunchOutWii--QilinRecomp-<version>-macos.dmg` | drag **`Punch-Out.app`** onto Applications and open it (the first time: System Settings, Privacy & Security, *Open Anyway*) |
| iPad or iPhone, iOS 16 or newer, with a controller | through the Mac download | build the game on the Mac, then **Play on iPad** there (needs Xcode and your Apple ID; a free one works) |
| Android 13 or newer, ARM64 (experimental) | `PunchOutWii--QilinRecomp-<version>-android.apk` on the phone; the older way, `...-android-setup-windows-x64.zip` on a Windows PC or `-android-arm64.zip` for manual builds | see **On Android** below |

In the launcher, choose your disc image (`.wbfs`, `.iso`, `.rvz`, `.wia`, `.gcz` or `.ciso`; the launcher reads an `.rvz` or `.wia` itself, and on Windows the others with Dolphin's disc tool, which it downloads once; Linux and Mac: "Your disc" above), or a folder you extracted the whole disc into with Dolphin (right-click the game, *Properties*, the *Filesystem* tab, right-click the disc, *Extract Entire Disc*): the one holding `sys` and `files`, or the `DATA` folder inside it. You can also choose `sys/main.dol` inside the extracted folder or drop any of these selections onto the window. The launcher checks the game, region and revision. The first start then builds the game from it with the compiler the download carries (LLVM-MinGW on Windows, zig on Linux; on a Mac, Apple's command line tools, which the launcher offers to install), which takes a few minutes on a PC and longer on a Raspberry Pi; after that, Play starts the game at once. The launcher remembers the folder, checks GitHub for updates when asked, and rebuilds only what an update changed. Each download's `README.txt` has the details.

The downloads hold everything prebuilt except the game's own code, which is made on your computer from your copy and never distributed. `tools/player-kit/` builds them (`package.sh`, `package-linux.sh`, `package-macos.sh`, with `games.sh`), and `tools/player-kit/launcher/` is the launcher, the same files as in the other QilinRecomp projects (Toy Commander's copy is the master: `ADOPTING.md` there).

**On an iPad.** The Mac app can also build the game for an iPad (or iPhone) and install it there with your extracted disc: **Play on iPad**, once the game is built for the Mac. It needs Xcode (the full one, free from the App Store), your Apple ID added in Xcode (a free one works, but the game then stops opening after 7 days until *Reinstall on iPad* signs it again) and the iPad connected, trusted and in Developer Mode. On the iPad the game needs a controller (Xbox, PlayStation or made-for-iPhone; a keyboard works too): there are no touch controls, and a touch is only the Wii Remote's pointer and its click, and works the settings menu. The controller plays the Wii Remote held sideways, as on a computer, and a second one is the second player; Back and Start together open the settings. Saves, settings and the log are in the Files app (On My iPad, Punch-Out, `qilin`, `punchout`). CI builds the app and runs its start-up in an iPad Simulator. `docs/platforms.md` has the design.

**On Android, on the phone itself** (experimental; Android 13 or newer, an ARM64 phone or tablet with a Vulkan 1.3 driver): no PC build is needed. Download `PunchOutWii--QilinRecomp-<version>-android.apk` from the release and open it on the phone to install it (Android asks you to allow installs from your browser or file manager). In the app, choose your disc image (`.rvz` or `.wia`), which the app unpacks itself, or your extracted disc's folder, the one holding `sys` and `files`; it is copied into the app and checked. Then tap **Build game**: the phone recompiles the game from your disc and compiles it with the compiler the app carries, which takes a while and needs several GB of free space. It goes on with the screen off, and can be stopped: what is compiled is kept for the next try. Then tap **Play**. A `.wbfs`, `.iso`, `.gcz` or `.ciso` image holds the encrypted disc, which the app can't read: convert it to `.rvz` with Dolphin on a computer (right-click the game, *Convert File*), or extract the whole disc there (*Properties*, the *Filesystem* tab, right-click the disc, *Extract Entire Disc*) and copy that folder to the phone. The Android PC setup below takes an extracted folder only. The APK is signed with the project's own key, the same in every release, so a newer release installs over it and keeps your saves. *Remove the game from this device* in the app frees the gigabytes the disc's copy and the build take, and keeps the saves too. If you installed the earlier on-device preview APK (the `android-on-device-preview.1` release), uninstall it first: it was signed with another key, and Android won't install over it.

**On Android, the older way with a PC** (as Mario Kart: Double Dash!! QilinRecomp's). On a Windows PC, extract `...-android-setup-windows-x64.zip`, open **Set up Punch-Out for Android.exe**, choose your extracted disc's folder (the one holding `sys` and `files`) and click **Create Android app**. The setup downloads Python, Java and the Android build tools it needs from their official sources, checks the disc and builds **PunchOut-Android.apk** from it. Copy the app and the disc's folder to the phone, install the app, choose that folder in it and tap **Play**. `...-android-arm64.zip` builds the same on Windows, Linux or macOS by hand ([Android instructions](tools/player-kit/android/README.txt)). No game code or playable app is in the downloads.

**Android disclaimer:** the phone needs a GPU driver with **Vulkan 1.3**. This ARM64 build is experimental. The touch controls are the Wii Remote held sideways: the cross pad as a stick on the left, 1 and 2 on the right with A above them, and −, HOME and + along the top; the app sets their size and opacity, or switches them off; they step aside by themselves while a controller is used and come back at the next touch. A touch on the picture moves the pointer; the overlay's **Tap** makes it press A too (off at first: A is the Star Punch). **Settings**, or Android's Back, opens the settings menu, which takes touch and has *Quit the game*. The game's reset and restoring a save close the game for a moment; it opens again by itself.

### From the source on Windows

With Visual Studio 2022 (17.10 or newer, "Desktop development with C++") and Git installed, in the project's folder:

- **`Play Punch-Out.bat`** starts the game. The first time it builds it (10 to 40 minutes), asking for your extracted disc folder.
- **`Update Punch-Out.bat`** gets the latest code, rebuilds what changed and starts the game.

Both run `tools/build-punchout.ps1`, which finds Visual Studio's CMake and Git itself.

### From the source on Linux and macOS

```sh
./punchout.sh --disc "<extracted disc>"   # the first time: builds it, then starts it
./punchout.sh                             # starts it (building first if needed)
./punchout.sh update                      # gets the latest code, rebuilds what changed, starts it
./punchout.sh build                       # builds without starting
```

It checks that CMake and a C++ compiler are installed (preferring g++-14 or clang++-19 and newer; CMake stops with a message if the compiler is older than GCC 14 or Clang 19) and (on Debian, Ubuntu and Raspberry Pi OS) the packages SDL3 needs, and says what is missing. It builds for the machine's own CPU, one compile per 1.5 GB of memory.

**Raspberry Pi 4** (4 GB or more, 64-bit Raspberry Pi OS based on Debian 13 "Trixie"):

```sh
sudo apt install git cmake g++-14 libx11-dev libxext-dev libwayland-dev libxkbcommon-dev libegl-dev \
                 libasound2-dev libpulse-dev libudev-dev libdbus-1-dev libusb-1.0-0-dev
git clone https://github.com/Qilin1066/PunchOutWii--QilinRecomp && cd PunchOutWii--QilinRecomp
./punchout.sh --disc "<extracted disc>"
```

The first build takes about an hour. Set the internal resolution to 1x, keep vsync on, and play full screen (F11). `tools/check/arm64_build.sh` cross-builds everything, the lifted code included, for its Cortex-A72.

### By hand

Extract the whole disc first (Dolphin: right-click the game, *Extract Entire Disc*; or `wit extract`), giving a folder with `sys/` and `files/`. Then:

```sh
cmake -S . -B build-game -DCMAKE_BUILD_TYPE=Release -DQILIN_GAME_DOL="<extracted disc>/sys/main.dol"
cmake --build build-game --parallel --target punchout
build-game/punchout "<extracted disc>"
```

With Visual Studio's Developer PowerShell:

```powershell
cmake -S . -B build-game -DQILIN_GAME_DOL="<extracted disc>\sys\main.dol"
cmake --build build-game --config Release --parallel --target punchout
build-game\Release\punchout.exe "<extracted disc>"
```

### Controls

A gamepad (Xbox names; every one connected works) or the keyboard stands in for a Wii Remote held sideways. There are no motion controls. A, B, X and Y are the buttons printed with those letters: on a Nintendo pad (Switch Pro controller, Joy-Con, a GameCube-style pad) A is the button labelled A, not the bottom one. A pad without those letters (PlayStation) uses the Xbox positions: A bottom, B right, X left, Y top.

| Wii Remote | Pad | Keyboard |
|---|---|---|
| Cross pad (dodge, duck, block) | D-pad or left stick | Arrows |
| 1 (left punch) | B | Z |
| 2 (right punch) | A | X |
| A (Star Punch, menus' OK) | X or Y | C or Space |
| Up and 1, up and 2 (a punch to the face) | LB, RB | A, S |
| + / − / HOME | Start / Back / Guide | Enter / Backspace / H |
| Pointer (menus) | Right stick | Mouse (left button is A) |

The game's notices (the first save's, say) take only A, with the pointer on OK: Space, C, the pad's X or Y, or a click. The pointer starts on the first-save notice's OK.

### Settings

F1 or Esc (on a controller, Back and Start together) opens the settings menu over the paused game; closing it saves. F12 saves a screenshot to `screenshots/` in the data folder, F2 switches the Original comparison, and the Pause key pauses without the menu. The window comes back at the size and place it was left. **Close (Esc or Start)** and **Quit the game** (which asks first) are at the top of every page; with the menu open, Start alone closes it.

- **Controls:** each Wii Remote button's inputs (press *Add*, then the key, button or click); remembered controller assignments per player; stick and trigger thresholds, pointer dead zone, rumble strength, volume and background muting, the sound device; the Wii Remote speaker's sounds; a second player for Head-to-Head (a second controller, the first controller with player one on the keyboard, or the keyboard's number pad).
- **Display:** full screen (also F11 or Alt+Enter) and which display; aspect ratio (the console's, auto, 16:10, 16:9, 21:9, 32:9), where the HUD goes and how far it is moved in; picture size (whole multiples, fit or fill), smooth or sharp, SMAA, AMD FSR 1 with its sharpness, plain or a CRT television look; vsync; frame rate (60, the display's refresh, or unlimited), low latency, full screen at a multiple of 60 Hz or variable refresh; internal resolution (auto or 1-8x, from the next start), anisotropic filtering, MSAA anti-aliasing (off, 2x, 4x or 8x), AMD FSR 3 with frame generation, texture LOD bias; the graphics device (from the next start); texture packs (below). F3 shows the frame rate, the 1% and 0.1% lows and a frame-time graph. F9 captures the next frames for a bug report. 24-bit colour is on by default; for the console's 18-bit colour and dither, set `true_color = false` in `punchout.ini` (or tick **Original**).
- **Game:** the Wii settings the game reads, from the next start: language (English, German, French, Spanish, Italian), widescreen or 4:3, mono or stereo. Previous saves lists the newest five earlier copies of each changed save file, and the newest of each of the seven days before them; *Restore and restart* backs up the current version first ([recovery and controller details](docs/reliability-and-recovery.md)).

The settings (`punchout.ini`, editable by hand), the saves (`nand/`), the pipeline cache and the log live in `qilin/punchout` in your per-user application data (Windows: `%LOCALAPPDATA%\qilin\punchout`; Linux: `~/.local/share/qilin/punchout`, or `$XDG_DATA_HOME/qilin/punchout`; macOS: `~/Library/Application Support/qilin/punchout`), or in `PUNCHOUT_SAVE_DIR`, or else `QILIN_SAVE_DIR` (the launcher's). In a download, the unpacked disc and the compiled files (`discs`, `build-cache`: gigabytes) are there too, unless you choose another folder or drive for them: the launcher's More page, *Keep them in another folder...*, or `--files-folder <folder>` on its command line. Saves and settings don't move. Send a capture (F9: the next four pictures, the log so far, the settings and the machine's details in one `.tar` in `captures/` there), or `punchout.log` (and `punchout.old.log`, from the run before), with any bug report.

**Miis.** A console's Miis live in its own Mii database, which a game never makes, so the game starts with 8 starter Miis (the Mii screens said "There are no Mii characters available" before). They are kept in `qilin/miis`, shared with the Wii Sports ports' Miis; with `PUNCHOUT_SAVE_DIR` or `QILIN_SAVE_DIR`, in `miis` in that folder. A console's `RFL_DB.dat` dropped into the data folder is imported.

If something doesn't work: [docs/troubleshooting.md](docs/troubleshooting.md).

### Texture packs

Replacement textures, as PNG files, drawn in place of the game's own at any size (as Billy Hatcher QilinRecomp has them). To make a pack:

1. Set `texture_dump = true` in `punchout.ini` (or tick **Dump textures** on the menu's Display page) and play the parts you want to change. Each texture the game draws is saved once to `textures/dump` in the data folder (a file already there is kept). A texture the game rewrites every frame, such as a movie's, is saved a few times and then skipped while it keeps changing.
2. Copy the files you want to change to `textures/load` (folders inside it are fine: one per opponent, say) and edit them, keeping their names. Any size works: a picture twice as wide and high is drawn with twice the detail. Turn dumping off again.
3. Start the game: every file in `textures/load` is read at start-up (`texture_load = true`, the default), and each replacement is drawn from the first time its texture is, a frame or two after the original while the file is read on a thread of its own. To see an edit while the game runs, save the file and press **Reload texture pack** beside **Load texture packs** on the menu's Display page: the folder is read again and the textures whose files were added, changed (their time or size) or removed are drawn anew once the menu closes; the rest are left as they are.

A file's name is the texture's identity, `<hash>_<format>_<width>x<height>.png`: a hash of the texture's bytes as the game gives them to the GPU (with its format, size and mip level count), its GX format (`I4`, `I8`, `IA4`, `IA8`, `RGB565`, `RGB5A3`, `RGBA8`, `C4`, `C8`, `C14X2`, `CMPR`) and its size. The palette formats (`C4`, `C8`, `C14X2`) add `_<palette hash>`, so the same picture with another palette is a texture of its own. The names are the same on every system and in every version, and the same scheme as Billy Hatcher QilinRecomp's. Packs made for Dolphin load too, by the names they have (`tex1_<width>x<height>_<hash>_<format>.png` and its variants), without renaming; their own mip levels aren't read, but made from the first. Two files for one texture (the first found is used) or a file that can't be read (the game's own texture is drawn) are named in the log; other files in the folder are ignored. With nothing in `textures/load` and dumping off, textures aren't hashed at all; with a pack, each texture is hashed once when it is loaded, not every frame (the log's `texture packs:` line every five seconds gives the cost and counts). On an iPad the data folder is in the app's Documents, in the Files app (On My iPad, Punch-Out, `qilin`, `punchout`): `textures/load` and `textures/dump` are there.

A palette texture's file named with `$` in place of the palette hash (`<hash>_C8_64x64_$.png`) is drawn under any palette. A texture's own mip levels can be given too, as `<name>_mip1.png`, `<name>_mip2.png` and so on, each half the size of the one before (`texture_dump_mips = true` dumps the game's); levels not given are made from the one before. `texture_preload = true` reads every replacement at the start, so none is drawn a frame late.

## Building

The whole project (recompiler, runtime and generated code) is C++23. You need CMake 3.25 or newer and one of:

| Compiler | Minimum | Notes |
|---|---|---|
| GCC | 14 | Debian 13 / Raspberry Pi OS (Trixie) and Ubuntu 24.04 (`g++-14`) have it |
| Clang | 19 | Older Clang can't use libstdc++'s `std::expected` |
| Apple Clang | Xcode 16 | |
| MSVC | Visual Studio 2022 17.10 | |

CMake stops with a message if the compiler is older or the target is 32-bit. It fetches the rest at pinned versions and builds it in: SDL3, the Vulkan headers, volk, Dear ImGui, and the few source files of SMAA and AMD FSR 1 that the picture's passes are built from (pinned in `host/shaders/post/third_party.txt`). Running needs a Vulkan 1.3 driver.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Without game data the build links every runtime source into `punchout_runtime_check`, a build check rather than a playable program; the tests need no game files. `-DQILIN_SANITIZE=address,undefined` builds with the sanitizers (GCC, Clang). CI builds and tests on every platform in the Status table (graphics tests under Xvfb and Mesa on Linux), runs the scheduler, save and audio tests under ASan/UBSan and the decoder sweep, and checks the committed SPIR-V shaders against their sources.

## Using it

Extract `main.dol` from your disc first (`docs/dol-analysis.md` says how).

```sh
build/qilin info     path/to/main.dol [--json info.json]   # SHA-256, supported build, entry point, sections, BSS
build/qilin profile  path/to/main.dol                      # instruction profile of the code
build/qilin insns    path/to/main.dol [-o listing.txt]     # every word of the code, decoded
build/qilin disasm   words.bin [--base 0x80004000]         # a file of big-endian words, decoded
build/qilin cfg      path/to/main.dol [--json cfg.json]    # function discovery and control flow, summary
build/qilin coverage path/to/main.dol [--list]             # every word: code, padding, dead or unknown (exit 3 if any unknown)
build/qilin suspects path/to/main.dol                      # functions with problems, and rejected starts, for review
build/qilin lift     path/to/main.dol -o generated         # every function as C++ (or a stub saying why not); keep out of git
build/qilin --version
```

### Libraries and hardware access

```sh
python3 tools/analysis/identify_libraries.py --qilin build/qilin --dol path/to/main.dol [--names-out pal_names.txt]
python3 tools/analysis/hardware_access.py   --qilin build/qilin --dol path/to/main.dol [--list]
```

The first finds every library in `main.dol` and prints its range, counts and plan (`docs/code-analysis.md`); the names file is derived from the game, so don't commit it. The second lists every load and store to a hardware register, the GX FIFO, an uncached mirror or the locked cache, by library (`docs/runtime-analysis.md`).

### Decoder check

```sh
python3 tools/check/verify_decoder.py --qilin build/qilin --dol path/to/main.dol   # every word of the game's code
python3 tools/check/verify_decoder.py --qilin build/qilin --sweep                  # the encoding space (CI runs this)
```

Compares the decoder with GNU objdump (`-M broadway,raw`): the mnemonic and every operand must match, and a word must be valid for both or neither. Reviewed differences (encodings binutils accepts that Broadway reserves, and `mftb`) are counted by class; anything else fails. Needs a PowerPC objdump: `apt install binutils-powerpc-linux-gnu`, or devkitPPC's `powerpc-eabi-objdump` with `OBJDUMP` set.

### Picture check

```sh
python3 tools/check/picture_check.py --game build-game/punchout --disc "<extracted disc>" \
    --dolphin <dolphin-emu-nogui> --dolphin-user <dir> [--save <user folder>] [--slow] [--colour console|true|both]
```

Captures the scenes in `tools/check/picture_scenes.json` headless, draws each frame with both our renderer (`punchout --render-dff`) and Dolphin's FIFO player at the console's size, and fails when more than 0.1% of pixels are over 8 of 255 off. `--slow` adds the practice fight. Needs Pillow (`python3 -m pip install Pillow`). See `docs/runtime.md`, "Comparing a frame with Dolphin".

### Fight timing check

```sh
python3 tools/check/timing_check.py --reference dolphin/capture.json \
  --candidate recomp/capture.json --checks intervals.json --out timing-report.json
```

Compares cue-to-attack intervals and dodge windows between matched Dolphin and recomp captures, within explicit frame tolerances; missing evidence fails, and offscreen dumps write `frames.csv` so missing retraces are caught. The synthetic tests pass (`docs/timing-validation.md`).

## Layout

| Path | What |
|---|---|
| `recomp/src/` | Recompiler: `dol` loader, `sha256`, `decoder` (Broadway), `cfg` (function discovery and control flow), `lift` (the lifter), `main` (the `qilin` CLI) |
| `recomp/tests/` | Unit tests on synthetic inputs; `difftest/`: the lifter's differential test (case generator, reference interpreter, runner) |
| `runtime/` | The guest CPU state, the 4 GB guest address space, system and error reporting for lifted code |
| `host/` | The platform layer: window, Vulkan, audio, paths, shaders |
| `punchout/` | The game's runtime: boot, OS, DVD, VI, NAND, WPAD, GX front end and renderer, sound, settings and the menu |
| `data/R7PP01/` | `plan.tsv`: the lift / replace / drop plan for each library range |
| `tools/check/` | Decoder, picture and timing checks; the ARM64 cross-build |
| `tools/analysis/` | Library identification, hardware access, replacement checks, profiling and FIFO-log tools |
| `tools/player-kit/` | The Windows, Linux and macOS downloads, the iOS kit the Mac download carries (`ios.cmake`, `ios/`, `docs/platforms.md`), and the experimental Android kit (`android.cmake`, `android/`, `android-builder/`): packaging, checks, README templates; `launcher/` is the players' launcher |
| `tools/pi/`, `tools/tests/` | The Pi 4 cross toolchain file; launcher and timing-tool tests |
| `third_party/fsr3/` | AMD FidelityFX SDK v2.4.0's licence (MIT), for FSR 3's passes compiled into `host/src/fsr3/` |
| `third_party/rhf/` | The Rhythm Heaven Fever decomp's symbols and splits (CC0), for the libraries both games share |
| `docs/` | Roadmap and design targets, prior art, naming, analysis and status notes |

## Versions and changes

Releases are tagged `vX.Y.Z` on GitHub, and every release is recorded in [`CHANGELOG.md`](CHANGELOG.md). The version lives in one place, `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it. A minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays the whole game.

## Licence

All rights reserved. No licence is granted for this project's own code or documentation: nobody may use, copy, change or distribute it without the owner's explicit written permission ([LICENSE](LICENSE)). Previously released versions remain subject to the licenses under which they were distributed. `third_party/rhf/` keeps its own licence, CC0 1.0 (`third_party/rhf/LICENSE`), and AMD FSR 3's passes in `host/src/fsr3/` theirs, MIT (`third_party/fsr3/LICENSE.txt`). The dependencies CMake fetches keep theirs: SDL3 (zlib), the Vulkan headers (Apache-2.0 or MIT), volk (MIT), Dear ImGui (MIT), SMAA (MIT) and AMD FidelityFX FSR 1 (MIT); each download carries them under `LICENSES/`, with its compiler's (llvm-mingw, zig) and, on macOS, MoltenVK's.

Punch-Out!! itself, its code and data, belong to Nintendo and are not covered by anything here: you need your own copy, and nothing built from it may be shared.

## Design targets

- **Efficiency and reliability come first.** Every choice is judged by whether it makes the game cheaper to run on low-end hardware, with a Raspberry Pi 4–class board as the reference, and whether it fails loudly instead of misbehaving quietly.
- **Static recompilation, PowerPC → C++, compiled ahead of time.** No interpreter and no JIT. Hand-written C++ can override any lifted function.
- **Vulkan 1.3 only**, with a small baseline feature set (1.3 core plus what the Pi 4's driver offers), so one render path runs everywhere. GX is translated at API level.
- **The SDK's hardware-facing libraries are replaced natively:** OS, DVD, VI, WPAD (with its Bluetooth stack) and NAND. GX, AI, AX and DSP are lifted, with the GPU's command stream and the DSP's AX microcode emulated under them. The C/C++ runtime, the SDK's software libraries, THP, the HOME Button Menu, Audiokinetic Wwise and Next Level Games' engine are lifted with the game.
- **Ground truth is Dolphin** running the original game, reaction timing included: cue-to-attack timing and dodge windows are behaviour in Punch-Out!!.

See [`docs/`](docs/) for the roadmap and the analysis notes. Before changing anything, read [docs/shared-lessons.md](docs/shared-lessons.md): how faults are found, how improvements are judged, and what each fault taught, for all 18 sister ports.
