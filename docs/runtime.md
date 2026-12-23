# The runtime (roadmap step 3)

Last updated 2026-11-18 (v0.11.0). How the lifted game runs: the guest machine, booting, and the native replacements for the libraries the plan replaces (`docs/code-analysis.md`).

## Building and running

The game is built only from the player's own `main.dol`; nothing derived from it enters the repository.

```sh
cmake -S . -B build-game -DQILIN_GAME_DOL="<extracted disc>/sys/main.dol"
cmake --build build-game --target punchout
build-game/punchout "<extracted disc>"      # the folder with sys/ and files/
                                            # --offscreen: draw without a window; --headless: don't draw
```

At build time `qilin lift <main.dol> -o build-game/generated --plan data/R7PP01/plan.tsv --files 32` writes the C++ (32 files of functions, the function table, the replaced-function table), which is compiled into `punchout` with the runtime and the replacements in `punchout/src/`. A full build takes about 7 minutes on two cores (GCC 14, `-O2`); after that, changes to the replacements rebuild in seconds. The extracted disc is what Dolphin's *Extract Entire Disc* or `wit extract` produces: `sys/main.dol`, `sys/boot.bin`, `sys/fst.bin` and `files/`.

## The library plan as data

`data/R7PP01/plan.tsv` is the plan of `code-analysis.md` as address ranges: lifted, replaced or dropped. `tools/analysis/identify_libraries.py --plan-out` writes it. Narrower ranges override the library they sit in. These are code inside a replaced library that is lifted after all, because it touches no hardware and its exact behaviour matters more than a native version:

| Range | Lifted | Why |
|---|---|---|
| `80200520`–`802008F0` | OSAlloc (heaps), OSArena (arena bounds) | The allocator decides the game's memory layout. |
| `80201C50`–`80201CDC` | `OSReport` | It formats through MSL's `vprintf` (lifted). |
| `8020C674`–`8020C728` | `__init_user`, `__init_cpp`, `exit` | The EABI's constructors and destructors. |
| `801FE598`–`801FE770` | MTX's vector functions | A boundary fix (v0.11.0): the OS range began with three paired-single vector functions. |
| `8025E6C0`–`8025E840` | CX (`CXGetUncompressedSize`, `CXUncompressLZ`) | A boundary fix (v0.11.0): pure decompression after NAND, before the HOME Button Menu. |
| `8021636C`–`8021698C` | WBC's API | A boundary fix (v0.10.0): the evidence left WBC/WPAD open by ±8 functions. These seven keep WBC's state and do its calibration maths, so WBC (lifted) runs on to WPAD's first function, `__wpadNoAlloc`. |

GX is lifted whole (v0.8.0, `code-analysis.md`): its command stream is the boundary.

One range goes the other way. `801C93D8`–`801C9494`, MetroTRK's `__TRK_write_console`, is replaced by nothing: MSL's `__write_console` passes console output to the debugger after the UART, so that one function of the dropped debugger stub is reached in normal running.

With the plan, the lifter turns every replaced or dropped function into a thunk, `c.hooks->replaced(c, address)`, into the runtime's registry. On the game, **11,535 functions are lifted, 1,759 replaced and 193 dropped, with no stubs: every instruction outside replaced and dropped code is lifted.**

## The guest machine (`runtime/`)

- **Memory:** the 4 GB guest address space is reserved in one block. MEM1 (`0x80000000`, 24 MB), MEM2 (`0x90000000`, 64 MB) and the locked cache (`0xE0000000`, 16 KB) are backed by memory. Lifted code reaches cached MEM1 and MEM2 directly, and everything from `0xC0000000` up through the hooks. There, the uncached mirrors of MEM1 and MEM2 map to the same memory, and the locked cache is plain memory. Hardware registers (`0xCC000000`–`0xCD00FFFF`) go to the game's MMIO handlers (`rt::set_mmio`); anything else stops the runtime with its address.
- **Dispatcher:** an indirect call searches the function table, which is sorted by address. A target that starts no function is fatal.
- **Registry:** the game's replacements are registered by address (`rt::provide`). Registering an address the plan lifts or drops, or one address twice, is fatal at start-up. A call to a replaced function with nothing registered stops the runtime, naming the function, its library and its caller.
- **Fatal errors** print the reason and the guest's call stack, walked through the back chain. The exit status is 70.
- **Tracing:** with `PUNCHOUT_TRACE=1`, every call into a replacement is logged with `r3`, `r4` and the caller. That's how a guest stuck waiting for something shows what it waits for.
- **Other switches** (environment variables, for troubleshooting and development):
  - `PUNCHOUT_TEXTURE_WATCH=0`: the texture cache doesn't write-protect guest memory to learn which textures the game rewrote, and hashes them again after each cache invalidation instead (slower). Where protection can't be used at all the game finds that out and does so by itself (the log says so); if it stops with "the texture cache can't write-protect guest memory", start it with this set.
  - `PUNCHOUT_INPUT_LOG` set (to any value, 0 too): every change of the buttons held is logged, to see what a controller or key really sends.
  - `PUNCHOUT_POLL=0`: no safe points inside the game's loops (interrupts arrive only at calls, as before them); `PUNCHOUT_POLL=ms` raises the poll flag every millisecond whatever is due, to measure against.
  - `PUNCHOUT_DEV_MISSING_FILES=<file>`: with part of a disc, a file the game reads that isn't there reads as zeros and its name is added to `<file>` (once), instead of the game stopping; to find what a scene needs.

## The host platform (`host/`, v0.9.0)

- **Threads:** the main thread owns the window: it handles its events and shows the newest frame the guest has handed over. The guest runs on threads of its own; its main thread starts on a host thread with a 16 MB stack, like every other guest thread. Closing the window ends the program (it will become the console's power button).
- **Window:** an SDL3 window, resizable and high-DPI.
- **Input:** every connected SDL gamepad (by an Xbox pad's button names; with two players, each player's own, assigned in Controls) and the keyboard. Arrows are the D-pad, X and Z are A and B, C or Space is Y, Enter is Start, Backspace is View, H is Guide (Escape and F1 open the settings menu). The left stick counts as the D-pad past `stick_threshold` (half way by default). Rumble goes to the pad.
- **Vulkan:** `Gpu` makes a Vulkan 1.3 device, preferring a discrete GPU. It requires dynamic rendering and synchronization2 (both in v3dv's set) and names whatever a device lacks. `Display` presents through a FIFO swapchain, rebuilt when the window changes. Headless, it draws into an image of its own, which `qilin_vktest` reads back to check the letterboxing (skipped where there's no Vulkan 1.3 device; it passes on Mesa's llvmpipe).
- **Frames:** at each retrace VI hands over the frame buffer the game set (`video.cpp`), and the main thread shows it at 16:9, letterboxed. For now that's the XFB in guest memory, YUV 4:2:2, converted on the CPU. The renderer's EFB copies will take its place.

## Booting (`punchout/src/boot.cpp`)

1. **Load and check.** `main.dol` must be the build that was lifted (SHA-256), a supported or unchecked build of Punch-Out!! (see "Builds" below); its image is copied into MEM1.
2. **Boot information.** Low memory gets what the boot program, IOS53 (the game's IOS) and the apploader leave on a retail console. That covers the disc header, MEM1 and MEM2 sizes and arenas, the IPC buffer, the clocks, the console type and the video mode. The values are Dolphin's (hardware observations; facts only, `prior-art.md`). `hardware_access.py` now classifies low memory too: lifted code reads only the bus clock (`0x800000F8`), from 24 instructions that turn ticks into milliseconds.
3. **`__start`, natively.** The runtime does what `__start` does, in the same order:
   - set `r1`, `r2` and `r13`;
   - write the outermost frame (back chain and LR of −1);
   - run `__init_data`'s copy and zero tables (read from guest memory);
   - call `DBInit` and `OSInit`, then `__init_user` (the static constructors);
   - call `main(0, NULL)`, then `exit`.

   There's no debugger, no BI2 and no arguments.

## Builds: supported, described, unchecked (`recomp/src/builds.*`, `recomp/src/sdk_match.*`)

The runtime uses about 220 places in the game's code and data: the start-up (`__start`, `_SDA_BASE_`, `main`), the SDK functions it replaces natively (OS, threads, DVD, VI, SC, WPAD, NAND, the cache), the arena and thread variables it reads, and the optional places only a feature needs (the speaker's encoder, the matrix tags). None of them is written in the runtime any more: each build of the game is described in `recomp/src/builds.cpp` (its disc ID, revision, hashes, plan and every place by its SDK name), and `punchout/src/build.hpp` looks a place up by that name (`build::at`, `build::Native`). The design is Wii Sports + Wii Play QilinRecomp's, with Mario Kart: Double Dash!! QilinRecomp's `verify_build`.

- **Supported**: a build checked to run, R7PP01 revision 1 (Europe, Australia). Its description is the record; `qilin lift` checks it against the code (`verify_build`: `__start` calls `__init_registers`, `DBInit`, `OSInit`, `__init_user`, `main` and `exit`; every place is a function where it says) and the matcher must find each place exactly where it says.
- **Described**: a build in `builds.cpp` that isn't checked yet. None so far.
- **Unchecked**: another disc of the same game (another region, another revision), named by its disc ID's first three letters (`R7P`). `qilin lift` finds its places by their shape (`qilin sdk` lists them): each function's code with addresses and offsets masked, hashed, and looked for in the new `main.dol`; a function whose shape isn't unique is found at its distance from a unique neighbour; a variable from the instructions of the function that uses it (`sda`: its small-data offset; `pair:N`: the Nth `lis`/`addi` pair); the start-up from `__start`'s calls. The shapes are generated from the descriptions by `tools/analysis/sdk_fingerprints.py` into `recomp/src/sdk_fingerprints.inc`, and `qilin_tests` checks the two agree. What it finds goes into the lift as `build_record.cpp` (`qilin/rt/lifted_build.hpp`), which the runtime reads instead of the description. A place it can't find stops the lift with its name, the build's and what to do; a place only a feature needs is noted and the feature left off. An unchecked build also needs its own library plan (`identify_libraries.py --plan-out`): `qilin lift` refuses R7PP01's for it.

**The region is the disc's** (`region_of`, from the disc ID's fourth letter): Japan (area 0, Japanese), the USA and the default (area 1, NTSC, English, French and Spanish), Europe (`P`, `D`, `F`, `S`, `I`, `X`... area 2, PAL with EuRGB60, English, German, French, Spanish, Italian and Dutch; R7PP01 has all but Dutch), Korea (area 7). It sets SC's product area and EuRGB60 answer, the boot program's video mode word, `VIGetTvFormat`, and the languages the menu offers (the build's own when described). The game runs at 60 Hz everywhere: on PAL consoles it is EuRGB60.

**One save for every region.** NAND's home is the disc's own (`/title/00010000/52375045/data` for R7PE01, `NANDGetHomeDir` answers it), but any region's title folder of the game is kept in the one host folder, `nand/title/00010000/52375050`, so a save made with one region's disc is there with another's.

## Replacements so far

Replacements take arguments in `r3`–`r10` and return in `r3` (with `r4` for 64-bit results), as the EABI passes them.

- **OS start-up:**
  - `OSInit` runs once and sets the four arena bounds. MEM1's arena starts after the main stack (`80429300`), as with no debugger attached; the others come from what IOS left (`81800000`, `90000800`–`935E0000`).
  - `DBInit` does nothing.
  - `OSPanic` and `OSSetErrorHandler`: a panic is fatal, and error handlers are kept but never called.
- **CPU registers:** `PPCSync`; `PPCHalt` ends the process; `PPCMfhid2`/`PPCMthid2`.
- **Interrupts:** `OSDisableInterrupts`, `OSEnableInterrupts` and `OSRestoreInterrupts` keep one flag, as MSR[EE] does, and each thread keeps its own across switches. `OSInit` ends with interrupts on, as the real one does; without that, nothing queued for the main thread ever arrives.
- **Caches:** every flush and invalidate is a no-op, because the host is coherent. `DCZeroRange` zeroes memory.
- **Locked cache:** its DMA (`LCLoadBlocks`, `LCStoreBlocks`, `LCStore`) is a copy done at once, so `LCQueueWait` has nothing to wait for.
- **Time:** the time base counts at 60.75 MHz, by the host's steady clock (`OSGetTime`, `OSGetTick`).
  - It starts where the console's would: at the PC's local date and time, counted from 1 January 2000, 00:00. So `OSGetTime` is the date, as on a Wii (v0.13.6; before, it counted from start-up and every date was 1 January 2000).
  - `OSTicksToCalendarTime` turns it into a date: Gregorian, exact for any date, before 2000 included.
- **Leaving:** the game's exit code (`800E249C`, behind the HOME Button Menu and the power and reset buttons) blanks the screen, calls one of these, then spins, because on a Wii they never return.
  - `OSReturnToMenu`, `OSReturnToDataManager` and `OSShutdownSystem` close the program, logging which the game chose.
  - `OSRestart` (Reset) starts it again with the same command line (`restart.cpp`). On Windows it uses the command line exactly as given, quoting and all; elsewhere it uses `execvp`. Saves are already on disk, as NAND writes are synchronous.
- **MetroTRK's host files:** MSL's `fopen`, which the game calls from four places, opens files on a debugger's host through MetroTRK. With no debugger, that open fails (returns 1), so the replacement does just that and `fopen` returns NULL, as on a retail Wii (v0.13.7; before, the call reached dropped code and stopped the game).
- **Every replaced function that lifted code calls directly has a replacement** (v0.13.6), and no lifted code calls dropped code (v0.13.7). `tools/analysis/check_replacements.py` checks both from `qilin cfg --json`, deciding each address by the narrowest plan range as the lifter does. It fails if anything is missing, listing it with its callers. With `--dol` it checks function pointers too (v0.19.0): every function whose address lifted code builds or a data word holds, outside libraries whose tables only their own replaced code reads. A pointer made at run time by replaced code still stops the game, by name, if nothing answers it.
- **Memory sizes and buttons:** the memory-size queries, `OSSetResetCallback` and `OSSetPowerCallback`.
- **Threads** (`threads.cpp`):
  - **How they run:** each guest thread runs on a host thread of its own (16 MB host stack) with its own registers, and exactly one runs at a time.
  - **When they switch:** the scheduler hands over where the OS would, with the OS's rules: priorities 0–31, first come first served within one, suspend counts, threads created suspended. A switch happens when a thread blocks, yields or wakes one of higher priority.
  - **Yield is a safe point:** the game waits for its loader thread in a loop around `OSYieldThread`, polling for an asynchronous read, so a yield delivers interrupts, as one would arrive mid-loop on the Wii.
  - **The idle loop:** with every thread blocked, the blocked thread acts as the OS's idle loop. It sleeps to the next timer deadline and delivers interrupts. If nothing can ever wake a thread, the runtime stops and reports a deadlock.
  - **Guest-visible state:** guest structures stay current where the game can read them: an `OSThread`'s state, suspend count, priority and exit value, the current thread at `0x800000E4`, a mutex's owner and count, a message queue's ring.
  - **Covered:**
    - threads: create, resume, suspend, yield, exit, cancel, join, sleep, wake;
    - mutexes, condition variables, message queues (send, jam, receive);
    - alarms (one-shot and periodic, with user data) and `OSSleepTicks`.
  - **Atomic steps:** two steps can't be interrupted by a switch, as on the OS.
    - `OSWaitCond` releases the mutex and goes to sleep on the condition in one step. The OS wakes the mutex's waiters with the scheduler off.
    - A finishing thread wakes its joiners, and the waiters on its mutexes, without switching, then hands the CPU on once.
  - **Tested without the game** (`punchout/tests/threads_test.cpp`, v0.13.1). The real scheduler and interrupt layer run small guest programs written in C++, entered through a function table as lifted code is. The order of events is checked against the OS's rules:
    - preemption on resume;
    - a blocking receive and the send that preempts;
    - queue order, a full queue and jam;
    - a mutex with a condition, recursion included;
    - yield within a priority;
    - suspend counts;
    - exit values, detached threads, mutexes released on exit;
    - an alarm firing while every thread waits;
    - `OSSleepTicks`.
  - **Priority inheritance:** a thread that blocks on a mutex lends its priority to the owner, and on through any mutex the owner is itself waiting for (the OS's `__OSPromoteThread`); releasing a mutex takes the owner back to its own priority, or the best still lent through the mutexes it keeps.
- **Interrupts and callbacks** (`os.hpp`):
  - **Safe points:** completions are queued and delivered at safe points, which are whenever the guest enables interrupts and inside every replacement that waits or polls. Each is entered with the guest's registers written back, so a delivery is the same as an interrupt arriving at that instruction. If a delivery wakes a thread of higher priority, the switch happens right after it.
  - **Callbacks:** run on a fresh frame below the interrupted thread's stack, with every register restored afterwards.
- **DVD** (`dvd.cpp`):
  - **Lookups:** the disc's file table comes from `sys/fst.bin`. Paths resolve as the SDK does: relative to the current directory, `.` and `..`, without case.
  - **Reads:** data is read from `files/`. Synchronous reads return at once. Asynchronous reads complete as an interrupt (command block busy until then, then the callback). A read from a file that isn't there stops the runtime, naming it.
- **VI** (`vi.cpp`):
  - **The retrace:** a timed interrupt at 60 Hz (EuRGB60) from the host clock. It runs the pre- and post-retrace callbacks and wakes the threads in `VIWaitForRetrace`.
  - **Frame buffers:** `VISetNextFrameBuffer` is recorded for the renderer.
- **Console output:** `OSGetConsoleType` reports a retail Wii. The C library's console writes go to the debug serial port (`InitializeUART`, `WriteUARTN`), which a retail console doesn't have; here it becomes the game's own log, as `game: ...` lines.
- **NAND** (`nand.cpp`, v0.11.0): the Wii's flash file system as a folder, `<user folder>/nand/...`. The user folder is the game's data folder, `qilin/punchout` in the platform's per-user application data (Windows: `%LOCALAPPDATA%\qilin\punchout`; until v0.18.0 SDL's `%APPDATA%\Qilin\PunchOut-QilinComp`, moved on the first run), or `PUNCHOUT_SAVE_DIR`.
  - **Paths:** absolute or relative to the current directory (the game's home to start with: `/title/00010000/52375050/data` on the European disc, each region's disc its own, all kept in that one folder: see "Builds").
  - **Coverage:** create, delete, open, read, write, seek, length, move, type, change directory, the free-space check, and the asynchronous forms, whose callbacks run as interrupts. Errors are NAND's codes.
  - **Safe writes:** the "safe" open writes to a copy in `/tmp`; the close flushes it to the disk and renames it over the save, so a write cut short leaves the old save. Leftover copies are removed at start.
- **Console settings** (`sc.cpp`): 16:9, stereo, and the disc's region: its area, EuRGB60 on a European disc, the language its default (English on the European and American discs). The language and aspect are settings.
- **WPAD** (`wpad.cpp`, v0.10.0): one sideways Wii Remote on channel 0, buttons only (the port's decision: no motion, no Nunchuk, no Balance Board).
  - **Nunchuk and Balance Board** (`[controls] nunchuk`, `balance_board`): a Nunchuk in the first remote gives the game's "Wii Remote and Nunchuk" controls: the cross pad is its stick, and one and two are thrusts of the Nunchuk and the remote (a 100 ms jolt of their accelerometers, out and back). A Balance Board on channel 3 connects as the board (its calibration and CRC in its registers, read by WBC through the functions the SDK fingerprints call WPADReadExtReg and WPADWriteExtReg; WPADControlBLC answered), the player stepping on (60 kg) with the first push of the cross pad. Left and right put 85% of the weight on that foot (a dodge), down is a squat (80 ms at 60% as the body drops, then 135% while held: a duck). Its memory reads are one at a time, as WPAD's are, answered a report or more later with WPAD_ERR_BUSY to a second (KPAD starts WBC's calibration until one is refused; answered at once, it restarted it every sample and the game found no board); the zero (WPADControlBLC 0) steps the player off, as the game asks, and a connection is told to each connect callback once (the HOME Button Menu puts the game's back as it closes). The game's set-up and its Balance Board tutorial pass. `PUNCHOUT_BOARD_LOG=1` traces the board's calls and the game's view of it. The settings menu puts them in and takes them out while the game runs (the extension and connect callbacks).
  - **What the game sees:** a bare core controller, resting flat, with nothing in its pointer's view; channels 1–3 are empty.
  - **Connecting:** it connects when the game sets a connect callback. That callback and the extension callback ("core") then run as interrupts, and the sampling callback runs at the remote's 200 Hz.
  - **Buttons:** they come from the window's pad or keyboard (`host/`), mapped as the design doc says. The cross pad is turned a quarter for the sideways grip; A is the 2 button (right punch), B the 1 button (left punch), X or Y the A button (Star Punch); Start, View and Guide are +, − and HOME.
  - **Rumble** reaches the pad.
  - **Speaker:** its stream is accepted and dropped for now.
  - **Names:** five one-instruction WPAD functions are branches into WUD, and their targets name them. The size-matched names had them one off.
- **Interrupt handlers:** `__OSSetInterruptHandler`, `__OSGetInterruptHandler`, `__OSMaskInterrupts` and `__OSUnmaskInterrupts` keep the OS's table and mask. `raise_interrupt(n)` runs a handler as an interrupt; a masked one is held and arrives when the OS unmasks it, as the hardware's line stays up (none has been seen masked in play). Context and shutdown bookkeeping are no-ops, as is the write-gather pipe's address register (its "not yet sent" bit always reads clear).

## The GPU's front end (`gpu.cpp`, v0.8.0)

- **Registers:** the command processor, pixel engine and processor-interface FIFO registers GX touches, and the write-gather pipe (any address in its 32-byte block at `0xCC008000`).
- **Decoding:** the command processor decodes as the stream arrives. There's no FIFO in guest memory to overflow, so it reads as idle, its read pointer is its write pointer, and the PI's write pointer moves through the CPU FIFO's ring as on hardware.
- **Commands:** the decoder knows every command (NOP, CP, XF, BP and indexed loads, display-list calls, primitives). It keeps the vertex descriptors and attribute tables it needs to size vertex data, by the hardware's rules as Dolphin documents them. An unknown byte stops the runtime with the bytes around it, because it means the decoder has lost its place; in a display list the report also says whether the list, as its memory holds it now, reads as whole commands past that place (then it was rewritten after the call to it).
- **Display lists built while the GPU thread is behind:** the GPU thread reads a display list when it reaches the call, up to a frame's commands after the game sent it. A game may build a new list in the memory of one it has just called (RFL, which the game links, builds Miis' shapes as display lists, made again in the memory of the last ones), which the console's GPU has long read by then. So when GX begins a list (it unlinks the command processor from the CPU's FIFO), the guest's thread waits for the GPU thread to decode everything it has been sent first (`punchout_gpu_test` holds the GPU thread up behind full frames and checks it decodes the list as it was called).
- **The write-gather pipe** collects 32 bytes before the decoder sees them, as on hardware (a write can straddle two bursts).
- **Interrupts:** draw-done (BP `0x45`) and token commands (`0x47`, `0x48`) raise the pixel engine's finish and token interrupts, which reach GX's own handlers; the token register reads back the last token.
- **GPU latency:** the game relies on the GPU being behind. It writes draw-done, installs the callback for it, then waits. So these interrupts come 50 µs after the command is decoded, as timed events. Dolphin likewise schedules them at least 500 CPU cycles out.
- **Counting:** every five seconds it logs the draws, vertices, display lists, frame-buffer copies and command bytes it has seen. Drawing them is the renderer's job.

## The renderer (`recorder.cpp`, `texture.cpp`, `renderer.cpp`, v0.13.0)

Two threads share the work. The game's thread records what the command stream asks for; the main thread owns Vulkan and draws it.
- **Recording** (`recorder.cpp`): each primitive's vertices are decoded by the current vertex format into one canonical vertex (position, normal, binormal and tangent, two colours, eight texture coordinates, matrix indices, and bits saying which are present). Quads, strips and fans become index lists. The XF, BP and TEV state the shaders read is mirrored in a `gx::State` (std430). A new one is snapshotted only when a register it depends on changes. Viewport and scissor follow the hardware's rules as Dolphin documents them.
- **Textures** (`texture.cpp`): TMEM is modelled for palettes and preloads. Every format (I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, C4, C8, C14X2, CMPR) is decoded on the CPU, with mip levels, into a cache keyed by address, format, size, levels and palette, and checked by a hash of the data. A texture that an EFB copy wrote is used straight from the GPU while guest memory still holds what the copy left there. Entries unused for 600 frames go, except an EFB copy's: it can't be decoded from memory again, so (as in Dolphin) it goes only once its memory no longer holds what the copy left there (Wii Sports, for one, makes its players' Mii faces as it starts and shows them long after).
  - Checking for changes hashes a texture's data (four independent lanes, about 11 GB/s on a desktop core). It does so once between invalidations of the GPU's texture cache (BP `0x66`) and frame ends, however many draws use the texture. On the Wii, the GPU keeps what it fetched until the game invalidates, so until then the data it would use is the data hashed.
- **Frames:** a copy to the XFB ends a frame. The main thread takes it, at most two frames behind (otherwise the game waits).
- **Drawing** (`renderer.cpp`): the EFB is RGBA8 plus a 32-bit depth buffer at a whole-number scale of 640×528 (`PUNCHOUT_SCALE`). Draws use dynamic rendering. Pipelines are keyed by blending and primitive type; cull mode and depth test are dynamic state. GX's reversed depth range goes into the viewport's min and max depth.
- **Shaders** (`punchout/shaders/`, built by `tools/build_shaders.py`):
  - The vertex shader does XF's transform, lighting (the channel controls, attenuation, spot and specular) and texture-coordinate generation.
  - One fragment ubershader reads the TEV configuration from the state and does all 16 stages: indirect textures, the colour and alpha combiners with the hardware's 8-bit rounding and compares, konst and swap tables, the alpha test, dither and fog.
  - **Specialised pipelines (v0.15.0):** a weak GPU pays dearly for interpreting the TEV registers per pixel, so each draw's *shape* (gx.hpp `shape_of`: 70 words of stage counts, indirect commands, orders, combiners, konst and swap selects, the Z-texture mode and the alpha-test functions; colours stay dynamic) also gets a pipeline of its own. The same shader source is built once per stage count (`kGxFragStages1`…`16`, stages unrolled) and the shape goes in as specialisation constants, so the driver folds every decision away and compiles only the stages the draw has.
    - Worker threads compile them (one per core beyond two, up to four); until one is ready its draws use the ubershader, so a new shape never stalls a frame.
    - **No compiling while playing (unreleased):** the ubershader's own pipelines (one per blend, write mask, logic op, primitive type and vertex layout) can't wait, since a draw needs one, and a desktop driver takes a large fraction of a second for each the first time. So every pipeline the game uses, of both kinds, is remembered in `pipelines.keys` in the user folder, and they are all compiled as the game starts: the ubershader's before the first frame, the specialised ones by the workers. Those seen while making the build are built in (`punchout/src/pipeline_seed.inc`, from `tools/make_pipeline_seed.py`), so a first run has them too. A pipeline new to every run so far is still compiled on the drawing thread, and the log says how long it took.
    - The Vulkan pipeline cache (`pipelines.bin`) and new keys are written by a thread of their own, at most every 20 s and at exit, never by the drawing thread; later runs get their pipelines from it in milliseconds (drivers that keep nothing there, like lavapipe, still have Mesa's own disk cache).
    - Draws that write depth (Z textures with late Z) keep the ubershader variant.
    - `PUNCHOUT_UBERSHADER=1` draws everything with the ubershader; `PUNCHOUT_SPECIALIZE_SYNC=1` compiles each specialised pipeline when first needed (the tests); `PUNCHOUT_SPECIALIZE_FROM=<seconds>` switches specialisation on at that game time, to compare the two on one scene. `PUNCHOUT_MSAA_RESOLVE_ALL=1` has every EFB pass resolve its colour and depth with multisampling on (to check the renderer's plan of which passes need it); `PUNCHOUT_MSAA=n` multisamples `punchout_render_test`'s renderers.
    - `punchout_render_test` runs on both paths (`_ubershader`, `_specialized`) with the same expectations; a planted shape bug fails 32 of its checks.
  - A copy shader handles the EFB copy formats, halving and gamma.
  - They're compiled to SPIR-V when the shaders change, not at build time, into `punchout/src/shaders.inc`, which is committed. `--check` fails if the header is stale.
- **GPU images are reused:** a texture or copy target that's done with becomes spare once its frame's fence has passed. The next image of the same size and use takes it, and spares unused for two seconds are freed. On the boot screens, no image is created after start-up. A frame's releases are handled after it's drawn: one frame can make and release the same texture (two copies to one address), and handling them first leaked it.
- **Copies:** a copy to a texture stays a GPU image, found again by its address. A copy to the XFB becomes the image VI presents (`Display::present_image`). When there isn't one, VI converts the XFB in guest memory on the CPU, as before v0.13.0.
- **Logic ops** (v0.13.9) use Vulkan's where the GPU has them, since GX numbers its sixteen as Vulkan does. Where it doesn't (Apple's GPUs through MoltenVK), they're approximated with blending, following Dolphin's table, with the shader forcing or inverting its output for four of them. That's exact for clear, copy, no-op, invert, copy-inverted and set, and for and, or and xor on 0/255 values; close for the rest. It's logged once when it happens.
- **Line widths and point sizes** (BP 0x22, in sixths of a pixel) use dynamic line width and `gl_PointSize`, scaled with the EFB, within the device's range. Without `wideLines` or `largePoints` they're one pixel, logged once. The texture-coordinate offsets GX applies across lines and points aren't done.
- **Z textures** (BP 0xF4/0xF5): the last texture sampled, unswizzled, weighted by its type (u8, u16, u24), plus the bias, replacing or adding to the depth, as Dolphin computes it.
  - Fog uses the result whenever it's on.
  - It reaches the depth buffer when Z is compared after texturing (BP 0x43 bit 6 clear). Those draws use a second build of the TEV shader that writes depth, because writing depth turns off the GPU's early depth test and every other draw keeps it.
- **EFB copies of depth** (pixel format Z24 at the copy): the 24-bit depth is split into bytes, (z >> 16, z >> 8, z, 255), and these go through the colour copy's format conversion. So Z8 is the high byte, Z8M the middle and Z8L the low, as in Dolphin. The depth image is read with a nearest sampler, and the half-scale filter averages the bytes.
- **Copy formats RG8 and GB8** sample (as IA8) with intensity from red and from green respectively. Before v0.13.9 the two channels were the wrong way round.
- **Still approximate:** constant alpha together with blending that reads source alpha needs dual-source blending, which the Pi 4's driver doesn't have. There, the constant isn't written.
- **Tested without the game** (`punchout_render_test`, in `ctest`, skipped without a Vulkan 1.3 device). GX register writes go through the real recorder and renderer, and the frame copied to the XFB is read back and checked. It covers:
  - all sixteen logic ops, with the GPU's own and approximated;
  - line and point sizes, and their fallbacks;
  - Z textures with late and early Z;
  - Z8 and Z8M depth copies;
  - RG8 and GB8.

  Planted bugs fail it: the old RG8 order, Z textures not writing depth, and depth copies reading colour.
- **The stats line** (every five seconds) adds, per frame:
  - the game's thread recording, of which checking and decoding textures;
  - its waits for the main thread;
  - the main thread's drawing, of which waiting for the GPU;
  - the textures held on the GPU, the spares, and the images made.

  It shows which side holds the game back on a given machine.
- **Testing without a screen:**
  - `--offscreen` draws with no window, for example on llvmpipe.
  - `PUNCHOUT_DUMP=dir` (with `--offscreen`; ignored with a window) writes every 60th frame shown as a PPM at 1280×720 and logs the time of each; `PUNCHOUT_DUMP_EVERY=n` changes the 60.
  - Pictures between frames (`frame_rate`, `enhancements.md`): `PUNCHOUT_PRESENT_HZ=120` stands in for a display's refresh where there is none (`--offscreen`), `PUNCHOUT_DUMP_BURST=n` also dumps the two frames held at phases 1/n to n/n with each dumped picture, and `PUNCHOUT_INTERP_LOG=file` writes what the pairing finds every 600 frames (and the log what the pictures cost).
  - `PUNCHOUT_INPUT="Y@16,Start@20.5"` presses pad buttons at those seconds of game time, for a fifth of a second each. Game time is the frames the game has handed VI, over 60: the game waits for the GPU, so on a slow one this keeps a script in step with the screen where the clock would drift.
  - `PUNCHOUT_POINTER="x,y"` holds the pointer at a point (−1 to 1, y up); `"x,y;x,y@40;x,y@52"` moves it at those times.
  - The save lives in the per-user folder's `nand/`; copying it aside and back makes a scripted run repeatable.
  - `PUNCHOUT_GPU_THREAD=0` decodes the command stream on the guest's thread instead of the GPU thread (v0.17.0; gpu.cpp explains the 16 KB queue).
  - `PUNCHOUT_GPU_COPY_LISTS=0` has the GPU thread read each display list from memory when it reaches the call, instead of from the copy the guest's side makes as it sends the call (gpu.cpp's ListScan: a list freed and cleared before the GPU thread got to it was read as it was cleared). The five-second report counts the copies.
  - **Deterministic replays** (`os.hpp`, `replay`): `PUNCHOUT_REPLAY=1` makes a scripted run the same every time, to compare two builds by.
    - The time base is the guest's alone. It starts at 1 January 2026, moves on half a microsecond at each reading, and jumps to the next timer's deadline whenever every guest thread waits. In a polling loop it steps a microsecond at a time (Wii Party's AI initialisation times one step of its sample counter to within 3 µs). The game never waits for the wall clock and runs as fast as the host can take it.
    - The GPU's commands are decoded on the guest's thread, and the shaders are the ubershader alone (nothing compiles meanwhile to change a picture).
    - The scripted input (`PUNCHOUT_INPUT`, `PUNCHOUT_POINTER`, at seconds of game time as above) is sampled at each retrace on the guest's thread: the same point of the game every run.
    - `PUNCHOUT_PICTURE_HASHES=<file>` (`--offscreen`; the family's `MKDD_PICTURE_HASHES`) reads back every frame's own picture and hashes it, and hashes the sound of each retrace, into the file by retrace number (`1`: into the log). The lines come from two threads: compare the file sorted.
    - `PUNCHOUT_REPLAY_RETRACES=n` ends the run at retrace n, once every frame drawn before is hashed.
    - `tools/check/replay_check.py run` plays the scenes in `replay_scenes.json` (a practice fight from a save with one profile, 7,200 retraces; Mac's Last Stand from a generated career save, `career` and `played` in a scene, written by `save_fixture.py`; the Balance Board's set-up and tutorial, its `settings` turning the board on) from a copy of a save, with `--times 2` twice each, and `compare` checks two runs or two builds' hashes and names the retrace where they part. Of three runs of that scene two gave the same hashes line for line (about 4.5 minutes each here, the picture read back every frame, with other builds running beside it); the third differed in one picture of 7,195, at retrace 6497, the sound the same throughout: something drawn there still depends on timing. Ported from Wii Fit QilinRecomp's (Wii Party QilinRecomp's first).
    - `tools/check/save_fixture.py <save_games>` writes a save of the project's own making with career progress a fresh one lacks (`--profile slot:progress:name[:losses left]`, by default a profile in slot 2 at Title Defence's start), its layout and CRC as the game's code reads them (in the script); for runs of Title Defence. What unlocks Mac's Last Stand isn't known yet.
  - `PUNCHOUT_GPU_SLOTS=2` has the renderer keep two frames in flight on the GPU instead of three (renderer.cpp), to compare the two.
  - `PUNCHOUT_FULL_VERTICES=1` stores every vertex in the full 132-byte layout instead of the compact one where it fits (v0.16.0; 76 bytes and up to four texture coordinates since the recording work of v0.22.0).
  - Draws of triangle lists and strips, lines, line strips and points have `Draw::direct` set (1 list, 2 strip) and no indices: `first_index` and `index_count` are then the first vertex and the count, and the renderer sets the topology (dynamic, within the pipeline's class) and calls vkCmdDraw.
  - Draw states are built incrementally (`build_state` parts: `kPartPos`, `kPartNormal`, `kPartPost`, `kPartLights`, `kPartXfRegs`, `kPartBp`): gpu.cpp reports XF writes by address (`gx::xf_changed`), BP writes as changed or not, and CP writes not at all (vertex formats are read by each primitive, not kept in the state).
  - Primitives of one state are joined into one draw (recorder.cpp, `g_join`; from Mario Kart: Double Dash!! QilinRecomp): a primitive straight after a draw with nothing written meanwhile that the state reads, the same vertex layout and the same matrix row is added to that draw as an indexed triangle list. A pipe flush (BP 0x66), a palette load, an EFB copy or a primitive with nothing to draw ends the join, as does recording a frame for a DFF. `PUNCHOUT_JOIN=0` draws each primitive alone, to compare.
  - A frame's draw states are kept in shared blocks (`gx::States`, gx.hpp; from Mario Kart: Double Dash!! QilinRecomp): each state is 256-byte blocks, and a new one shares every block of the state before that nothing was written to (`build_changed` copies only the matrix words and BP registers written); `states[i]` gives a whole state, `read` a few bytes of one, and the renderer uploads them whole (`resolve_all`).
  - `PUNCHOUT_CHECK_DECODE=1` also checks each incrementally built state against one built whole. It decodes every primitive both ways, an attribute at a time across its vertices (the way used) and a vertex at a time (the reference), and stops at the first byte that differs.
  - `punchout --bench-record <file.dff> [times]` decodes and records a frame captured with `PUNCHOUT_DFF` that many times (default 200), without a window or the game running, and prints the median, fastest and slowest times and the draws and vertices: the recorder's cost, on its own. With `PUNCHOUT_PROFILE` (run it long enough for a 5 s write) it shows where that goes.
  - `PUNCHOUT_PROFILE=<file>` (Linux, Windows): a sampler at 1 kHz of each thread's CPU time (Linux: SIGPROF, needing no perf or ptrace; Windows: each thread suspended in turn, `PUNCHOUT_PROFILE_WALL=1` to sample waits too; `PUNCHOUT_PROFILE_FROM=<seconds of game time>` to start later); `tools/analysis/profile_report.py <exe> <file>` names the hot functions, overall and per thread. On Windows the names come from the PDB: configure with `-DQILIN_PROFILE_SYMBOLS=ON` (`/Zi`, `/DEBUG`; the same optimised code).
  - `PUNCHOUT_SAVE_DIR=dir` keeps the settings and save there instead of the per-user folder (`QILIN_SAVE_DIR`, the player kit launcher's name for it, does too where `PUNCHOUT_SAVE_DIR` isn't set).
- **Comparing a frame with Dolphin:**
  - `PUNCHOUT_DFF=<file>@<seconds>` writes the first whole frame after that much game time as a Dolphin FIFO log (`.dff`, version 6): the registers as it starts, its commands, RAM as it starts, and each piece of memory the GPU reads that changed since, where it read it (as Dolphin's own recorder does). It also writes our picture of that frame (`<file>.ppm`) and `<file>.prims`, every primitive's place in the commands. Dolphin's FIFO player renders the log (`dolphin-emu-nogui -e <file>` with frame dumping on) as a reference.
  - `tools/analysis/dff_cut.py <file> <primitive> <out.dff> [writes]` cuts the log after one primitive (then copies the EFB to the screen), to see Dolphin's picture part way through the frame; `writes` (`E0=8FF0FF,xf100E=0000060B`) changes BP or XF registers just before it, to test what a register does.
  - `punchout --render-dff <file.dff> <out.ppm> [loops]` draws such a log with our renderer and no game running, and writes the picture at the console's own size (640x480 for the game's frames). It starts as Dolphin's FIFO player starts (an empty EFB, then one clearing copy of the whole EFB under the log's registers), so the two renderers draw the same commands from the same state and their pictures compare pixel for pixel. `loops` (1) replays the frame that many times, each loop starting from what the one before left, as the game's frames do; Dolphin's first frame is the first loop. `PUNCHOUT_TRUE_COLOR=1` draws in true colour, `PUNCHOUT_PROBE` works here too.
  - `tools/check/picture_check.py` does all of this for a set of scenes (`tools/check/picture_scenes.json`: a new save's notice, the title screen, the main menu; with `--slow`, the practice fight's VS screen and the fight itself): each is captured headless from a fresh save (or a copy of a given one) with scripted input, drawn by both renderers, in the console's 18-bit colour and in true colour, and compared as drawn, with no resampling. A scene fails when more than its limit of pixels is over 8 of 255 off in any channel (0.1%), or over 48 off (0.01%). Today (2026-11-21) no pixel of any scene is more than 8 off in either mode; 95-99.96% are equal, the rest one or two steps apart where a copy is filtered (the half-scale box and bilinear sampling round differently from one GPU to the next). It sets Dolphin up itself, in a user folder kept for it: the Vulkan backend, frame dumps as drawn at 1x, a frame for each copy to the screen ("Immediately Present XFB": the player's made-up display mode otherwise dumps frames of odd sizes), the console's copy filter on (Dolphin's default leaves it out), and "Force 24-Bit Color" to match. It needs the disc and a Dolphin build, so it's run by hand before a release, not by CI.
  - What the comparison found (2026-11-21), each now as Dolphin has it: copies round as the hardware does (whole bytes through the copy filter, the intensity weights in integers, narrower formats keeping their top bits, the half-scale box adding four pixels and dropping the remainder); the EFB's picture is reinterpreted when the game changes its pixel format between RGB8 and RGBA6 (the practice fight does, twice a frame: the hologram is drawn with alpha, the ring without); true colour as a setting. Two faults were the capture's, not the picture's: a log kept only one of a TEV register and the konstant sharing its address (it now begins with writes for both), and one capture in a few gave the player no FIFO (the PI's registers were read while the game was building a display list, which points them elsewhere: the "frame Dolphin draws black" noted here before).
  - One difference is the player's and stays: it clears the EFB once, before its first frame. The game's last copy of a practice-fight frame doesn't clear the depth, so the next frame's hologram is drawn behind the depth the frame before left where Little Mac stood, and doesn't show through him; the player's first frame has it showing through. Replayed twice (`--render-dff ... 2`), ours shows the game's own.
  - `PUNCHOUT_PROBE=x,y` (EFB pixels at 1x) logs, for the captured frame, every draw and copy that changes that pixel's colour or depth: before and after, with the draw's primitive number and its state (blending, depth, TEV stages, konstants, lighting channels and lights, textures); `PUNCHOUT_PROBE_DIR=dir` saves the frame's texture copies. `PUNCHOUT_PROBE_SOLO=<draw>` draws that one unblended, so the probe shows what its pixel shader gives; `PUNCHOUT_PROBE_SOLO_MODE=z` (and `c`) also sets its depth test to always (and culling off).

## Input (`wpad.cpp`)

WPAD is replaced, and KPAD is lifted on top of it. The remote is held sideways and buttons only, with no motion controls, per the design targets. Which inputs press which of its buttons is the player's choice, in the settings file (below). By default the first pad maps as:
- D-pad or left stick: the cross;
- A: 2;
- B: 1;
- X or Y: A;
- Start: +;
- Back: −;
- Guide: HOME.

Every controller SDL lists is opened and their buttons are added up (the first listed can be a virtual pad or a wheel's base). **A second player** (`[controls] second_player`, off by default) takes one controller as a second remote on channel 1, with the same pad buttons: `second controller` gives player one the first controller to have a button pressed (with the keyboard and mouse) and player two the next; `first controller` leaves player one on the keyboard and mouse and gives player two the first controller. The second remote connects when its controller has pressed a button and disconnects when it's unplugged (the game's connect callback, as a remote coming and going); it has buttons, rumble and a pointer of its own, moved by its controller's right stick (Head-to-Head's menus ask player two to choose). `PUNCHOUT_INPUT2` and `PUNCHOUT_POINTER2` script them in tests.

**The speaker** (`speaker.hpp`, `[controls] speaker`): the game mixes each remote's sound in AX at 6 kHz, encodes it 40 samples at a time with the SDK's encoder and sends the 20 bytes with `WPADSendStreamData`, 150 times a second. The remote's side is here: Yamaha's 4-bit ADPCM decoder (a step's eighth plus a whole, half and quarter of it for the code's bits, each rounded down), a queue of one to four blocks per remote, and each audio DMA buffer adds the queued sound, resampled linearly and scaled by the remote's volume, to both channels. `WPADControlSpeaker`'s "on" resets the decoder, as the game's encoder starts afresh after it; mute and unmute are kept. `punchout --check-speaker <disc>` calls the game's own lifted encoder on five test signals (2,000 blocks) and checks that the signal and step it keeps are the decoder's after every block.

The keyboard's defaults are the arrows, Z and X for 1 and 2, C or Space for A, Enter for +, Backspace for − and H for HOME. The pointer is real input, since the menus need it. The runtime places the sensor bar's two lights where the remote's camera would see them, after Dolphin's camera geometry. KPAD then works out the pointer from them as on hardware. The mouse over the picture moves the pointer, and its left button is A. The right stick also moves it, a screen's width a second. The angles are calibrated so the pointer lands where the mouse is, with the bar below the TV, the console's default setting.

## Settings (`settings.cpp`, v0.13.2; rebuilt in v0.18.0)

One copy of the game runs on a data folder at a time: it takes `punchout.lock` there at start (an unshared handle on Windows, `flock` elsewhere), and a second copy says so and closes (exit code 3); the game's reset lets go of it for the copy it starts. Side-by-side runs give each its own folder (`PUNCHOUT_SAVE_DIR`).

`punchout.ini` sits in the game's data folder, next to the saves. The first run writes it with every key and comments; the settings menu (`menu.cpp`) changes it and saves it back through a temporary file. Its layout follows the other Qilin recomps (BeatTheBeat's `beatthebeat.ini`):
- `[display]`: `fullscreen`, `monitor`, `aspect` (console, auto or width:height from 4:3 to 4:1: a picture wider than the console's, `enhancements.md`) and `hud` (edges, middle, stretched), `scaling` (integer, fit, stretch), `smooth`, `look` (plain, crt), `scanlines` and `mask` (0-100), `internal_scale` (1-8, or auto: the smallest that fills the screen line for line; 1 by default, from the next start; `PUNCHOUT_SCALE` overrides it), `anisotropy` (1, 2, 4, 8, 16), `msaa` (off, 2, 4 or 8 samples a pixel, at most what the GPU has; off by default: polygons' edges smoothed, and alpha-tested cut-outs' with the test made for each sample; the game's EFB copies read the samples resolved; multisampled draws interpolate their colours and texture coordinates at the centroid, `renderer.cpp`'s `with_centroid`, so a texture seam shows no dots of the wrong colour), `true_color` (on: every pixel keeps its 24 bits, as Dolphin's "Force 24-Bit Color"; off: the console's 18-bit colour with its dither wherever the game draws with alpha, and its copies narrowed as the console narrows them), `vsync`, `gpu`.
- `[controls]`: `sound_device` (a playback device by its name, from the next start; empty, one that isn't connected or one that won't open: the system's default, which SDL follows when the system's changes), `sound_latency` (the sound queued ahead of the device, 10 to 200 ms, from the next start; 40, the default; raised to what the device can be kept fed with), `rumble`, `second_player` (off, second controller, first controller), and each of the remote's buttons, in the player's terms (`up down left right one two a plus minus home`), with a comma-separated list of inputs:
  - `pad:<Xbox name>` (Up Down Left Right A B X Y Start Back Guide LB RB LT RT L3 R3); A, B, X and Y are the face buttons printed with those letters (SDL's button labels: a Switch Pro controller's or Joy-Con's A is its east button, a GameCube-style pad's B its west one), and on a pad without those letters (PlayStation, unknown) the Xbox positions: A south, B east, X west, Y north (`pad.hpp`, `face_buttons`);
  - `key:<SDL key name>` (not Escape, F1, F3, F9 or F11, which are the program's);
  - `mouse`, its left button.

  An empty list leaves the button unused. Controls the file doesn't mention keep their defaults.
- `[console]`: what `SCGetLanguage`, `SCGetAspectRatio` and `SCGetSoundMode` answer (`sc.cpp`): `language` (1-5 on the European disc; one the disc lacks gives its default), `widescreen`, `sound` (mono, stereo). The window's picture follows the aspect ratio (wider where `[display] aspect` asks, in frames with a 3D scene).

v0.17.0's `settings.ini` (`[video] scale` and `[controls]`) is read once, written out as `punchout.ini` and renamed `settings.ini.old`; a `key:Escape` in it becomes `key:H`.

Also in `[display]`: `smaa` (SMAA anti-aliasing), `fsr` (AMD FSR 1 where the picture is shown larger than drawn) with its `sharpness` (0-100), `fsr3` and `fsr3_frame_generation` (`enhancements.md`), `texture_lod_bias` (-2 to 2 in quarters), `low_latency` (with vsync, at most one frame waiting for the display), `frame_rate` (original, display, unlimited), `performance_overlay`, `match_refresh` (full screen: a refresh that is a multiple of 60 Hz at the same resolution), `variable_refresh` (a G-Sync, FreeSync or VRR display), `hud_placement` (original, custom) with `hud_inset_x` and `hud_inset_y` (0-25 percent), and `texture_dump` and `texture_load` (texture packs); an older file's `preset` (original, low-end, desktop) is read as the settings it stood for. Also in `[controls]`: `controller1` and `controller2` (the controller each player chose in the menu; empty: automatic), `stick_threshold` and `trigger_threshold` (5-95 percent), `pointer_deadzone` (0-95), `rumble_strength` and `volume` (0-100), `mute_unfocused` and `speaker` (the Wii Remote speaker's sounds, from the PC's). The file the game writes says the same beside each key.

The main thread turns the pad, the keys and the mouse into the remote's buttons after each poll; WPAD turns those into its own bits. A line that doesn't read (an unknown name, section, button, key, preset or look; a number out of range; a control set twice; a reserved key) doesn't stop the game: that setting goes back to its default, the others are kept, the file as it was is kept beside it as `punchout.ini.bad` (`.bad.1` and on when there is one already) and a clean one written (where that copy can't be made, the file is left alone and no change is saved that run), and the log and a note on screen name each line and why. A file that can't be read at all leaves it untouched: the game plays with the defaults and saves no change that run.

`punchout_settings_test` checks that every setting reads back as written, that edits and legacy settings files are read, that the old file carries over, and that mistakes are reported.

## The settings menu and the window's picture (`menu.cpp`, `host/src/display.cpp`, v0.18.0)

- **Pause:** opening the menu asks for a pause (`request_pause`); the guest's running thread parks at the start of the next retrace interrupt (`park_if_requested` in `vi.cpp`). Only one guest thread runs at a time, so the game stands still. The time base leaves out the time parked, so OSGetTime, alarms, the retrace and the audio go on from where they were. The main thread shows the last picture again (`present_again`) with the menu over it.
- **Drawing:** each present draws into the window image with dynamic rendering: black, the picture through its look in the rectangle the scaling gives, then the overlay (Dear ImGui's Vulkan backend). Before the look, where the settings ask, the picture goes through `host/src/post.cpp` (Billy Hatcher's and Mario Kart's): SMAA 1x at its own size, then AMD FSR 1 (EASU, then RCAS at the sharpness asked for) up to the size it is shown at, where that is larger and the scaling isn't whole multiples. Their GLSL is `host/shaders/post/` over the authors' own sources (fetched and pinned by `host/shaders/post/third_party.txt`, never committed), compiled into `host/src/post_shaders.inc` by `tools/build_shaders.py`; FSR's two passes are compute shaders, so the option is greyed out on a queue without them. Whole multiples are of the console's picture, 853×480 at 16:9. The looks are `host/shaders/plain.frag` (the sampler is bilinear or nearest) and `crt.frag` (after the APB recomp's: Gaussian beams on the console's raster lines, wider when brighter, so average brightness is kept; gaps that fade where a line gets under two window pixels; an aperture grille in window pixels). `qilin_vktest` checks fill, whole multiples, and the CRT's beams against values worked out by hand, that SMAA blends a staircase and leaves flat areas alone, and that FSR sharpens an edge beyond bilinear, keeps flat areas and stands aside at whole multiples.
- **Input while open:** the display's event hook gives every SDL event to the menu first; while it's up the game gets none (and no buttons). F11 and Alt+Enter are the display's, open or not.
- **Binding by pressing:** *Add* takes the next key (by its SDL scancode name, as `key_code` reads it), or the next pad button or click not already held when it began (read from the display's buttons). Meanwhile ImGui's mouse and gamepad navigation are off, until the press is let go.

## Frame pacing, sound, logs (`vi.cpp`, `os.cpp`, `priority.cpp`, `host/src/display.cpp`, `host/src/audio.cpp`, `runtime/src/report.cpp`)

- **Retraces** come from the host clock, one at a time (`poll_retrace`). The period is 60 Hz until the main loop matches it to the display (`set_retrace_rate`, checked every second): the display's refresh, or a whole fraction of it (up to an eighth), when that is within half a percent of 59.94 or 60 Hz (`host/pacing.hpp`, the same test fullscreen picks an even mode by); otherwise, and without vsync, a free 60 Hz. (Before, only fractions up to a quarter counted, so a 300, 360 or 480 Hz mode that fullscreen took as even ran free, with uneven frames.) More than a frame late, the schedule restarts from now rather than posting the missed retraces in a burst.
- **Idle waits** (`idle_sleep`) to a timer's deadline sleep on the condition variable until 1.5 ms (Windows, with `timeBeginPeriod(1)`) or 0.25 ms (elsewhere) before it, then yield until it; a wake (`wake_idle`) ends either part. A wait that is only an upper bound (the millisecond cap in `poll_loop`) just sleeps.
- **Priorities** (`priority.cpp`): game threads, the GPU command thread and the main loop high; shader compilers and the cache saver background. On Windows the process itself runs at above-normal priority (`tune_process`; `PUNCHOUT_PRIORITY=normal` leaves it normal), so another program's busy threads (a build) don't hold the game's back: in a normal process our high threads are only one level above theirs, which Windows' temporary boosts (input, I/O completion, the foreground) catch up with; now they are three above, and the background ones one. From Mario Kart: Double Dash!! QilinRecomp.
- **Presenting**: with vsync and `VK_KHR_present_wait`, a frame waits for the previous one to reach the screen before acquiring an image (bounded at 50 ms), keeping one frame queued at most. `QILIN_NO_PRESENT_WAIT=1` disables it. Where the driver has `VK_EXT_swapchain_maintenance1`, each present carries a fence, and a swapchain image's semaphore is signalled again, or destroyed with an old swapchain, only once its last present's fence has come; `QILIN_NO_PRESENT_FENCES=1` leaves that off.
- **Vblank steering** (`main.cpp`, `steer_to_vblank`; Windows): with the retraces locked to the display, the time from each present to the next vblank (DwmGetCompositionTimingInfo) is held at max(3 ms, 1 ms + 4σ) by a PI loop on the retrace clock's speed (`set_retrace_speed`, ±0.2%; Kp 1/s, Ki 0.25/s²), as in Beat the Beat.
- **Sound** (`host/src/audio.cpp`): the sound waits in a queue of our own (`AudioQueue`), which SDL's device thread empties as it plays (the stream's callback asks for what it needs, so nothing waits inside SDL and the queue's length is exact). It is steered to its target with SDL's frequency ratio (±0.5%, `audio_rate_ratio`): 40 ms, or twice the device's piece and 10 ms where the device takes more than 15 ms at a time. Past twice the target the oldest sound is dropped down to the target, and a queue run dry plays nothing until the target's worth is back; the device is still given all it asks for, the missing part as silence, and each such edge (and a trim) is ramped over 2 ms (`AudioTransitions`), so neither clicks. A device that won't start, or that SDL fails on, is retried every second while the game plays on silently; one chosen by name that stops asking for sound for a second (unplugged) is given up for the system's default. Before (to 2026-11-21) the queue was SDL's, dropped only over 200 ms and "dry" only when SDL reported exactly nothing queued: after either side stopped for a moment (the sound device under a fight's load, on the owner's PC) the queue stayed that much longer, 110-200 ms in fights, heard as sound lagging the picture, and at 0.5% it took minutes to play off. The log's sound line has the target, the times it ran dry, and how much was dropped. `PUNCHOUT_AUDIO=1` gives a headless run its sound (with `SDL_AUDIO_DRIVER=dummy` in tests); `qilin_frame_times_test` checks the queue's rules.
- **Where the time goes**: the renderer writes GPU timestamps at the start and end of each frame's command buffer (`RecorderStats::gpu_ns`); `Display::take_present_stats()` is the time spent waiting to present. `report_timing` in main.cpp puts them, the recording and drawing times and the sound queue under F3's graph each second and in the log each 5 s.
- **Logs and crashes** (`runtime/include/qilin/rt/report.hpp`): rt::log and rt::fatal also write to `punchout.log` in the user folder (`punchout.old.log` the run before), which starts with the build, `<the game> QilinRecomp <version> (<OS> <arch>)` (`set_build`), named again in a fatal error's or a crash's report. The crash handler (signals; Windows' unhandled-exception filter; std::terminate) reports with the registers and back chain of the guest thread it happened on (`set_thread_cpu`, set by start_game and each guest thread's host thread). A watchdog thread in main.cpp logs a game that draws nothing for 10 s unpaused, or a main loop stopped for 5 s.
- **Dynamic blend state** (`Gpu::dynamic_blend`, `dynamic_logic`): with VK_EXT_extended_dynamic_state3 the renderer keys pipelines on `base_key` (topology, depth output, vertex layout; the logic op only where it's static) and sets blending per draw (`set_dynamic_blend`, again after each copy, whose pipelines don't have it dynamic); the full keys are still what `pipelines.keys` remembers.
- **Measuring**: `Display::frame_times()` keeps the intervals between new frames presented (`host/include/qilin/host/frame_times.hpp`, 1200 frames); F3 or `performance_overlay` shows them, and the log has them and the retraces' lateness every 5 s.

## Hardware registers (`hw.cpp`, v0.12.0)

Each device maps its own ranges of `0xCC000000`-`0xCD00FFFF` (the GPU's CP, PE, PI and write-gather pipe; the DSP; the audio interface). An access outside every range is fatal and names the address.

## Sound (`dsp.cpp`, `ax.cpp`, v0.12.0)

AI, AX and DSP are lifted; the hardware under them is emulated.
- **The DSP's registers:** the mailboxes both ways, the control register (reset, halt, init, the three interrupt flags with their enables, written 1 to clear), the audio DMA (source, length in 32-byte blocks, blocks left). The interrupt is a level, as on hardware: while a flag is set with its enable, the OS's handler for it runs (5 AI DMA, 6 ARAM, 7 DSP), again until it's acknowledged. The OS's own mask functions set those enables, as the real OS does.
- **The microcode:** the DSP starts in its ROM's task loader, which takes the uploaded program's address, length and start by mail. The program is identified by its hash; three Wii AX versions are known (they differ in command numbering and parameter-block layout), and an unknown one is fatal. Punch-Out!! boots `4CC52064`.
- **AX at a high level** (`ax.cpp`): the mail protocol (`0xBABE` + length, then the list's address; `DSP_SYNC` after the output, `DSP_YIELD` at the end, then the task manager's resume or continue), and every command: buffer setup, the voice list, aux send and return, the compressor, the output (96 stereo samples, every 3 ms), the Wii Remote speakers' buses. For each voice: the accelerator reads ADPCM, PCM8 or PCM16 from memory with its loop rules; a sample-rate converter (polyphase if `dsp_coef.bin`, a dump of the DSP ROM's table, is in the user folder, else linear); the volume envelope, low-pass and biquad filters; per-bus volumes with ramps. Formats, arithmetic and order are Dolphin's facts; the code is ours.
- **The audio DMA** is the clock: 8 samples a block at the AI's rate (32 kHz). When a buffer has played it reloads and raises the AI DMA flag; AX answers by queueing the next buffer and sending the next command list, so the DMA paces all of the sound. Its samples go to SDL3 (`host/audio.hpp`); more than 150 ms queued is dropped, and if the guest falls 100 ms behind the clock skips ahead.
- **The AI's registers:** the control (rates, the sample counter running), volume, the sample counter. Its sample-counter interrupt is fatal if enabled; nothing does yet.

## Poll loops (v0.12.0)

Code that waits for an interrupt by spinning, as in `while (flag == 0) {}` or `while (RFLGetAsyncStatus() == BUSY) {}`, would never see it, because interrupts arrive at safe points. The lifter finds such loops (`recomp/src/idle.*`): a loop is a poll when no pass can tell itself from the last. It may only load, compute into registers, store into its own stack frame, and call pure getters. Nothing may be carried from one pass to the next, in registers or stack slots, on any path. Their back edges call the runtime's idle hook, which delivers what's due or sleeps until the next timed event (at most 1 ms). In this game: the DSP mailbox waits, AX's start-up and the Mii library's status loops (49 back edges, 11 functions). A scan such as `while (*p++)` isn't one, and the unit tests say so.

## Where the game stands

The game boots as `__start` boots it, runs its static constructors (which bring up the OS, DVD, VI and the heaps through the lifted OSAlloc), enters `main`, and runs: Wwise on AX with the DSP's AX microcode mixing every 3 ms, the HOME Button Menu's archives, the Mii library, NAND saves, the pointer and buttons. From the strap screen it goes through the save dialog, the intro movie, the title and the menus into fights, at the console's 60 frames a second, with sound.

Tested (2026-11-21):
- scripted runs from a fresh save and from a profile into the Exhibition practice fight and through its first rounds, headless and drawn, for 215 s at a time;
- pictures of five scenes against Dolphin, pixel for pixel (above);
- the owner's own play on Windows, fights included;
- Head-to-Head: a scripted run (both players' presses and pointers: `PUNCHOUT_INPUT2`, `PUNCHOUT_POINTER2`) registers the second remote, picks player two's Mii, and plays the split-screen fight; its frame matches Dolphin's.

Notes:
- A replaced function with no native code stops the game and names itself.
- **The Wii Remote's speaker.** Its sound is decoded and mixed in (`speaker.hpp`; the decoder is exact against the game's own encoder); in every scene played here the game sends it only silence.
- Smaller, where the console's behaviour isn't modelled: the DSP's polyphase resampler is linear unless the console's coefficient table (`dsp_coef.bin`, which isn't on the disc) is in the user folder, texture offsets for lines and points.

## Reliability additions (v0.22.0)

Audio callbacks and producers now share the SDL stream lock; see `host/src/audio.cpp`. Cancelling a parked guest releases its mutexes, withdraws inherited priorities and wakes its native thread to unwind. Shared ownership retains the old thread until it exits even if the guest address is reused; sleep completions carry generation tokens.

[Recovery and controller behaviour](reliability-and-recovery.md) documents bounded save history, restart-time restoration, explicit assignments, reconnection and focus behaviour. [Fight-timing validation](timing-validation.md) explains the paired-capture tool and its evidence requirements.

## Next

1. **The renderer's gaps** as the game reaches them, and checking pictures against hardware behaviour on the player's PC.
2. **The rest of the game's paths:** what the menus, fights and movies reach that the front end doesn't.
