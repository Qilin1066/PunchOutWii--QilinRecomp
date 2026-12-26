# Reliability and recovery

## Save history

Before changing a NAND file, the runtime keeps a flushed previous copy in
`save-backups/` beside `nand/` in the user's data folder. History is bounded
to five completed copies per file, outside the emulated NAND. Temporary
copies are not listed as recoverable saves.

A safe save writes into NAND's `/tmp`. Its close checks earlier write
failures, flush and close, then backs up the last complete save and replaces
it. If any required step fails, the previous save remains. Direct writes
back up once before their first modification and report write/flush errors;
they retain the Wii API's in-place semantics. A backup-storage failure is a
save failure, logged with its reason, so the game cannot report a safe save
as successful while its previous copy was discarded.

Open **F1 → Game → Previous saves** to select a version. **Restore and
restart** queues the selection, saves settings and restarts. On startup,
before the guest opens any files, the runtime stages that version, backs up
the current save and replaces it. Staging occurs before history pruning, so
restoring the oldest retained version remains safe. The pre-restore version
is itself recoverable. Restore requests reject paths outside history and
symlinked paths. A request that cannot be carried out is reported before
boot and set aside as `restore-save.failed.txt`, so the next start plays the
current save instead of stopping at the same request again.

A save another program holds (a virus scanner, a cloud folder, a backup) is
waited for, two seconds at most. The game is then told ACCESS, never that the
save isn't there; the player is told on screen; and writing, moving and
deleting it are refused until the game has read it
(`host/include/qilin/host/held_save.hpp`, the same file in the sister ports).
The shared Mii database held so is left as it is for that start.

This is file history. A multi-file game's transaction boundaries are not
inferred, and this is not a general NAND save-state system. Each entry shows
which file will be restored and its backup time (the computer's own time).

## Controllers

The default single-player mode still accepts all controllers. Optional
player-one and player-two assignments are saved. Identity uses the device's
GUID and serial where available, otherwise GUID/name and an instance slot.
Indistinguishable pads without serials are assigned by connection order when
both are absent; software cannot recover a physical distinction the driver
does not expose. Reset automatic player order in Controls to assign them again.
Disconnecting one pad leaves its player slot reserved. The other player does
not move. Reconnecting the identifiable pad reclaims its slot. A device
explicitly assigned to one player is excluded from the other player's
automatic choice. Missing explicit devices stay disconnected.

Controls also expose stick/trigger thresholds, pointer dead zone, rumble
strength, volume, optional background muting and the sound device by name
(one that isn't connected plays on the default). Release thresholds are five
percentage points below press thresholds. Focus loss clears physical input
and stops rumble; rumble uses renewable short leases. Closing settings waits
for gameplay controls to be released before forwarding them again.

## Reports

**F9** captures the next four pictures shown (or, with the menu open, the paused one; with the game showing no new picture for a second after F9, the picture as it is, marked as stuck) as PNG, with the log so far, the settings and what the program knows of the machine, into one tar in `captures/` in the data folder; the place is shown on screen and logged (from Mario Kart: Double Dash!!'s and Ridge Racer 7's). The log alone is `punchout.log` there (`punchout.old.log`: the run before).

## The graphics device lost

The driver can stop or reset the GPU while the game runs (a driver's fault or its update, a graphics card overheating or
overclocked too far, the PC woken from sleep): every Vulkan call then answers `VK_ERROR_DEVICE_LOST`. The game goes on
where it was. `host::check` throws `host::DeviceLost` on a thread that asked for it (`throw_lost`), and the main loop
takes it (`draw_again`, main.cpp): a save under way finishes, the game is parked at its next retrace, the window, the
device, the renderer and the menu are made again, and the game's time goes on. The threads that compile pipelines or
bring textures ahead end quietly on a lost device; the drawing thread says it. Lost three times within two minutes, or
with no device to be had, the game ends with the reason, its saves kept.

Everything is made anew from the game's memory: textures are decoded again (`textures_lost`; a frame recorded before
carries the old `textures_age` and goes back undrawn), the kept vertices are sent again from the copy the processor
keeps, and the pipelines come from the cache on the disk. A picture the game copies from the EFB is only on the
graphics card. One copied every frame is back with the next frame. One made once and shown for long (the Miis' faces,
made as a scene loads) is read back once, a second after it was made, and kept in the computer's memory
(`gx::keep_copy`): the new renderer gets it from there. That costs one small copy on the graphics card for each such
picture, and nothing for those made anew each frame. **Not brought back**: such a picture made in the last second or so
before the loss, one over 16 MB (a whole picture at a high internal resolution), or any past 64 MB of them (a quarter of both on phones and on graphics cards with under 2 GB). Its place
shows what the game's memory holds there, blank as a rule, until the game makes it again, usually with the next scene.

The controllers stay open meanwhile (`Display::leave_pads`): SDL's gamepad part goes on while the window is made anew, and the next display takes them over with their ids, in the order the players joined.

`PUNCHOUT_TEST_DEVICE_LOST=<seconds of game time>[,<seconds>...]` takes the driver's answer to a frame then for a lost device. Until a card can be drawn with again the window waits and can be closed (`Display::wait_for_card`); `QILIN_TEST_NO_CARD=<n>` answers the first `n` looks for one with no.
`punchout_render_test --lost-device` loses it at a frame's end, in the middle of one and while pipelines are made, and compares
the picture after it with that of a renderer that lost nothing; and one copied once long before.

## Updates and checks

The source launchers remember a changed disc only after a successful build,
and validate `sys/main.dol`, `sys/fst.bin` and `files/`. The Windows kit's
build stamp includes hashes of the kit archive, recompiler, plan and flags,
so an update using the same version number still rebuilds. Executable copies
are staged; replacing an existing Windows executable keeps its previous
copy in `Punch-Out.exe.previous`.

Ordinary builds compile/link `punchout_runtime_check` with empty stand-ins
for generated game functions. It is a build check, not a playable game. CI
checks all runtime sources on each platform and runs Linux graphical tests
under Xvfb/Mesa. `QILIN_REQUIRE_GRAPHICS=1` turns absent graphics into a test
failure there. Machines without graphics can still skip those tests normally.
Audio tests use actual SDL dummy-device callbacks while producers change
rates and volume. Scheduler/save/audio tests also run with ASan and UBSan;
leak checking is disabled because live guest threads intentionally survive
to process exit. These checks need no disc; actual fight timing still needs
matched game captures (see `timing-validation.md`).
