# Prior art: Wii and PowerPC recompilation, and this game (researched 2026-11-18)

What exists, what each project chose, and what it means for this one (C++23, Vulkan 1.3, cross-platform including low-end ARM boards, efficiency and reliability first, the same targets as GBTGhoulies--QilinRecomp). Sections 4–9 are RhythmHeavenFever--QilinRecomp's survey, which applies to every Wii game, carried over unchanged.

## 1. Sibling projects: GBTGhoulies--QilinRecomp and RhythmHeavenFever--QilinRecomp
- **GBTGhoulies--QilinRecomp** (Grabbed by the Ghoulies, Xbox) set the requirements and scope this project shares: static recompilation to C++, the platform's system libraries replaced natively, Vulkan 1.3 only, a Raspberry Pi 4–class board as the low-end reference.
- **RhythmHeavenFever--QilinRecomp** (Beat the Beat: Rhythm Paradise, Wii) applied them to the Wii, and wrote the recompiler core this project started from (v0.4.0): the DOL loader, the Broadway decoder and its binutils cross-check, function discovery and CFG, coverage, the CLI, the tests and CI.

**Takeaways:** the core is game-independent apart from the supported build's hash. Punch-Out!! exercised it harder (56% more code, three times the indirect calls) and needed four new switch rules and a soundness fix (`recompiler-core.md`). They belong in the shared core, so they should go back to RhythmHeavenFever--QilinRecomp too.

## 2. This game: no decompilation, no symbols
- There's no public decompilation of Punch-Out!! (Wii), and none of the public Wii symbol collections (for example `riptl/wii-symbols`, 21 game IDs) has `R7P*`. The disc ships no linker map or ELF.
- What the game does give: the SDK's build banners, MSL's and MetroTRK's strings, C++ class names in `.rodata` (`AK::`, `homebutton::`, `nw4hbm::`, Next Level Games' `nl*`, `Sl*` and `FE*` classes), and a disc whose file names are readable (`art/`, `art/wwiseaudio/SoundbanksInfo.xml`).
- The libraries it shares with other games have names elsewhere: the Revolution SDK, MSL, the EABI runtime and MetroTRK are named by the Rhythm Heaven Fever decomp (CC0, vendored in RhythmHeavenFever--QilinRecomp) and other Wii decomps (Wii Sports, Super Paper Mario, Mario Kart Wii); the HOME Button Menu and `nw4hbm` by the decomps that link it.

**Takeaways:** names for the libraries come from matching against those decomps by function size sequences and strings, as RhythmHeavenFever--QilinRecomp ported US names to PAL; the game and engine code keep address names, with class names where vtables give them. Done for the Rhythm Heaven Fever decomp in v0.2.0 (`code-analysis.md`): it names 1,988 functions of the SDK, MSL, the EABI runtime, the HOME Button Menu and RFL.

## 3. Audiokinetic Wwise on the Wii
- Wwise is a commercial sound engine; its Wii version runs on top of AX and includes Wii Remote speaker output (`CAkWiimoteMgr`). The game's banks were generated with Wwise's authoring tool (the disc keeps `SoundBanksGeneration.log` and `SoundbanksInfo.xml`, which name the version and every event).

**Takeaways:** Wwise is lifted with the game, like NW4R's sound code in Beat the Beat, and AX underneath it is replaced. The banks' metadata on the disc will help name Wwise's functions and check its behaviour.

## 4. DolRecomp, ModernGekko, RecompCore (ExpansionPak)
- **DolRecomp:** a static recompiler for GameCube and Wii DOLs and RELs (and early Wii U), with C and LLVM back ends. It handles the CPU side only; the README leaves graphics, audio, input and the platform to the host.
- **ModernGekko:** "a runtime for GameCube/Wii recomps", crediting the Dolphin team as its foundation, with a code-mod ABI. **RecompCore** is the Dolphin-derived runtime underneath it (per-file GPL-2.0-or-later). Games in its hall of fame include Super Mario Sunshine, Brawl, Melee, Luigi's Mansion and Kirby Wii.

**Takeaways:** proof that CodeWarrior-compiled Wii code recompiles statically. The model (C output, guest registers in a context struct, an interpreter for whatever the translator doesn't cover, Dolphin's hardware emulation as the runtime) is what we're avoiding, for the same reasons Ghoulies avoided xboxrecomp's.

## 5. CastawayRecomp and BlackKnightRecomp (yunophilia) — Wii, static, C++
- *The Sims 2: Castaway* statically recompiled to C++ for Windows x64 and Linux x64; the recompiler and most of the runtime come from the same author's BlackKnightRecomp. Function names and starts come from a linker ELF the disc happens to ship.
- The recompiler decodes every Gekko/Broadway instruction, paired singles and quantised loads and stores included, and emits one C++ function per guest function.
- **The game's own Revolution OS runs recompiled; guest threads are host fibers.** VI, PI, CP/PE, DSP/AI, EXI, SI and IPC are emulated at a high level, IOS's `/dev/di` and `/dev/fs` are served from the installed disc files and a `nand/` folder. GX renders through Direct3D 11 (DXVK on Linux); audio goes through an AX HLE to SDL3. GPL-2.0-only, with Dolphin-derived runtime code.
- Testing: an end-to-end TAS script that plays from first boot, saves, quits and reloads, checking game memory at each step; headless on Linux.

**Takeaways:** a working Wii static recompilation with the same CPU decisions as ours. Its system boundary is lower than ours (the SDK runs recompiled on emulated hardware registers); ours replaces the SDK's hardware-facing libraries, as Ghoulies replaces the kernel and D3D, so no hardware register emulation is needed beyond the write-gather pipe. Fibers for guest threads are a data point for the scheduler decision. The TAS-style end-to-end test is worth copying at step 5.

## 6. NWiiRecomp (BlackLineInteractive) and Mario Kart Wiicompiled (patchzy)
- **NWiiRecomp:** a static recompiler and runtime for GameCube and Wii, PowerPC → C++, stating no instruction-level emulation and no Dolphin code; it implements the time base and decrementer, and paired singles with GQR-based quantisation.
- **Mario Kart Wiicompiled:** announced in July 2026 as the first static recompilation of a Wii game, in public beta since August, with Windows and x86-64 builds and, since September, an aarch64 one.

**Takeaways:** Wii static recompilation is now practical and done more than one way; none of these targets Vulkan 1.3 with an ARM board as the low-end reference.

## 7. XenonRecomp and ReXGlue (Xbox 360) — the most mature PowerPC → C++ lifters
- **XenonRecomp** (hedge-dev; Unleashed Recompiled) converts Xbox 360 executables into C++ that compiles for any platform; jump tables and other details come from configuration. Exceptions aren't supported. **ReXGlue** builds on it with a Xenia-based runtime and C++23 output, tracks which registers it can keep as locals, models CR fields for branches, and implements the MSR's interrupt-enable bit as a global lock.

**Takeaways:** a different CPU (64-bit, VMX, no paired singles) but the same instruction-set family; their CR handling and register-as-local tracking are the nearest prior art for our lifter's register model.

## 8. Dolphin
- The reference emulator, GPL-2.0-or-later. Its CPU interpreter documents Broadway's corner cases from hardware tests (paired-single rounding, the estimate tables, quantisation), and its GX and AX code define what correct output looks like.

**Takeaways:** ground truth for behaviour. Some of the code was once written after Dolphin's, and may have been adapted from it. The parts found to be so were replaced on 24 December 2026 and are listed below.

**Used so far** (v0.5.0, from a checkout of `master` at `438b557`, 2026-11-18): `divw`'s results where the architecture leaves them undefined (`Interpreter_Integer.cpp`), and for floating point the NaN rules, NI flushing, single rounding with frC rounded to 25 bits, the single multiply-add's one rounding, `fctiw`'s result pattern, the bitwise `lfs`/`stfs` conversions and the `fres`/`frsqrte` tables (`Interpreter_FPUtils.h`, `Interpreter_FloatingPoint.cpp`, `Common/FloatUtils.cpp`), plus 57 `frsqrte` input/result pairs from its unit tests as known answers.

**Replaced on 24 December 2026.** Of those, the estimates and the functions named here no longer come from Dolphin, and neither do the test pairs:

- **The processor's estimates of 1/x and 1/√x** (`fres`, `frsqrte`, `ps_res`, `ps_rsqrte`) in `runtime/include/qilin/rt/cpu.hpp` are the author's own code, written on 22 December 2026 for AV-Flipper QilinRecomp and used here since 24 December 2026, in place of code adapted from Dolphin's [FloatUtils.cpp](https://github.com/dolphin-emu/dolphin/blob/master/Source/Core/Common/FloatUtils.cpp) (Copyright 2018 Dolphin Emulator Project, GPL-2.0-or-later). The special cases and accuracy are from IBM's *PowerPC 750CL RISC Microprocessor User's Manual* (preliminary version 1.0, 2007). The 64 line segments are computed at compile time as best straight-line fits. How those fits are rounded and divided was worked out by comparing them with the values in Andrew Church's [PowerPC 750CL tests](https://achurch.org/cpu-tests/ppc750cl.s), and all 64 are the same.
- **`store_single`, `store_single_ftz`, `load_single_nan`, `round25`, `madd_single` and their helpers** in the same file were also written anew for AV-Flipper QilinRecomp on 22 December 2026 and are used here since 24 December 2026, to replace versions that appeared to be adapted from Dolphin. They were written from a specification of the hardware's behaviour, by an author who had not opened the old versions or Dolphin's source. Its sources for these are IBM's 750CL manual and Andrew Church's tests. Where neither settles a point (`stfs` of a value too small for a single), the result is the one the old code gave.
- **Andrew Church's PowerPC 750CL tests** ("No copyright is claimed on this file"): the segment values and individual results in `recomp/tests/tests.cpp` and `recomp/tests/fp/fp_check.py`. The file says its routine was validated on a real Espresso, the Wii U's 750CL-compatible processor. It doesn't say how its author obtained the segment values. They replace the 57 `frsqrte` test pairs from Dolphin's FloatUtilsTest.cpp and TestValues.h (Copyright 2018 and 2021 Dolphin Emulator Project, GPL-2.0-or-later).
- **The graphics chip's shaders and what goes with them** were written anew on 24 December 2026, in place of versions that may have been adapted from Dolphin's: `punchout/shaders/state.glsl`, `gx.vert`, `gx.frag`, `copy.frag` and `fsr3/motion.vert`, and the SPIR-V of all five; in `punchout/src/recorder.cpp` the lights, the viewport and scissor, the pixel centre and depth range, and the fog's terms; and in `punchout/src/renderer.cpp` the table that makes logic operations by blending. They are the author's own versions from Billy Hatcher QilinRecomp and AV-Flipper QilinRecomp, fitted to this renderer from a specification in words by a writer who had not opened the old versions, their compiled forms or Dolphin's source. The sources are [libogc](https://github.com/devkitPro/libogc)'s `gx.h` and `gx.c` (zlib licence; facts only), YAGCD, and Nintendo's US patents 6,580,430 (fog), 6,639,595 (lighting), 6,664,958 (Z textures), 7,002,591 (indirect textures), 7,034,828 (the texture environment), 7,061,502 (alpha test), 7,184,059 (copies out of the frame buffer) and 7,307,640 (emboss). Where none of them settles a point, the specification gave the result the old version had, and the comments say "observed". The tests' expected values are worked out by hand from the same sources.
- **The sound mixer** (`punchout/src/ax.cpp`), whose earlier version took its formats, arithmetic and order of operations from Dolphin's AX code, was written anew on 24 December 2026 from a specification in words, by an author who had not seen the old file or Dolphin's source. The specification's author had read the old file, and grounded the rules in other sources: the games' own AX microcode, run on a DSP model with made-up sounds and lists; the games' code that talks to it; the Wii Sports decompilation's AX headers (ogws, CC0); Nintendo's patents US 7,369,665 (the mixer) and US 6,643,744 (the accelerator that reads samples); and devkitPro's libogc and libaesnd. A few rules of the accelerator have no such source and keep what the old file did, chiefly what happens when an ADPCM sound's end address falls on a frame's header. The DSP model that ran the microcode is AV-Flipper QilinRecomp's, which names Dolphin as the source of some facts about the DSP. No microcode is in this project.
- **The DSP's mailboxes, the ROM's loader and the control register** in `punchout/src/dsp.cpp` were written anew on 24 December 2026 from a specification in words. The writer didn't open the text they replace or any emulator's source. The facts are libogc's (`dsp.c`, `system.c`; zlib licence), and carried over from the GameCube; the Wii games' own OS code wasn't examined for this. How long the init code bit stays set isn't known: here it is a microsecond.
- **Releases made before this change contain the old code**, and stay under the licences they were distributed with.

## 9. GNU binutils' `broadway` disassembler
- `objdump -M broadway,raw` decodes the 750CL's instructions with the paired singles, without simplified mnemonics. It is our decoder's cross-check (`tools/check/verify_decoder.py`). It differs from Broadway in reviewed ways: it leaves out `mftb`, accepts `fsqrt`, `fsqrts`, `tlbia`, `tlbld` and `tlbli` (not on the 750CL), accepts later ISAs' hint fields that are reserved on Broadway, and doesn't check several invalid forms. The full list is in the script.

## Decisions changed or added
1. **Core:** RhythmHeavenFever--QilinRecomp's recompiler core, extended where this game needed it; the extensions go back to it.
2. **Decoder:** our own, cross-checked against binutils on every word, in CI over a sweep of the encoding space (unchanged).
3. **Names:** no decomp exists for this game. Libraries are named by matching against the CC0 Rhythm Heaven Fever decomp and other Wii decomps; the rest keeps address names, with class names from vtables.
4. **System boundary:** replace the SDK's hardware-facing libraries at their API (no hardware register emulation beyond the write-gather pipe); lift the C/C++ runtime, the pure-software SDK libraries, THP, RFL, the HOME Button Menu, Wwise and Next Level Games' engine. Confirm per library in analysis.
5. **References:** Dolphin for behaviour and timing; CastawayRecomp's TAS test as the model for our end-to-end test.
