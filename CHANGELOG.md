# Changelog

All notable changes to this project are recorded here, newest first. Past entries are never rewritten.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html):

- **0.x.y** while the recompiler is being built. A **minor** bump (0.**x**) is a milestone, for example a new lifter slice or the runtime booting. A **patch** bump (0.x.**y**) is a fix.
- **1.0.0** will be the first build that plays the game end to end at original spec.

Each release is a git tag (`vX.Y.Z`) with a matching GitHub release. The version is set once, in `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it.

## [Unreleased]

- A punch is on the screen about a frame sooner: each picture is shown as soon as it is done, and the spare time of each frame passes before the game reads the controls, not after ("Read the controls as late as the frame allows" on the Display page turns the second off, "Low latency" the first).
- Motion is even: about every two seconds one of the game's pictures used to stay on the screen twice as long.
- Head-to-Head: the split-screen fight has pictures between the game's frames too, on displays faster than 60 Hz.
- The ring's first moment no longer hangs for about a quarter of a second as a fight begins.
- Wide pictures (21:9 and wider): the bars under Back, Fight and Options in the menus reach the picture's sides instead of ending short of them.
- Wide pictures (21:9 and wider): a boxer's portrait no longer jumps away from its stamina bar when a punch lands.
- The quickest taps count: a button pressed and let go within a moment, or pressed twice in quick succession, was lost or counted once.
- Second player on the keyboard's number pad, for Head-to-Head without a controller (Controls, Second player).
- A controller without a right stick (a NES or SNES one, an arcade stick) moves the menus' pointer with its cross pad; so does the number pad.
- The mouse's right, middle and side buttons can be bound to controls.
- Keys or buttons of your choice for louder, quieter, a screenshot, the frame times, a pause without the menu, and the menu itself.
- The sound keeps step with your sound device's own clock. Another sound device or latency chosen in the menu plays at once.
- The settings menu by controller: LB and RB turn its pages, B closes it or answers a question with no. Its tabs and Close stay in sight while a page scrolls, and a finger can scroll it.
- A punch to the face with one button: LB and RB (A and S on the keyboard), or inputs of your choice.
- The left stick presses one direction at a time, so an "up" a little off no longer dodges instead of punching high (Controls page).
- Head-to-Head: the two players can change controllers with one button in the menu (Controls page).
- The window's size from a list; 20:9 among the picture's shapes.
- A language, screen shape, sound mode or graphics device that the game only takes at its start can be had at once: the menu offers to start the game again.
- One control can be put back to its default.
- Practice speed: the whole game at 50 to 95 percent of its speed, by a tick on the Controls page or a key of your choice, to learn an opponent's moves.
- The buttons held can be shown over the picture ("Show the buttons held over the picture").
- A count of up to five seconds before the game goes on after the menu or a pause, if you like ("Count down before the game goes on").
- When a controller went away and comes back, the game goes on by itself. Who a joining controller plays for is said on the screen.
- On a graphics card too slow for all of the game's pictures, some are left out and the game keeps its speed ("Keep the game's speed on a slow graphics card" on the Display page).
- A Wii's own save of the game (not encrypted) dropped on the window is used from the next start; the one there is kept.
- A save that goes through after a failed one is said on the screen.
- A controller's light or number says which player it is.
- A sound that keeps breaking off is said, with what helps; the log says what held up a picture that came late.
- "21:9" is exactly 21:9.
- A command the graphics side doesn't know no longer ends the game.
- Touch controls: two buttons for a punch to the face with one finger, and the stick presses one direction at a time.
- Touch controls: a thumb just beside a button counts for it, one trembling at its edge holds it, and the shortest taps count.
- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.
- Windows: saving works in a data folder with a long path; every save after the first was refused there.
- A save marked read-only (copied from a disc or an archive) no longer leaves the game on a black picture at its start.
- "Copy the save to a folder" works in a data folder with a long path.
- Closing the game, or "Restore and restart", in the middle of a save lets the game finish the save first, paused or not.
- Android: uninstalling the app offers to keep its saves.
- A settings file found empty or cut short is brought back from its last good copy.
- The game waits for the disc's folder when its drive goes away, and goes on once it is back.
- A moment without free graphics memory while a screenshot is taken no longer ends the game.
- A short lack of memory while the compiled shaders are saved no longer ends the game.
- A button or stick that hangs when the menu closes no longer blocks every other input.
- A controller that goes away while it rumbles is still when it comes back, and very short rumbles are felt.
- Sound below full volume is a little cleaner: every sample was rounded down.
- Full screen moved to another monitor takes that one's refresh rate.
- The presets leave vsync as you set it, and Low-end turns off FSR 3 and pictures between frames.
- Compiled shaders of earlier versions no longer pile up on your disk and in every start.
- Pictures between the game's frames come evenly at every refresh rate, 90, 144 and 165 Hz too. A graphics card that can't draw them all draws every second or third, and all of them again when it can.
- Phones and tablets: while the device is hot or saves its battery (on an iPad: Low Power Mode), the pictures between the game's frames are left out.
- Sound off and on: a box beside the volume, and a key or button of your choice (Controls page, "Sound off and on"). The volume stays as it is.
- Sound: mono, a left and right balance, and a night mode that makes loud moments quieter and quiet ones louder.
- The picture's brightness, contrast, gamma and saturation can be set, and colours that red-weak, green-weak or blue-weak eyes confuse moved apart ("Colours" on the Display page). As it comes, the picture is the game's own.
- "Test the controllers" on the Controls page shows each controller's sticks, triggers, buttons and battery as they arrive. Every button can be tried there; hold B for a second to end it.
- "Least delay" on the Display page sets the shortest way from a press to the picture, and to the sound.
- F3's frame times say when the graphics card or the processor is the limit, and what helps.
- Android: choose where each touch control sits before playing.
- Android: the phone itself can rumble while you play by touch, and "Feel each press" in the app gives a short vibration as a finger reaches a touch button. Both are off unless you choose them.
- The window closes at once when you quit; what is still to be saved is saved behind it. Compiled shaders are saved less often while you play.
- The settings menu asks little of the computer while you leave it open and touch nothing.
- PNG textures of a pack load faster, and screenshots are saved without holding up the game.
- docs/troubleshooting.md: what the messages mean and what helps.
- Linux and Steam Deck: the downloads read Nintendo's Switch 2 controllers by USB cable (they need the system's libusb, and leave to open the controller, which the `steam-devices` rules give).
- A rematch after a lost fight always shows the boxer's entrance and the ring: it no longer depends on how fast the disc is read (#3).
- Some rarer kinds of broken data from the game (reading or writing single pixels of the picture, unknown texture or vertex formats) no longer end it.
- Android: with another window in front (a handheld's floating panel, a game sidebar, a chat bubble, split screen), a touch on the picture goes on with the game; it stood still until that window was closed. While the game waits, the picture says why, on a computer too.
- Android: after a quick switch to another app and back, the picture goes to the window's new surface at once.
- Android: the phone's status and navigation bars no longer lie over the game.
- Phones and tablets short of memory get back what the game only keeps for later, so the system is less quick to end it.
- When the graphics driver stops, the log says what the driver reports of it, where it can.
- Setting the game up in Recomp Launcher, or with `--setup`, says before the disc is unpacked, not minutes later, that Vulkan 1.3 or room on the drive is missing. A folder with too long a path is named as the reason when a build fails.
- Recomp Launcher no longer asks for another disc when the drive is too full to unpack the one you chose, or when Dolphin's disc tool couldn't be downloaded: it says so.
- Linux: started by a program that is an AppImage, the launcher no longer takes that program's libraries for a missing graphics driver.
- Linux: the game is compiled for one C library version (2.35) instead of your system's own. It keeps starting after Bazzite, Silverblue or SteamOS go back to an earlier image, and inside a Flatpak's or Steam's container.
- Linux on ARM64: the game is compiled for every ARM64 processor, not for the one yours is known as. Where the system doesn't offer all that processor's instructions (some Snapdragons), such a game ends with "illegal instruction".
- The launcher says where the unpacked disc and the compiled files go as you choose your disc, and lets you pick another folder there.
- Reports leave out your account name in Windows' short form (`ALICES~1`), where the home folder is reached by a link, and where the name has accents, too.
- When the game froze and Windows closed it, the launcher says so.
- "This download is incomplete" is said only when a file is gone. A file that an antivirus holds for a moment is waited for.
- The launcher starts faster from FAT and exFAT drives (many USB sticks and cards): the game's files are no longer read whole each time.
- Files that Finder or Explorer leave in the download's folder no longer have the game built again.
- Sound: when the system changes to another playback device (a Bluetooth headset connecting), the game no longer stands still until that one is open.
- Steam Deck: in game mode the full screen box in the menu is the desktop's setting only, F11 leaves the game over the whole screen, and the screen's refresh rate is left to game mode.
- The first press of Enter, or of a controller's A, does what the menu's highlighted button says, in its questions too, and a key held since the game answers nothing. It did nothing where a mouse or the program itself had opened the question. The same goes for the launcher.
- The Miis' eyes, mouths and eyebrows are always their own: now and then a Mii could have grey scribbles for eyes, another Mii each time, and more often on a slow graphics card.
- Launcher 48: moving the files folder, or unpacked discs, to another place no longer loses the rest of a file the drive couldn't read to its end. Such a file stays where it is, and the launcher names it.
- The screen changing its mode just as the game starts (full screen, a monitor waking up) no longer ends the start with an error about the graphics card.
- Pictures between the game's frames: something laid exactly at the edge of the view, such as a veil over the whole picture, could be missing from some of them, so that it flickered. It stays now.

## [0.28.0] - 2026-12-27

- The settings menu and the hint at the start call Back and Start by the names on your controller: View and Menu, or Create and Options, instead of an Xbox 360 controller's.
- Android: the app speaks German, French, Spanish and Italian as well as English: your phone's language, or the one chosen for the app in Android's settings.
- The settings menu, its notices and its questions speak German, French, Spanish and Italian as well as English: your system's language, or the one you choose under "The menu's language" on the Game page. If a wording reads wrong in your language, tell us and it is corrected.
- Long texts and buttons in the settings menu stay inside the window, on small screens too.
- Phones and tablets: the settings menu leaves out what only a computer has (full screen, the choice of display, refresh rates of monitors, other windows).
- When the graphics driver stops or restarts (a driver update, a graphics card overheating, the PC woken from sleep), the game goes on where it was, each player with the same controller. It ended, and what wasn't saved was lost. While the driver is away (an update can take a minute), the window waits for it and can be closed. If it happens three times within two minutes, the game ends and says why.
- Windows: a texture pack's picture in a folder with half a character in its name (rare) is passed over; it ended the game.
- The game needs less of the processor, with the same pictures and sound: models that don't change are prepared once and kept, the console's matrix routines run faster, and the game's drawing commands take a shorter way to the graphics processor. In the first 3D scenes of a career, preparing a picture took about half the time (0.9 to 1.2 ms, where it was 1.8 to 2.2 ms).
- The fighters are moved into their poses in about a third of the time, with the same pictures and sound. It was the largest single piece of the game's own work in a bout.
- A frame stretched to a PAL picture size was taken one line too tall, which reached into the game's own memory.
- The first time you start the game, its language is your system's, if your disc has it. It was always English. A language you have chosen stays.
- Android: a new installation pauses the game while another app is in front: in split screen, under the notifications, on a call's screen. It goes on when you are back. "Pause when another app is in front" in the menu turns this on or off.
- Steam Deck: in game mode the game starts full screen. Its small window was enlarged and blurred.
- When the game stops with an error, the launcher offers "Save crash report": one file with the logs and your newest F9 capture, to send with a report. Nothing is sent by itself.
- Sound: on a Bluetooth headset whose microphone is in use, and other devices of a low sample rate, music and voices no longer have a harsh hiss or ringing over them. Every other device sounds exactly as before.
- "Previous saves" lists each copy under the date it was made on, also after your computer's clock was ahead and then set right.
- When another program (a virus scanner, a cloud folder, a backup) holds several of your saves, the message names them, those very deep in folders too. Of more than three it names two and says how many more there are.
- An extracted disc whose sys/boot.bin another program (a virus scanner, a cloud folder) holds is named as that. The file was called missing or damaged.
- A disc image that is empty, or that another program (a virus scanner, a download still running) has open, is named as that. It was called no Wii disc image. If main.dol can't be read, the message says why.
- After later updates the game is built again only when its code has changed. This update builds it once more.
- The launcher's download line and building time are wholly in German, French, Spanish and Italian. The time left was in English.
- The launcher calls a disc image damaged only when it is. A full drive or a folder that can't be written to is named for what it is.
- Windows: a download or update in the launcher that breaks off goes on where it stopped. It began again from the start.
- The launcher finishes an update that was cut off (a power cut, say) the next time you start it, and its leftover folder of over 1 GB is removed. A "Play ..." file to start is always there.
- The launcher's Update button finishes. 0.27.0 and 0.27.1 still stay at "Unpacking and installing..." when updating to this version, though it is in place by then: end the launcher (on Windows with Task Manager, or restart the computer) and start it again.
- The launcher waits longer for an antivirus that is still reading the game it has just built, and tries once more when one is in the way, where the build used to fail.
- The launcher says so when its folder is on a drive that was taken out during a build, or when the drive with the temporary files is the full one.
- Linux, Steam Deck, Mac and Android: on a device busy with other programs the game's work goes first, as it already did on Windows. On Android the system is also told how much time the game's pictures need, so that it gives them fast enough processor cores.
- Building leaves less on the disk: the recompiled code goes once the game is built (not on a Mac), and on Linux no second copy of it stays in your home folder.
- "Room on the disk" in the launcher also shows the download itself and what updates that didn't finish left beside it, which can be removed there.
- The launcher's line on which file to choose is in German, French, Spanish and Italian too.
- Windows: the game starts a little sooner.
- Windows: a disc in a very deep folder (paths of more than 260 characters) can be built and played, an .rvz or .wia image too. The launcher finds its files there, on a network drive too.
- Windows: a file with half a character in its name (rare) no longer ends the program when it lies beside a disc, and one in the data folder's old place no longer keeps the saves from being taken over.
- Linux: building the game takes less time and much less room.
- Mac: Apple's Metal accepts the game's shader again. It had refused it, and nothing was drawn.
- Mac: textures seen from far away have the detail the game asks for, and the texture LOD bias setting works. Metal ignored both.
- Android: when memory is short and Android ends a part of the build, that part is started again, up to twice, instead of the whole build stopping.
- Android: a copy or a build that was cut off is told of when you next open the app.
- Android: a phone that goes off just after copying or building no longer leaves half a game that counts as ready. A game that isn't whole is built again, and the old copy goes only once the new one is safely stored.
- Android: in split screen or an upright window the touch buttons are as wide as a thumb, at the size you chose. They had shrunk to half of that.
- Android: a second tap on Play while the game opens no longer closes it.
- Android: plain messages, with what to do, when the game has to be built first, when an SD card or USB drive is taken out during a copy, and when the phone doesn't give the app its storage. In that case the app asked for the game again; it now says that your game is still there.
- Android: a saves file that was cut off while it was copied is always refused, and your saves stay as they are. One cut exactly between two files was taken for whole, and only the saves before the cut came back.
- Android: the screen is asked for the rate of the game's pictures. A 90 Hz screen can then show each for the same time.
- Android: graphics work that can wait stays off the phone's fastest cores, which are left to the game.
- The download has the full licence texts of the Vulkan headers.
- The screen may turn off, as in other programs, once the game has been paused and untouched for a minute: its menu is open or it waits behind another window. The game kept it lit, on a phone until the battery was empty. The game and its sound wait where they were.
- Mac: for a `.wbfs`, `.iso`, `.gcz` or `.ciso` image the launcher says what works: convert it to `.rvz` in Dolphin, or extract the disc there. It downloaded Dolphin for its disc tool, which the Mac version doesn't have, and then blamed the internet connection.

## [0.27.1] - 2026-12-25

- Saves: a save that a virus scanner, a cloud program or a backup has open is waited for (two seconds at most). If it is still held then, the game says on screen which file it is, and nothing writes over it, moves it or deletes it before the game has read it: your save stays as it is, and is there again at the next start. Before, a game could take it for damaged and make a new one over it.
- Miis: the Mii collection the games share is no longer set aside as damaged, with starter Miis put in its place, because another program had it open as the game started.
- Phones, tablets and iPads: leaving the game for another app or the home screen stops it properly again. The picture, the sound and the game's time stand still, after a save under way is finished (three seconds at most), your settings are written at once, and the game goes on where it was when you come back. The system's message that the app is leaving didn't reach the game before.
- Android: closing the app from the list of recent apps gives the game up to five seconds to finish what it is writing, also a save it was in the middle of.
- The launcher (now version 42), on Linux: started from another launcher that is an AppImage, the build and the game no longer get that program's own libraries; the bundled compiler ignores a developer's include and library settings; when the system's security rules (SELinux, AppArmor) refuse to start the compiler, the message says so; on Bazzite and Fedora Atomic it suggests rpm-ostree for Vulkan, and a disc kept in the download folder is found again after the folder is moved.
- Plainer words for discs of another region or revision: they aren't officially supported, and the message says what is known of them.
- RecompLauncher shows a plain disc image (.iso) that matches Redump's record of the Europe/Australia disc, revision 1, as verified.

## [0.27.0] - 2026-12-25

- Closing the window, the menu's Quit and Ctrl+C can no longer end in a crash report when a game's own shut-down cancels its main thread first (from Wii Party).
- Android: importing saves is all or nothing. If the phone runs full or a file can't be replaced half-way, the saves you had are put back, and a folder where a save belongs is left alone; Undo also takes away the files the import had added.
- Saves: a disk that fills up while a save is being finished is told to the game as a full console.
- Sound: a buffer the game starts or changes is met on time even while the processor rests.
- Starting the game again (a reset, a change of settings) also works from a long path on a network folder, and where the console window's output can't be handed on.
- A copied disc image without its file ending is recognised by its contents.
- Saves and settings:
  - Closing the window with the settings menu open keeps what was changed there; so does a phone or tablet app sent to the background.
  - Of each save the newest five earlier copies are kept, as before, and now also the newest of each of the seven days before them.
  - A crash waits for a save that is being written, two seconds at most.
  - Signing out of Windows or shutting it down closes the game in order, its saves written first; the system told the game nothing before.
  - The volume and the rumble switch of the Wii Remote (HOME Menu) are remembered.
- Picture:
  - *Frames per second* can be a number of your own (61 to 1000), beside the display's rate and unlimited.
  - Changing the field of view at a cut no longer gives a stretched picture between two frames, and a texture that turns in place turns between them too.
  - A graphics card short of memory while a frame is sent gives back what it keeps in reserve and tries again before the game ends; a window the system lends no pictures to for a moment is asked again for ten seconds; a slow software renderer isn't taken for a graphics card that hangs.
  - Vsync ticked in full screen chooses the display's mode again; a second graphics card keeps its own prepared pipelines.
  - An older copy of the screen that a newer one covers whole is no longer shown.
  - Texture packs made for Dolphin load by the names they have (`tex1_...png`), without renaming. Their files for smaller mip levels aren't read: those are made from the first.
- Menu: its size (75 to 200 %), *Try it* beside the rumble's strength, *Save a screenshot*, and a question before the controls go back to their defaults.
- The game pauses with its settings open when the screens have gone dark (*Pause when the computer has slept*).
- Threads: a game thread that an interrupt cancels, suspends or puts to sleep stops only when the interrupt's handler has ended, as on the console. No fault from this was seen in the game.
- The recompiler: registers the game never changes are constants, waits with a time-out sleep instead of keeping a processor core busy, and switches on a 16-bit number are read. The lifted code changes, so the next build takes the long way once. 2,500 made-up programs gave the right results in all of 80,000 runs.
- Disc images: names in Windows-1252 are read, and a GameCube image cut short is told apart from a damaged one.
- Android:
  - The app takes a `.rvz` or `.wia` image and unpacks it itself, and says how to convert others.
  - Building compiles several files at once where the memory allows, goes on with the screen off and can be stopped; what is compiled is kept, also for the app's next update. Too little free space is said before a copy or a build starts.
  - Back opens the settings instead of closing the game with unsaved progress.
  - The touch controls' size and opacity can be set; they step aside while a controller is used, and a finger on the picture no longer blocks the buttons.
  - Importing saves keeps the ones replaced (*Undo the last import*); an import that fails leaves every save as it was.
  - The app says why the game stopped by itself, and tells you when a copy or a build ends while you are elsewhere.
  - *Remove the game from this device* frees its gigabytes and keeps the saves. On Android 15 the start screen is no longer under the system's bars.
- Downloads: a release stops if its tag isn't the project's version; the Windows download is checked on Windows first; the read-mes cover Smart App Control, FAT drives, controllers and the Steam Deck. That use needs the author's permission is said in full.
- Building with Visual Studio compiles as many files at once as the memory holds, six at most.
- Better together: this version takes over what the author's other recompilations had and this one lacked. For the picture:
  - Too little memory on the graphics card no longer ends the game: a resolution, multisampling, FSR 3, texture or picture it can't hold is left out or made smaller, and said on screen; the settings stay as they are.
  - A picture larger than the window is averaged down over all its pixels, so 4x to 8x on a 1080p screen has smooth, still edges; FSR 1's sharpening no longer reads outside the picture (a dark line at its border on some cards).
  - A graphics card whose driver won't start is left out and the next one tried; two of the same name can be told apart in the menu, which says why the one chosen isn't in use; the processor draws only where nothing else can.
  - Another program's overlay or recorder that stops the game showing a picture: the start after one without a picture leaves them out (`QILIN_VULKAN_LAYERS=on` or `off` decides it yourself). The log names them and the graphics driver.
  - A graphics card that stops answering ends the game with what can be done about it after thirty seconds, not a window that hangs for ever; a window whose surface is lost is tried again for half a minute; a window that gets no picture for three seconds is noted in the log.
  - With vsync off and *variable refresh* on, frames are shown at once, as such displays want; a frame no longer waits for the display before its first drawing.
  - The first window fits the screen (on a small laptop its edges lay outside), also when moved to another display from the menu.
  - Android: a turned screen's picture is made the right way round where it was squeezed.
  - FSR 3 doesn't stop the first 3D scene while its shaders are made, says what the device lacks, and stays off on a device whose limits are too small.
  - Pictures between the game's frames: a scene that stands still isn't drawn again for nothing.
  - The saved pipelines are checked before the driver gets them: a file damaged by a power cut could crash some drivers at every start.
- For the sound: the device's callback, a stop of the sound device and a sound queue that keeps running dry are handled as in the sister projects: the sound comes back by itself, a computer that can't keep up gets a little more queued instead of crackling on, and dropped or resumed sound fades instead of clicking.
- For saves and for closing the game:
  - Closing the window, Ctrl+C, signing out or shutting the computer down wait for a save under way to be on the disk, and the game quits in order.
  - A save is written also where the file was marked read-only (a copy from a backup), and one that can't be written is said on screen in every case.
  - The settings file isn't written when nothing changed; one you edited while the game ran is kept as `punchout.ini.edited`.
- For controllers and the menu:
  - Back and Start together open the settings without pressing either in the game, and the Start that closes them isn't pressed in the game. A Back or Start pressed alone reaches the game up to 0.15 s later than before.
  - The back paddles, the Share button and the touchpad's click can be bound (`Misc`, `P1` to `P4`, `Touchpad`).
  - *Pause when the computer has slept* (on; `pause_asleep`): the game pauses, its settings open, once a laptop is opened again.
  - The line about how to open the settings shows only at the very first start.
  - *Copy details for a report* on the Game page puts the version, system, graphics card and changed settings on the clipboard, with no names of yours.
  - Linux: a controller this account may not read is named, with what to install.
- When something goes wrong: a crash, also from too little memory or from inside another program's library, leaves its report and shows a box that says where it is; short of memory or of threads, the game waits a moment and tries again before giving up; the log begins with the computer and the settings that aren't the defaults.
- Building from source: a refused download of a pinned file is tried again, three times with a growing pause; its SHA-256 still decides.
- Disc images: a damaged one is refused in words, not with a hang or with gigabytes of memory, and a damaged block of a GCZ is noticed also where it is stored as it is. RVZ images from Dolphin's early test versions (before 0.3) are refused by name; they were read as wrong bytes.
- The recompiler: jump tables with the base in the other register, or bounded by a mask, are found; a bound is believed only if its branch really leaves; and loops that wait are told more strictly from loops that work. This can change the lifted code, so the next build takes the long way once.
- **The big files can go to another drive** (a player's request): the launcher's More page, *Keep them in another folder...*, moves the unpacked disc and the compiled files kept for quick rebuilds (up to 2 GB) out of the data folder on C:, and puts them there from then on; *Back to the usual folder* undoes it. They are copied and read back before anything old goes, a move can be stopped, and a drive that isn't connected, is full or can't be written to is said. Saves and settings stay where they are, so the game finds them however it is started. In RecompLauncher it is an optional row; without a window, `--files-folder <folder>`. Nothing changes for anyone who doesn't use it.
- Building on Linux, after a report from Bazzite that said only that it doesn't work (its cause isn't known): the recompiler and the compiler no longer get the libraries of the program that started the launcher (a Flatpak's, an AppImage's, Steam's), are made runnable again where unpacking the download dropped that, and the compiler finds a place for its own files where the home folder can't be written to. A drive that lets no programs start (`noexec`) is said, with what to do.
- A build that fails says why: the first errors of the tool that failed are in the window, and in what RecompLauncher and `--setup` get, with the place of `build.log`.
- The launcher is version 40, up from 21 (40 also joins split disc images, `.001` and on), on the line Grabbed by the Ghoulies carried on (its launchers 36 and 37: a slow drive or a broken connection is waited for with a bar and Stop, and a crash of its own leaves a note): a More page (text size, high contrast, language, a copy of the saves, room on the disk, Repair this download, Go back to the version before), German, French, Spanish and Italian, time left and Stop for a build, a file chooser of its own where the system has none, `--setup <disc>`, clearer messages when a drive, a disc or an antivirus gets in the way. An unpacked toolchain keeps its files' dates in the download, so an update recompiles only what changed. The first build after this compiles everything once.
- Pictures between frames: a model stretched at an angle to its own axes keeps its size as it turns. Its matrix was blended number by number, which shrinks what turns between two of the game's frames (by 1% at 16 degrees, by half at 120); it is now split into a rotation and a stretch, as in Mario Kart: Double Dash, where players saw it on the karts' wheels. Not seen in this game here.
- The mouse cursor stays hidden while playing with the frame times or a message on the screen: it was shown again at every picture. When hidden for being still, it is shown while another window has the focus.
- The floating-point estimates (`fres`, `frsqrte`, `ps_res`, `ps_rsqrte`), `stfs` and `psq_st`'s conversions, `lfs` of a NaN, the 25-bit rounding and the single multiply-add's one rounding are now the author's own code, from AV-Flipper QilinRecomp, in place of code adapted from Dolphin (GPL-2.0-or-later); the `frsqrte` test values from Dolphin's unit tests are replaced by Andrew Church's, on which no copyright is claimed (`docs/prior-art.md`). Compared bit for bit with the old code, everything gives the same results but one case, where the old one was wrong: a single multiply-add with a double operand whose terms nearly cancel and leave a result exactly half way between two singles was sometimes rounded to the wrong neighbour. Releases before this one contain the old code.
- The graphics shaders, the recorder's lights, viewport, depth range and fog terms, and the table that makes logic operations by blending are now the author's own code, from Billy Hatcher QilinRecomp and AV-Flipper QilinRecomp, in place of versions that may have been adapted from Dolphin's (GPL-2.0-or-later; `docs/prior-art.md`). Releases before this one contain the old code. The render test checks them case by case.
- Pictures that may change with it: indirect textures in the 5-, 4- and 3-bit formats take the offset from the high bits of each byte and the bump alpha from the low ones, as the console's library documents them; a Z texture is the last texture stage's; a mirrored viewport (a negative width or height) lands exactly where the plain one does, no longer a sixth of a console pixel off; 16-bit depth copies put their two bytes where a texture of the kind reads them; the dither comes after the fog, as in the other projects; and on graphics cards without logic operations, those made by blending are right for black and white in all but two cases (or-reverse and nand).
- A copy of the frame buffer in RGB565 or RGB5A3 has exactly the colours of a texture with the same bits: the top bits repeated below, no longer the nearest fraction of 31 or 63 (one step of 255 in some values).
- A half-size copy with the vertical filter on keeps each line it reads inside the copied area, so its first and last rows are filtered as the rest. The box of four pixels could reach a line too far there.
- The sound mixer (`punchout/src/ax.cpp`) is new: written on 24 December 2026 from a specification grounded in the games' own sound microcode, by an author who hadn't seen the old file, which followed Dolphin's (`docs/prior-art.md`). On made-up sounds and lists it gives the microcode's output bit for bit. What can sound different:
  - a sound whose volume ramps on a bus is mixed there also when only the ramp is asked for, where it was left out;
  - the Wii Remotes' speakers: their sound is always converted with the first of the DSP's three filters, not with the one the voice chose;
  - a voice's time delay between left and right (up to 1 ms) is played, where it was left out;
  - a voice louder than full volume is no longer clipped by itself, only in the final mix;
  - volume changes of the whole mix and of the effects step as the microcode's do (a unit or two of the output), and the compressor starts at its threshold, not just above it;
  - without a `dsp_coef.bin`, the built-in resampling filter is rounded a little differently.

  Only the microcodes of Punch-Out!! and of Wii Sports and Wii Play are known now; four older ones are dropped, and any other stops the game with its hash. New test `punchout_ax_test`. Releases before this one contain the old mixer.
- The DSP's mailboxes, the ROM's loader and the control register (`punchout/src/dsp.cpp`) are new too, written the same way from libogc's facts; nothing should sound different. New test `punchout_dsp_control_test`.
- F9's capture no longer holds the picture up: the frames were made into PNGs one at a time between captured frames (up to a few hundred ms each at 1080p) and the archive written and synced on the thread that presents. They are now encoded and written on a file thread of its own, and the banner saying where the capture went comes when it is done. The ways out (closing the window, the game powering off or restarting, a fatal error) wait for it.
- Pressing F3 or F11 (or Alt+Enter) in play, and closing the settings menu, no longer stall the picture while the settings file is synced to the disk: it is written on the same file thread, in the order asked, so the newest settings are the ones kept, and a failed write is still said on screen. The window's size and place, kept when the window closes, are written after any save still queued, not over it.
- Recording the game's frames: the recorder's per-primitive path from the other GameCube and Wii recompilations (vertex buffers that grow without a call, a decoder kept while no vertex register changes and its plan kept when only the arrays move, decoders without index checks where the arrays are big enough, a loop of its own for display lists). The frames captured so far (a Mii dialog and the profile menu, under 80 draws each) record about 1% faster, the picture unchanged.
- `--bench-record` also gives the recording thread's CPU time (median, lower quarter, fastest), which a busy machine moves less than the clock's times.
- Pipelines: the ones first met in the last 20 s before the game ended itself (its menu, a reset) are written to `pipelines.keys` as it ends; they were lost, and compiled again at the next start. The end's save and the periodic one now take turns, so the two can't write the file at once.
- Loading: the disc's files kept open are shared by the drive's three threads and stay open until the disc has been idle for 2 s. Each thread had its own and closed them whenever nothing more was waiting, so a sound stream's file was opened again for every block: a 40-second practice route opened 211 files, where it opened 458. Reads are taken in the console's drive order (by priority, the read under way first), not only in the order asked. Every read's wait, open and read times with `PUNCHOUT_DVD_TRACE=1`; the five-second report counts the files opened. `PUNCHOUT_DVD_KEEP_OPEN=0` and `PUNCHOUT_DVD_PRIORITY=0` give the old behaviour.
- Picture: a new texture's image is made by the thread that records the game's frames, as it hands the frame over, instead of by the drawing thread while it draws the frame (`PUNCHOUT_TEXTURES_AHEAD=0` for the old way). The EFB copies and the copies to the frame buffer now share the large blocks of graphics memory the textures use (`PUNCHOUT_POOL_COPIES=0` to turn it off). The fight's first frame makes 122 images: 72 of them are now made before the frame is drawn; the worst frame of a 45-second practice route was 23 ms (38 ms the old way).
- Start-up: the pipelines a frame can't do without are built while the game boots, not before it starts; the first frame waits only for what is left (`PUNCHOUT_UBER_AT_START=1` for the old way).
- Start-up: the pipelines a frame can't do without are built side by side (`PUNCHOUT_UBER_THREADS`), with the clears of colour or alpha alone and the copy shader's, which were made the first time a scene needed one, on the drawing thread; with an empty driver cache the first frame came after 1.4 s, now 0.8-1.1 s.
- Picture: the game's textures share large blocks of graphics memory instead of each having its own allocation: the first frame of a fight made 120 of them in 62 ms (a 67 ms frame), and no longer hitches.
- GX shaders: an indirect stage asking for the level of detail of its unwarped coordinate (GXSetTevIndirect's utc_lod) gets it; an indirect scale of 41 or more adds nothing, where scales of 49 and more shifted by their amount less 32; the GX shaders are valid SPIR-V again (local arrays had a stride, which Vulkan allows only in blocks).
- Diagnostics: the log says how long the first frame took after the start, and names any frame that took the drawing thread 50 ms or more with where the time went.
- Loading: the disc is read by three threads at once (`PUNCHOUT_DVD_WORKERS`, 1 for one), its answers still given in the order the game asked: in a scene's load most of a read's wait was spent behind the reads asked before it. The disc's files stay open while reads follow one another, instead of being opened again for each. The five-second report's disc line splits each read's wait into its parts.
- First start: the save folder and the starter Miis are made ready while the window opens, not inside the game's first save call, which held the game for over a tenth of a second before the health and safety screen.
- Window: the game, its pictures and its sound go on while the window is moved or resized on Windows; before, they stood still until the mouse was let go.
- Log: lines are written by threads of their own, so a slow console window, or one where text is being selected (which holds every write), no longer holds the drawing and the game; a fatal error or a crash still writes everything said before it.
- Picture: range fog (the fog thicker towards the screen's sides) takes the game's factor table as the console does (entry by entry outwards from the centre column, 256 for 1, the eye's depth multiplied by it): it was read the wrong way round, a quarter of its size, through a guessed formula. Indirect texture matrices whose 6-bit scale field is 32 or more keep its top bit (it was dropped, so their offsets came out 2^32 times too small).

- Saving: the first write over a save kept where it is (the Mii database) keeps the copy of the one before and writes on the save thread, and the Mii database's sharing with the other games after a write is done there too; the game's threads no longer stand still while the disk takes them.
- First start: the pipelines remembered from earlier runs are compiled by two workers, the rest of them left for what is on screen, so the first seconds of a first start (or after a driver update) no longer hitch while they compile.
- Diagnostics: the five-second report says how the disc's reads and the saves' disk work went; frame dumps (`PUNCHOUT_DUMP`) are written by a thread of their own, so they no longer stall the game being measured.
- Loading: the disc is read by a thread of its own. A read the game started went on inside the call, holding all of the game's threads, the retraces and the sound until it was done, so a slow read (a file the computer hadn't cached, a busy or USB disk) froze the screen and the sound skipped ahead after it; the sound engine's own reads, which wait, now hold only its thread. Reads of 100 ms or more are named in the log. `PUNCHOUT_DVD_THREAD=0` reads as before; `PUNCHOUT_STALL_LOG=1` logs where the game was during a hitch.
- Saving: a save's close (flushing it to the disk, keeping the copy of the one before, swapping it in) is done by a thread of its own, so the game, its "saving" screen and the sound go on while the disk takes it; before, everything stood still for each flush. `PUNCHOUT_SAVE_THREAD=0` closes as before.
- Picture: each display list is copied as the game sends the call to it, and the GPU thread draws the copy. The GPU thread can be a frame behind, and a list the game had freed by then (its memory cleared or used again at a scene change) was read as it was being cleared: the game stopped with "unknown command", or drew the wrong thing. `PUNCHOUT_GPU_COPY_LISTS=0` reads them from memory as before.
- GX shaders: indirect textures in the 5-, 4- and 3-bit formats take their offsets from the low bits and the bump alpha from the bits above (they were the other way round, and the bump alpha was unmasked); a Z16 depth copy holds the depth's top byte as alpha and the middle one as intensity, as the console's; draws with the Z test before texturing and an alpha test that can fail write depth for the pixels the test drops, as the console does. `-DQILIN_SHADER_COMPILER=ON` builds glslang from source for `tools/build_shaders.py`.
- Android: Import saves restores a zip that Export saves wrote (another phone's, or after a reinstall); a zip that isn't one, or names paths outside the saves, changes nothing. A copy or build keeps going with the app's screen closed and opened again, which shows its progress and keeps Play and a second copy off until it ends. The free-space check counts the storage Android can free from cached data, and asks for it.
- Controls: the game's "Wii Remote and Nunchuk" controls (`[controls] nunchuk`, or the Controls page): a Nunchuk is put in the remote (the game shows it as the current controls), its stick follows the cross pad, and one and two throw the Nunchuk and the remote as motion punches. Switching it in the menu puts the Nunchuk in or takes it out while the game runs.
- Controls (off by default): a Wii Balance Board (`[controls] balance_board`) connects on the fourth channel with its calibration, and the game's whole set-up passes: "step off the board", the zero, "step on", "ready for use". The player steps on with the first push of the cross pad (D-pad, left stick or arrow keys) and dodges by shifting their weight with left and right and ducks with down (a squat: a dip, then a push into the board), as the game's Balance Board tutorial teaches; its dodges are recognised. Before, the board's calibration was restarted 200 times a second (its memory reads were answered at once, so KPAD never saw one busy) and the game called it not connected; the player was left on the board for the zero; and the HOME Button Menu closing announced the board again, restarting the set-up.
- Runtime: HID0, HID2 and the processor's other registers are shared by every guest thread, as on the console's one processor (a write on one thread was lost to the others, and new threads started from the boot values); the SDK's HID2 functions and lifted code read and write the same HID2; Broadway's HID4 and the write-gather pipe's WPAR no longer make a function a stub.
- Miis: a shared Mii database that couldn't be locked or backed up at start no longer gets this game's hidden Miis written over it at its first save, and a restore of the Miis asked for then is kept for the next start.

- Widescreen: a fight's top HUD line goes to the screen's edges at its sides, the timer staying in the middle; 3D models and heads in HUD panels keep their proportions; models drawn for textures (portraits) are no longer squeezed; a full-screen snapshot no longer leaves the HUD stretched; cameras none of whose draws were widened keep their pictures between frames.
- HUD placement: the vertical inset also moves the top and bottom middle (timer, round); "middle" insets are a share of the console's box; the HUD stays clear of a phone's notch and rounded corners (the window's safe area).
- Pictures between frames: close-ups with their own near and far planes move with the camera; cameras squashed in Y or Z aren't blended as rigid; still objects keep their lighting; FSR 3 frame generation no longer jumps back to the newest frame below a quarter of the way at 144 and 165 Hz.
- EFB clears of an RGBA6 frame buffer are stored at the console's 6-bit precision.
- Sound comes one audio buffer sooner: each one goes to the host as it starts to play, not after. Voices that use the DSP's polyphase resampler are filtered by built-in tables without a `dsp_coef.bin` (they were resampled linearly). Voices whose volume ramps no longer leak into the other channel or the surround. A reset of the game starts the mixer's volumes, compressor and buses from rest.
- These no longer stop the game: AI stream-trigger interrupts (now emulated), a DSP command list without an end, stray writes to the DSP's outgoing mailbox and unused control bits, a TMEM preload, a display list nested in another, a display list, indexed load, texture, palette or vertex array element outside memory (left out or read as zeros, said once), a frame buffer past the end of memory (shown black), an interrupt with no handler installed, more than 64 bytes of Wii Remote speaker data. A voice list that loops on itself stops with a message instead of hanging.
- The Wii Remote's battery follows the controller's (WPADGetInfo: the HOME Button Menu's bars), where the controller tells it.
- Saves: closing the window or Quit waits (up to 3 s) for a save the game is writing; a full disk is a full flash to the game ("not enough space", not a damaged save); paths longer than the console's 64 bytes, path strings that don't end in memory, and buffers outside memory are refused as invalid, as on the console.
- Discs: reads may run into the 31 bytes past a file's end that the SDK allows (a file whose size was a multiple of 32 stopped the game); reads into an uncached or physical buffer address go to that memory; a read or a path outside memory stops with a message naming it.
- OSPanic's message is filled in from its arguments; console output, locked-cache DMA and DCZeroRange are bounded to guest memory.
- GX: logic ops on GPUs without them: and-reverse, nor, equivalent and or-inverted are drawn exactly; draws in the Z24 pixel format test and write depth; the frame buffer is read at its 16-pixel line stride.
- Recompiler: the lifter lifts the overflow-enable forms, string loads and stores, the FPSCR instructions (mffs, mtfsf, mtfsfi, mtfsb0/1, mcrfs), every floating-point and paired-single record form (with the FPSCR's exception bits and CR1), the time base, and the supervisor registers (MSR, HID0, HID2, L2CR, DEC, the performance monitor, PVR, the locked cache's DMA), plus dcbz_l and dcbi: builds of the game other than R7PP01 that use them no longer stop on a stub. NaN compares set VXSNAN/VXVC; poll loops that carry a CR field or the sticky SO between passes, or wait on the time base, are no longer taken for polls; a switch whose bound check's CR field is overwritten before the branch is no longer proven.
- Runtime: guest threads start with a booted Wii's MSR, HID0, HID2 and FPSCR[NI]; lifted code reads the same clock as OSGetTime.
- Development: `PUNCHOUT_LATENCY` probes the time from a press to its picture (sampled, read by the game, handed, drawn, presented; medians and 95th percentiles every 20 presses), and `PUNCHOUT_INPUT_REREAD=0` turns off the input's second read after each present, to measure what it saves. The texture-pack test has five minutes under a loaded `ctest -j4`.
- Controls: the input is read again straight after each picture is shown, so a press made while the display was being waited for (up to a refresh with vsync) reaches the game a frame sooner. Start, Back and Guide still wait for the next full read, where the menu's Back + Start shortcut comes first.
- Controls: the pad's punches can be set in one go on the Controls page (B and A, the shoulders and triggers, or X and B); the left stick can be switched off as the cross pad (`stick_as_cross`); the right stick's pointer speed is adjustable (`pointer_speed`, 25-400%).
- The window keeps its size, place and maximized state for the next start (`window_width`, `window_height`, `window_x`, `window_y`, `window_maximized`; a place no display shows any more is centred), and can't be made smaller than 320x240.
- Pausing: optionally while another window has the focus (`pause_unfocused`); the Pause key pauses and resumes without the menu; a controller that was playing being disconnected opens the settings menu over the paused game (`pause_on_disconnect`, on by default).
- F12 saves a screenshot of the picture shown to `screenshots/` in the data folder; F2 switches the Original comparison. Either key bound to a control stays the control's.
- The system's mouse cursor hides over the game after two seconds without moving (`hide_cursor`: idle, always or never).
- Settings menu: Low-end and Desktop presets on the Display page, a button there that puts the picture settings back to their defaults, and on the Game page a copy of the save to a folder of its own (`save-exports/`) and a button that opens the data folder.
- Texture packs: a file named with `$` in the palette hash's place is drawn under any palette; a pack's own mip levels (`<name>_mip1.png` ...) are drawn in place of made ones, the levels after them made from them; `texture_dump_mips` dumps every level the game has; `texture_preload` reads every replacement at the start (up to 1 GB) so none is drawn a frame late.
- Launcher: the files it writes are flushed to the disk before they replace the old ones (a power cut just after left an empty file); shader-preparation scratch folders, write temporaries and Dolphin download stages left by a launcher that was closed or killed are removed once nothing has written to them for an hour (six for Dolphin's).
- Controls: the left stick as the cross pad is read by how far it is pushed, not each axis on its own, in eight even directions: at a high stick threshold diagonals press both directions (above 70% they pressed nothing); at a low threshold a stick let go no longer stays pressed where its drift leaves it. The right stick moves the pointer with a round dead zone, in the direction it is pushed (it snapped towards the axes, and small diagonal pushes did nothing).
- The mouse moving while the controls wait to be let go (after the menu closes, or the window comes back) moves the pointer; it stayed where it was until the mouse moved again.
- Frame pacing: without a display to lock to (VRR, no vsync, a refresh that isn't a multiple of 60 Hz), the game runs at the console's 59.94 Hz, not 60; the vblank steering's correction is undone when the lock changes (it kept the game up to 0.2% off for the rest of the run); 240 Hz and faster displays no longer hit undefined arithmetic in the steering. Pictures between frames no longer spin a CPU core while the first picture isn't drawn yet.
- Settings menu: a controller chosen for one player that the other player's hidden choice also named no longer writes a `punchout.ini` that the next start sets aside as damaged.
- Moving the game to another monitor while full screen lands on that monitor on Linux and macOS (it could come back full screen on the old one).
- Sound: a sound device that fails or goes quiet is reopened at once (the system's default first) rather than after a second of silence.
- GX: a pixel-engine interrupt enabled while its token or draw-done is already waiting is raised; BP's write mask of 0 leaves the register as it is; command-processor registers written at their aliases (0x78-0x7F, 0x51-0x5F) reach the vertex format they name, and array strides are 8 bits; a vertex with colour 1 but no colour 0 has a white colour 0.
- Textures: a texture drawn smaller than it is, without mipmaps, uses the game's minifying filter (Vulkan always magnified it); the texture cache's memory limit is kept with few, very large pack replacements too; EFB copies kept for later are bounded (512).
- FSR 3: turned off for a while, its motion and output images are given back too; frame generation sees skipped frames as a gap and starts its history again.
- The DSP's mail interrupt is raised for the right mail when several wait; an AX command list without an end stops at its own length; old AX versions' timed parameter updates land on the right fields.
- Threads: a message queue made again while a sender waits is written at its new size; a condition or thread queue made again where an old one was doesn't wake the old one's sleepers.
- Discs: a GCZ image whose last block is padded decompresses to the end; a WBFS file's disc is found in its first used slot; `qilin extract` gives its message when the system won't start more threads, instead of ending.
- Launcher: an RVZ, WIA, GCZ or CHD extraction checks for twice the image's size free; on macOS, Play keeps each game's own save folder; an update refreshes `recomplauncher.json`; a typed path starting with `~` is the home folder; the progress bar starts at 0 for each build; a game's shortcut returns to the list after another game is played; a program that exits with 130 or 134 on Linux or macOS isn't described as killed by a signal. The Android APK's version code reads a part with a leading zero.
- The data folder's move at start-up fails softly when its folder can't be listed.
- Recompiler: the single-precision analysis keeps the float halves a conditional-form call (`bcl`) doesn't touch; an `rlwimi` accumulating round a loop keeps the loop from being taken for a poll; two SDK functions with the same shape are no longer both given the one place found for it.

## [0.26.5] - 2026-12-21

- Expand Wii disc compatibility and launcher inputs.
- Improve the memory use of sanitizer builds.
- Redact local profile paths in crash reports and GPU captures.

## [0.26.4] - 2026-12-18

- Include the required disc boot file in the launcher regression test fixture.

## [0.26.3] - 2026-12-18

- Fix a GCC build error in the recompiler plan reader.

## [0.26.2] - 2026-12-18

- Fix Windows downloads built with LLVM-MinGW and Linux ARM64 GCC builds. The save replacement behavior and Unicode filenames remain supported.

## [0.26.1] - 2026-12-18

- Startup audio initialization can read the Wii sample counter at the expected interval, avoiding repeated retries caused by Windows sleep granularity.
- Tests: `qilin_padtest` runs on SDL's offscreen video driver by default, so a plain `ctest` on a desktop shows no window and takes no focus (skipped, exit 77, where Vulkan has no `VK_EXT_headless_surface`, as with most Windows drivers); a real window only with `QILIN_WINDOW_TESTS=1` or `QILIN_REQUIRE_GRAPHICS`, which CI's Test steps set.
- Launcher: choosing or dropping the disc's `sys` folder or its `sys/main.dol` is taken for the disc's folder (`input_inside` in `kit/game.txt`); it was refused with "That's a file, not a folder".
- Miis: a game's save of the Miis no longer drops Miis another game (or an import) added to the shared database while this one ran; two Mii databases dropped in at once no longer have the second silently replace the first (the newer is imported, the older kept as `.not-imported` and said).
- Saves: renaming a file onto one that exists replaces it, as on a Wii (it failed, and the game's save could be left half done), the replaced save kept in Previous saves; a save held open by a sync or backup program no longer stops the game's safe write on Windows; names longer than a Wii's 12 characters are refused as on a Wii.
- Choosing a save in Previous saves while the game saves no longer risks restoring a copy the save has just pruned.
- Disc files with accented names (for example `café.dat`) are found on every system, as Dolphin extracts them.
- Texture dumps dropped because the writer was busy are dumped later, when the texture is met again (they were never written).
- The texture upload buffer, grown by a frame with many large replacement textures, is given back after ten seconds of smaller frames; FSR 3 turned off gives its GPU memory back after five seconds (both kept it for the rest of the run).
- `punchout.ini` saved by Notepad as UTF-16, or with old Mac line ends, is read (it was taken as unreadable and the defaults used).
- Android: the disc copy and the build go on with the app in the background (a notification shows them); the copy checks free space first and shows "N of M MB"; a failed disc check says why (not just "failed (2)"); Export saves writes the saves, Miis and settings to a zip; the game's reset and a save restore open the game again by themselves.
- Android setup for Windows: the bundle is refused when its desktop tools aren't this release's (the check always passed). CI compiles the player kit's Python scripts.

- **Restoring the Miis (`RFL_DB.dat`) from Previous saves takes**: at the next start the shared Miis were put back over the restored ones (and the restored copy filed in the history again). Now the restored Miis become the shared ones, for the other games too; the ones before are kept in the history.
- A save restore that can't be carried out (the save locked by a sync or antivirus program, a read-only folder) no longer stops the game at every start: it is said on screen and the game starts with the current save, so the menu that cancels or repeats the restore can be reached.
- Ticking Widescreen in the settings menu no longer widens the fights and squeezes the HUD at once: the picture keeps the shape the game started with until the next start, when the game reads the setting.
- Previous saves can be restored when the settings can't be saved this run (an unreadable `punchout.ini`, a read-only folder): before, the restore was refused with "Settings could not be saved".
- An old `settings.ini` that can't be read no longer stops the game: it plays with the defaults and says so, as for `punchout.ini`.
- A folder in the save folder's `tmp` that stops answering part way no longer stops the game at start-up.
- `qilin extract --out <folder>/` (with a trailing slash, as tab completion and folder pickers give it) works: it copied the whole disc, then failed with "Access is denied" and kept nothing. A folder that can't be created says why (it said "The operation completed successfully"), and running out of memory while extracting is an error message rather than a silent end.
- `qilin identify` answers in JSON, and every command exits 2 with a message, when Windows can't pass a file name on (an unpaired surrogate); a bad number in a plan file names its file and line; `--game` takes only a disc ID's letters and digits.
- Source builds: `./punchout.sh` and the Play/Update `.bat` take the folder Dolphin's Extract Entire Disc was given (its `DATA` inside), the disc's `sys` folder or `main.dol`, and name a disc image as one; the `.bat` works with folders whose names have [brackets] (such as `Punch-Out!! [R7PP01]`), asks for a remembered disc that moved instead of stopping, and needs Visual Studio 17.10 or newer with its C++ tools (a newer Visual Studio, 2026, is used with its own generator).
- `tools/check/arm64_build.sh` takes a `main.dol` whose path has spaces or is relative; the picture check's report is written on Windows (its "≤" stopped it at the end).
- The Android app no longer closes when a disc copy or build fails after you left its window.
- The game's console output that never ends its line is logged in pieces, and each game thread's Windows timer is let go when the thread ends.
- One player with a chosen controller that is unplugged: every controller plays again, as with Automatic, instead of none at all until that controller came back.
- Settings menu, Controls: only the controller choices the Second player setting uses are shown (player two's did nothing with no second player, yet greyed its controller out of player one's list); two controllers of the same kind are numbered, "(1)" and "(2)"; the sound device list is read again each time it opens, so a headset plugged in later is there; a key kept for the program (F1, F3, F9) pressed while setting a control says so instead of waiting on silently.
- Quit the game asks first ("Keep playing" or "Quit"): it is one press beside Close, where the menu opens. Close says that a controller's Start closes the menu too.
- The Texture LOD bias slider moves with a controller or the keyboard (its steps rounded back to the same value, so only the mouse moved it).
- A start-up notice wraps at the screen's width (its end, which says what to do, ran off the screen), and the way to open the settings stays under it.
- With Original ticked, the menu says the internal resolution stays as it is until the next start; an F9 report says Original was ticked; the texture dump's file names mention the palette hash of C4, C8 and C14X2 textures; Auto picture shape is called the window's shape, which it follows.
- FSR 3 frame generation: an old fight picture no longer flashes between frames after frame generation is switched off, in menus and title cards, or when an upscale fails.
- Texture packs: a replacement counts against the texture cache's memory limit at its own size, not the original's, and replacements are kept to 8192 pixels a side (larger ones are halved), so a 16384-pixel PNG no longer takes gigabytes and ends the game when memory runs out.
- `PUNCHOUT_SCALE` that isn't 1 to 8 is said in the log and left out (0 means the settings' own, auto included), and the log says when it overrides the settings; scripted presses (`PUNCHOUT_INPUT`) take LB, RB, LT, RT, L3, R3 and Click and name a mistake.
- Remembered controller records cut short by a closed program are tidied away once an hour old; the log says why FSR 3 couldn't start in words ("vkCreateSampler failed", not "this device has vkCreateSampler"); the advice for a disc image given as the game's folder says the launcher reads `.rvz` and `.wia` itself.
- After the settings menu closes or the window comes back, a right stick resting slightly off centre no longer keeps every input of both players blocked; the menu says which display settings its Look at the picture can show (the rest show when the game resumes).
- Previous saves: a newly created save's empty first state is no longer kept as one of the five copies (it pushed a real save out, and restoring it wiped the save), the flash's scratch folder `/tmp` gets no copies ("Wii data" entries that restored scratch files), and the list no longer comes back short when the game saves while it is read.
- The flash's `/tmp` is emptied at each start, as on the console, so a file left there by a game closed part way through saving can't make the next save there fail; one failed read of a save no longer fails every later read of it until it is closed.
- A disc file cut short (an interrupted copy or extraction) stops the game at once with its size and the size the disc expects, instead of freezing for six seconds and blaming the drive; a missing `sys/fst.bin` is named. A `dsp_coef.bin` that isn't the DSP's 4096-byte table is refused with a message rather than played as noise. A huge file dropped as `RFL_DB.dat` is refused rather than read whole, and one with extra bytes after the database is imported without them. A file in the texture pack folder whose name Windows can store but UTF-8 can't no longer closes the game at start.
- The README and runtime docs say which settings apply from the next start, list every Display option, give the Linux and macOS data folders, and name the menu's buttons as they are.
- With the settings menu open or the game in the background, the game's timer thread no longer wakes hundreds of times a second (a little less CPU and battery while paused). FSR 3 that failed to start once can start on a later try.
- A controller rumbling when the game leaves to its menu or resets is stopped first (it could keep buzzing after the game closed); save-file names Windows reads as devices (CON, AUX, COM1) or with a trailing dot are refused as the console's other bad names are.
- Android: the folder you choose is checked before anything is copied (a wrong folder was copied whole, perhaps gigabytes, before being refused), and from Dolphin's whole-disc folder only its DATA partition is copied; the screen stays on while the game is copied or built; errors read as sentences, with a title saying what failed; Export log gives the newer of the game's and the build's logs; changing the font size or language mid-copy no longer re-enables Play. The Android README names the Try again button and says plainly that the app's saves can't be backed up from outside it.
- The README gives the Mac download's real minimum, macOS 14.5; the runtime notes say every connected controller works; the recovery notes name the "Reset automatic player order" button as the menu does.

## [0.26.0] - 2026-12-17

- Tests no longer fail only because other builds are loading the computer: the guest clock's four-reader test waits with atomic wait/notify instead of spinning with yields (10 to 80 s under load, past its 30 s limit; now about 1 s); the thread model's safe-point checks loop until the alarm's thread has run (up to 30 s) instead of a fixed 100 ms; the periodic-backlog check bounds the next firing by times read before and after it instead of one read late; the thread tests' limit is 300 s (0.3 s idle, 107 s measured with every core busy); the GPU test waits up to 30 s for the renderer thread instead of 200 tries of 10 ms (limit 120 s).
- Groundwork for other regions' discs, the USA's (R7PE01) first: every address the runtime used in the game (about 220: the start-up, the OS, threads, DVD, VI, SC, WPAD and NAND functions it replaces, the arena and thread variables, the matrix-tag sites) is now a named place in a description of the build (`recomp/src/builds.cpp`), not a number in the code. `qilin lift` finds them by their shape in another build's `main.dol`, as the Wii Sports and Wii Play port does, and writes what it found into the lift; a build it doesn't know is lifted as unchecked, or stops naming each place it couldn't find. `qilin sdk <main.dol>` lists them. The European disc's lift is unchanged, byte for byte.
- The console's region is the disc's: its language (the European disc's five, or the USA disc's English, French and Spanish), its area, NTSC or PAL with EuRGB60, from the disc ID instead of always Europe. The game still runs at 60 Hz.
- Every region's disc keeps its save in the one folder (`nand/title/00010000/52375050`), so a save made with the European disc is there with another region's, and the other way round.
- `qilin identify` calls another build of the game (the USA's R7PE01 first) unchecked, from `recomp/src/builds.cpp` (the supported builds' hashes are kept there only: `known_builds()` comes from it): it names its `main.dol`'s SHA-256 and SHA-1, whether every place the runtime uses was found by its shape, and the library plan it needs (`data/<ID>_<revision>/plan.tsv`); it takes it (`"checked": false`, `"plan"`) once that plan exists, and until then says the disc is recognised but not yet buildable. Its revision is the one `qilin lift` takes. `qilin lift --plans <dir>` picks the build's own plan (the downloads' `kit/plans`, Android's too), so the launcher no longer lifts every disc with the European plan. The game, lifted from another region's disc, plays that disc and names the European one as another region's. The README's "Your disc" has the standing of each release, shared saves, the language per region and 60 Hz.
- **Starter Miis**: the Mii screens said "There are no Mii characters available" and offered only Punch-Out!!'s own defaults, as the game's Mii library (RFL) finds Miis only in the console's database, which a game never makes. The game now starts with a Mii database holding the starter Miis, as the Wii Sports, Wii Fit and Wii Party ports do (`punchout/src/mii_db.cpp`, Wii Sports and Wii Play QilinRecomp's): it lives in `qilin/miis`, the folder the Wii Sports games share, so Miis made or imported there appear here too, and is copied into the game's flash at each start; with `PUNCHOUT_SAVE_DIR` or the launcher's `QILIN_SAVE_DIR` it is `miis` inside the data folder. An `RFL_DB.dat` from a Wii or Dolphin dropped into the data folder is imported (the one before kept in the save history), and what the game writes to it (Miis met on other remotes) goes back to the shared one. `punchout_mii_test` (the Wii Sports port's) and `punchout_nand_test` cover it.
- **The first-save notice can be passed with the keyboard or a controller**: "Save Data will be created" (and the no-Mii notice) takes only A with the pointer on OK, and the pointer started in the middle of the picture, so a player who hadn't moved the mouse pressed every key in vain. The pointer now starts on that OK until the mouse or the right stick moves it, so A (Space, C, the pad's X or Y, or a click) passes it.
- `--offscreen` runs take their scripted presses again (`PUNCHOUT_INPUT`): with no window there is no focus, and the guard that drops input while the window is in the background dropped every press, so the picture checks' scripted scenes never got past the save notice.
- Disc images work: `.wbfs`, `.iso`, `.rvz`, `.wia`, `.gcz` and `.ciso`, read on your computer (nothing is uploaded, and this project still decrypts nothing itself): `.rvz` and `.wia` by the download, the others by Dolphin's disc tool, which it downloads once, as Wii Sports QilinRecomp does; before, only a folder extracted with Dolphin worked.
- Disc images need nothing installed. `qilin extract` reads `.rvz` and `.wia` images itself, into the same folder Dolphin's Extract Entire Disc makes (checked byte for byte on Wii Sports: 121 files). For `.wbfs`, `.iso`, `.gcz` and `.ciso`, whose game data is encrypted (this project still decrypts nothing), the launcher downloads Dolphin's disc tool once, Dolphin 2609 from dolphin-emu.org checked against its SHA-256 and kept in `qilin/tools` for every QilinRecomp game, and runs it in the background. A Dolphin you show it or have installed is still used (offline, and on Linux, which has no Dolphin download to fetch); it is also found in a Dolphin folder unzipped into Downloads, the Desktop or Documents, and in winget's packages. The first screen no longer warns about Dolphin, and `qilin identify` says how each format is read. In RecompLauncher a new optional Dolphin row passes an installed Dolphin (`--dolphin=`), for an offline computer or Linux: before, a disc image there failed whenever Dolphin wasn't in one of a few fixed places, with advice to drag Dolphin onto a window RecompLauncher doesn't show.
- `qilin identify` reads a disc image's header (ISO, WBFS, CISO, WIA and RVZ) and names what it is: the right disc, another revision, another region or another game, with its disc ID, revision and format; a folder holding an image says to choose the image or extract it. The launcher's font no longer falls back to a clipped one when started from Git Bash (Windows' folder is asked of Windows).
- The launcher says plainly which discs work and what they need: an unsupported disc image or file is named with its game, disc ID, region, revision and format before anything is unpacked or built, a wrong file type says which types this download reads, and the identify answer for an unchanged file is kept, so a restart doesn't check the disc again.
- The README has a "Your disc" section near the top: the exact release, disc ID and revision, the file types and what each needs, how to dump your own disc, and how a dump is checked.
- Android: after each rotation, resize or return to the app the swapchain is no longer rebuilt three more times (each with a wait for the GPU, a visible hitch): with the identity pre-transform Android calls every frame suboptimal, which is what is wanted.
- On Windows the game runs at above-normal priority, so another program's busy threads (a build, a download) don't take the cores the game's threads and its drawing wait for. `PUNCHOUT_PRIORITY=normal` leaves it normal. From Mario Kart: Double Dash!! QilinRecomp.
- Give the game the folder Dolphin's Extract Entire Disc makes (with `DATA` inside), the `sys` folder or `main.dol` itself, not only the folder holding `sys` and `files`; another region's Punch-Out!! disc is named as such, not reported as a checksum mismatch or as not Punch-Out!!.
- A save that can't be written (a full disk, a read-only or locked folder) is said on screen, with the file and what to do, and so are settings that can't be saved; on Windows a fatal error is also shown in a message box when the game was started without a console (from Explorer, a shortcut or the Play .bat). From Wii Fit QilinRecomp.
- With vsync on Windows, pictures between frames (`frame_rate`) are no longer one refresh late when the display reports its next vblank early.
- Leftover temporary copies of the shader cache, left by a game closed while saving it (each as large as the cache: twenty of them, 570 MB, in one player's folder), are removed at start-up once an hour old.
- A reset on Linux works when the game was started by name from `PATH` or moved after it started.
- The launcher: a build that fails because the drive filled up says so, naming the drive and its free space (it said only "failed (exit code 1)", with "No space left on device" in build.log), and its text wraps only between words (a file type such as `.wbfs` was split as "(." and "wbfs").
- Windows: the data folder's `.lock` file is no longer left behind after the game closes. It is deleted when it is let go, by the game or by Windows however the game ends, as in Billy Hatcher; a player took the one left there for a sign the game hadn't closed properly.
- Choosing the folder Dolphin's Extract Entire Disc was given (the one holding `DATA`) works: the launcher uses the `DATA` folder in it, rather than asking for it.
- The README describes the starter Miis (8, kept in `qilin/miis` with the Wii Sports ports', or in `miis` in `PUNCHOUT_SAVE_DIR`/`QILIN_SAVE_DIR`), importing a console's `RFL_DB.dat`, how the game's notices take A, and `QILIN_SAVE_DIR`.
- Android: every release now has an APK (`-android.apk`) that builds the game on the phone from your own extracted disc, with no PC needed. It's signed with the same key every release, so updates install over it; the earlier on-device preview APK must be uninstalled first. CI builds the APK and runs its on-device toolchain (the recompiler on a tiny program, then zig's compiler and linker with the game's runtime) in an Android emulator before each release. The PC-assisted Android setup stays, as the older way.

## [0.25.9] - 2026-12-16

- Fix A and B (and X and Y) swapped on Nintendo controllers (GitHub issue #7): the pad's A, B, X and Y now follow the letters printed on the buttons, so on a Switch Pro controller or Joy-Con the button labelled A is `pad:A` and the one labelled B is `pad:B`, and a GameCube-style pad's B and X are where they are printed. Xbox and PlayStation controllers are unchanged (PlayStation by position: A bottom, B right, X left, Y top). Saved controls are not changed: if you edited `punchout.ini` to swap A and B back on a Nintendo pad, reset them (Controls page, back to the defaults).
- The settings menu now takes controller and keyboard input every time it is opened, not only the first time.
- Fix the launcher's volume slider doing nothing: it wrote a section `punchout.ini` does not have.
- Fix saves on Linux and macOS: a relative `XDG_DATA_HOME` no longer puts saves in a different place depending on where the game was started, and a save interrupted by a signal is retried instead of failing.
- Try a chosen sound device that refuses to open less and less often instead of every second, which could make the sound run dry, and say a controller that can't be opened once rather than every second (forgotten once it is unplugged).
- Fix the Linux and Raspberry Pi player README naming presets that no longer exist and showing a broken resolution value.
- Clearer messages: a disc header that can't be read, a failed reset on Linux or macOS and a failed settings save say why and what to do; an unknown `[controls]` name lists every `[controls]` setting; `punchout.ini` explains `rumble_strength`, and the docs no longer say a settings mistake stops the game and now cover 16 more `punchout.ini` keys.
- The build's version and platform are now the first line of every log and crash report.

## [0.25.8] - 2026-12-15

- Include the runtime and player-kit fixes integrated on main since the last release candidate.

## [0.25.3] - 2026-12-14

- Fix Windows launchers reporting a complete player kit as incomplete
- Fix a compiler error in the desktop launcher build
- Keep guest clock readings consistent across pauses
- Preserve Wii audio DMA timing across rate changes
- Keep Wii Remote speaker playback synchronized
- Guard deferred Wii Remote interrupts across disconnects
- Keep Nintendo save restores verifiable and retryable
- Handle long Windows launcher input and tool paths
- Fix Windows launcher reopening player kit files
- Publish display state only after a successful present
- Recover playback across audio device and queue changes
- Keep Nintendo save restores from replaying after a committed replacement
- Keep the active Android game intact until its replacement is ready
- Recover Android on-device builds and serialize game imports
- Preserve offscreen frame dump runs and validate capture output
- Record diagnostics only for successfully presented frames
- Preserve pending F9 reports on exit and track accepted presents
- Finish F9 reports with the readable frames collected
- Keep settings navigation in focus and consume picture preview presses
- Route Escape to active settings widgets and reset menu state between visits
- Track settings shortcuts in event order and honor binding deadlines
- Keep settings menus usable after resizing, reopening and controller changes
- Fix Vulkan settings menu initialization and format recovery
- Select a compute-capable Vulkan queue from complete device lists
- Use FSR only for supported viewport upscaling

## [0.25.2] - 2026-12-14

### Fixed

- Fixed Windows launchers reporting a complete player kit as incomplete when opening the icon object or another file with an extended-length path. [Issue #4](https://github.com/Qilin1066/PunchOutWii--QilinRecomp/issues/4)

## [0.25.1] - 2026-12-13

### Added

- **AMD FSR 3** (FidelityFX Super Resolution 3.1.6, from AMD's FidelityFX SDK v2.4.0, MIT; `third_party/fsr3`): temporal anti-aliasing and upscaling of the 3D scene, in MSAA's place, before the HUD and the EFB copies that read it (`[display] fsr3 = off | native | quality | balanced | performance`, and the settings menu's AMD FSR 3 list; off by default). Each mode is offered only where what FSR 3 is given is at least twice the console's 640x528: `internal_scale` 2 for native, 3 for quality, 4 for balanced and performance; below that the menu greys it with the scale to raise to, and MSAA is used. The scene's draws are jittered by AMD's Halton sequence (and, upscaling, drawn smaller into the EFB's corner); the lens comes from the XF projection, and the motion vectors from every 3D draw drawn again with its position matrices as the frame before had them (the camera is in each one), paired as the pictures between frames pair them. Frame generation (`fsr3_frame_generation`) gives FSR 3's made frames as the pictures between frames, with `frame_rate = display` or `unlimited`. `docs/enhancements.md`, C. AMD's passes are compiled once with DXC by `tools/fsr3_sdk.py` (pinned files and SHA-256s), and the motion shader by `tools/build_shaders.py`.
- **Experimental Android (ARM64) download** (Mario Kart: Double Dash!! QilinRecomp's design): `...-android-arm64.zip`, the game's runtime (`lib/libpunchout_android_kit.a`) with an SDL3 Gradle app, and `...-android-setup-windows-x64.zip`, a Windows setup (**Set up Punch-Out for Android.exe**) that downloads the build tools, checks the player's extracted disc with `qilin identify`, lifts it with the kit's plan and builds a personal APK (`build-apk.py`, **PunchOut-Android.apk**), saves it or installs it over USB. Android 13+, ARM64 and Vulkan 1.3; the app (`io.github.qilin1066.punchout`) copies the disc's folder in from the phone's storage. Touch controls: the Wii Remote held sideways (the cross pad as a stick, 1, 2, A, −, HOME, +) added to player one's controls as the keyboard's keys are; a touch on the picture is SDL's mouse, the pointer, and its click (A's binding) only when the overlay's Tap says so; a Settings button opens the settings menu, which takes touch. The download carries no game code. `punchout_touch_test`, `punchout_android_builder_test`, `punchout_android_touch_layout_test` (with a JDK), and CI's cross-build, link check and synthetic APK (`player-kit-android.yml`).
- **Deterministic replays** (Wii Fit QilinRecomp's, first Wii Party QilinRecomp's): `PUNCHOUT_REPLAY=1` runs a scripted game the same way every time on the guest's own clock, the scripted input and pointer sampled at each retrace; `PUNCHOUT_PICTURE_HASHES` hashes every frame and every retrace's sound; `PUNCHOUT_REPLAY_RETRACES` ends the run. `tools/check/replay_check.py` with `replay_scenes.json` (a practice fight from a save with one profile, 7,200 retraces): of three runs two gave the same hashes line for line, and the third differed in one picture of 7,195 (retrace 6497; the sound the same throughout), so something drawn still depends on timing there. The running thread's description in the replay's watchdog lines is `snprintf`, not `std::format` (macOS 10.15).

### Changed

- **Performance: a frame's draw states kept in shared blocks** (`gx::States`, from Mario Kart: Double Dash!! QilinRecomp): each state is 256-byte blocks, and a new one shares every block of the state before that nothing was written to, copying only the matrix words and BP registers written, instead of a whole ~5 KB state per change. A practice fight's frame (`PUNCHOUT_DFF`, `punchout_gpu_test --bench-dff`, twelve alternated rounds on a machine busy with other builds): its 342 states take 308 KB, and recording it 2.38 ms becomes 2.26 ms (median of the rounds' medians); the pictures are the same byte for byte at 1x and 3x. `PUNCHOUT_CHECK_DECODE=1` checks the shared states against states built whole.
- **Primitives of one state joined into one draw** (`recorder.cpp`, from Mario Kart: Double Dash!! QilinRecomp, as in the family's other games): a primitive straight after a draw with nothing written meanwhile that the state reads, the same vertex layout and the same matrix row is added to that draw as an indexed triangle list. `PUNCHOUT_JOIN=0` draws each alone. Punch-Out!! draws few, large primitives: the fight's frame goes from 379 draws to 342 and records in the same time either way (2.22 and 2.23 ms), the pictures the same.

## [0.25.0] - 2026-12-10

### Changed

- Launcher 16 (`tools/player-kit/launcher/`): the same launcher folder as every sister project, the union of their copies (Toy Commander's several games per download, Wii Play's Dolphin disc images, Road Rage's image extraction, shader preparation, disc library scan and crash report, Metropolis Street Racer's bounded file reads and safer program swaps, and the shared JSON, version and command parser tests). Each game-specific feature is a `game.txt` key, off by default, so nothing changes for this game's players beyond the shared fixes; ADOPTING.md lists the keys.

### Fixed

- **A picture every 1/60 s, not a late one in twenty-five** (`main.cpp`, `video.cpp`, `recorder.cpp`): the main thread waited up to 4 ms for the next frame to draw, and a retrace that came meanwhile was shown only when that wait ended, so pictures reached the screen 0-5 ms after their retrace (2.5 ms on average) and about 4% of frame times were 19-22 ms. VI's retrace now ends the wait. In a practice fight at 5x (three runs each, alternating): 1% low 46.8-47.2 fps and worst frame 22.3-22.4 ms before, 54.1-57.0 fps and 17.9-19.9 ms after; a picture is now shown 0.01 ms after its retrace on average, and never an older frame than before (the frame drawn into the frame buffer VI names was already drawn, or queued and drawn first, in every case traced). What is left is when the guest takes the retrace interrupt (15.3-18.1 ms apart at the 1st and 99th percentiles).
- **Two copies of the game on one data folder** (as Mario Kart: Double Dash and Billy Hatcher QilinRecomp): they overwrote each other's saves, settings, pipeline cache and log. A lock file in the data folder is taken at start; a second copy says so and closes (exit code 3). The game's reset starts the new copy after letting go of it. Not on iPadOS/iOS. `qilin_folder_lock_test`.
- **An unplugged sound device is noticed** (as Billy Hatcher QilinRecomp's): a device chosen by name that was unplugged went quiet with no error, and the game stayed silent until it restarted. When its callback has been silent for a second while the game kept playing, the system's default device is opened through the existing retry. `qilin_audio_callback_test` stops a device and checks it recovers.
- **No click when the sound runs dry or its queue is trimmed** (Mario Kart: Double Dash's and Billy Hatcher's `AudioTransitions`): the device is given everything it asks for, what the queue lacks as silence, and each such edge is ramped over 2 ms; continuous sound passes through bit for bit. `qilin_audio_transition_test`.
- **Even frames on 300, 360 and 480 Hz displays** (Billy Hatcher's and Mario Kart's `host/pacing.hpp`): fullscreen could pick such a mode as one that shows the game's frames evenly, but the retraces locked only to multiples of 60 Hz up to 4, so they ran free on it and frames landed unevenly. Both now use the same test, multiples up to 8 of 59.94 or 60 Hz within half a percent. Away from such a display the game still runs at its free 60 Hz. `qilin_frame_times_test` checks the rates.
- **Guest memory on 16 KB pages** (from Mario Kart: Double Dash QilinRecomp): the ranges made usable are aligned to the system's page size, not 4 KB, as `mprotect` needs on Apple silicon and some Android devices.
- **`rt::fatal`'s message callback is read once, atomically** (from Mario Kart: Double Dash and Billy Hatcher QilinRecomp): a fatal error can happen on any thread, and the plain pointer was read twice.
- **A signalling NaN keeps its bits when a single becomes a double** (from Billy Hatcher QilinRecomp): `to_d` tests the bits for a NaN instead of comparing the float with itself, which can quiet it.
- **With MSAA on, dots of the wrong colour along texture seams** (from Mario Kart: Double Dash QilinRecomp). A partly covered pixel was shaded at its centre, which can lie past the triangle's edge, so its texture coordinates ran past the edge. Multisampled draws now interpolate their colours and texture coordinates at the centroid (a SPIR-V decoration added as the shader modules are made); with MSAA off the shaders are byte for byte as before. `punchout_render_test` checks a texture seam (196 wrong pixels at 4x without the fix, none with).
- **Function discovery: a pointer whose `lis` was hoisted out of a loop** (from Wii Play's recompilation, 003fafd). A `lis`/`addi` pair that builds a function's address in text is found when the `lis` sits before the loop that uses it, read as the register's constant value at the `addi`, so such a callback is lifted. Punch-Out's own disc reads the same (the coverage is unchanged); the case is in `qilin_tests`.
- **A sharp picture at higher internal resolutions** (Wii Play's renderer, d2f1658): the copy to the screen no longer blurs across the console's own rows with the TV's deflicker filter when the game is drawn above 1x; copies with unusual weights (an effect's), and texture and depth copies, keep the game's filter. `punchout_render_test --scaled-copy-test` checks a 2x edge.
- **Wider than 16:9, a full-screen effect drawn through a camera's projection stays full screen** (Wii Play's hud.cpp, d2f1658): a flat quad covering the screen through a perspective projection, writing no depth, is neither counted as the scene nor widened, so it no longer shrinks to the console's picture in the middle. Checked without the game (`punchout_enhance_test`); no such effect is known in Punch-Out yet.
- **`qilin_padtest` waits for its window's focus** (Wii Play's, d2f1658/b3923a8): controllers are read only while the window has it, so where the session can't give it (another program in front, no window manager) the test is skipped instead of failing every check; `QILIN_TEST_WAIT_FOCUS` waits a minute.
- **More of the sister projects' shared fixes** (the GameCube/Wii family's `improve/runtime`, `improve/audio` and `improve/display`):
  - Saves and the data folder: a save written in place, NANDMove's rename and the rename that swaps in a new settings or cache file reach the disk before the game hears they're done (the drive itself on macOS and iOS); a replacement held for a moment by another program is tried again; NAND refuses a seek outside the file and a read or write the file wasn't opened for, lands a write straight after a read where the read ended, and NANDCheck says a save the disk can't hold doesn't fit. The save history keeps a read-only save, takes a deleted save first, removes copies cut short at the start and no longer refuses a save over an old copy it can't remove. A failed move from the old data folder plays from there and is tried again at the next start; one on another drive is copied, then deleted.
  - Threads and hardware: alarms due together fire in their times' order, a periodic one held back fires once and goes on from then, and one started at the current time fires then; `OSSleepTicks` suspends its thread under an alarm; joining and a thread's end are as the OS leaves them; the pixel engine's interrupts are one per acknowledgement; VI's frame buffer, black and mode reach the screen after `VIFlush`; a display list begun waits for the GPU thread to decode what it has. DVD: `DVDClose` cancels a read in flight, a read past a file's end gets what follows it on the disc, a read 2 GiB or more into a file seeks there on Windows, and a file the game opens isn't kept across a reset.
  - Renderer and display: the swapchain keeps within the surface's limits and a surface lost while it is rebuilt is made again; a window with no height, or whose images stop coming, no longer costs a wait each picture; a draw whose viewport the device can't take is skipped; a texture's LOD bias stays within the device's limit; saved pipelines are used only on the device that made them, and ones that can't be saved are said once; a frame with many textures takes another pool of descriptor sets; an EFB copy is checked against all the memory under it; the texture cache is bounded in count and size; a fractional maximum LOD keeps the mip level above it; a display without 8-bit UNORM never gets an sRGB-encoding format; presents are fenced where the driver can.
  - Sound: a volume change or the background mute fades over 10 ms; the queue follows the device's period after SDL moves the stream; an AX voice naming a coefficient table that isn't there resamples linearly; running dry is reported even when the game pushed nothing.
  - Menu, controls and the rest: keys are shown as the keyboard's layout labels them, and the comma, the keypad's comma and keys whose name has a `#` can be bound; identical controllers keep their places when plugged in again, and one plugged in while the menu is closed works it; the mouse leaving the window points off the screen; the menu follows the display's scale and the window's pixel format, and gives Close and Quit a line of their own in a narrow window; two monitors of one model can each be chosen; texture packs refuse a picture too large by its PNG header and halve a replacement larger than the GPU's textures; a capture is never left half made, nor replaced by a second within the same second; the log stops taking lines at 64 MiB (but for a crash or fatal error) and names the build first; Windows builds carry the game's manifest (UTF-8, long paths); the recompiler proves two switches sharing one loop and looks further back for a switch's bound check (from Wii Sports QilinRecomp).

### Added

- **Multisample anti-aliasing** (Billy Hatcher's design, renderer, shaders and setting): `[display] msaa = off, 2, 4 or 8` and *Anti-aliasing (MSAA)* on the Display page, at most what the GPU has, changed while the game runs (from the next frame); off by default and in the original and low-end presets, 4x in `desktop`. The draws go into multisampled twins of the EFB's colour and depth; each pass that a copy or a pixel-format conversion follows resolves into the EFB at its end (colour averaged, depth from sample 0), so the game's copies (the frame buffer, the fights' shadow and effect textures, depth copies) read the picture as without. Cut-outs' edges are smoothed too: a draw whose alpha test can drop pixels makes the test for each sample (`gx.frag`'s COVERAGE modules, no device feature needed). Pipelines carry the sample count in their keys (`pipelines.keys` and its header are unchanged). Pictures between frames draw into twins of their own, and the EFB kept as a frame starts is kept as samples. Off draws exactly as before (the plain shader modules are byte for byte the same). `punchout_render_test` checks a diagonal edge and an alpha-test edge (hard at 1x, mixed at 4x) and the picture carried over a change both ways; `PUNCHOUT_MSAA=n` runs the whole suite multisampled.
- **SMAA and AMD FSR 1** (Billy Hatcher's and Mario Kart's passes, `host/src/post.cpp`): `[display] smaa`, `fsr` and `sharpness` (0-100), and the Display page's *SMAA anti-aliasing*, *AMD FSR 1 upscaling* and *FSR sharpness*. SMAA runs at the picture's own size; FSR scales it up to the size it is shown at where that is larger (not at whole multiples), and is greyed out on a graphics device whose queue has no compute shaders. Both are off by default and in the original and low-end presets. Their authors' sources are fetched pinned at configure time (`host/shaders/post/third_party.txt`) and their licences go into every download's `LICENSES/`.
- **The HUD moved in from the screen's edges** (Simpsons Road Rage's design, on the GameCube/Wii family's HUD placement): `[display] hud_placement = original|custom` with `hud_inset_x` and `hud_inset_y` (0-25 percent), and the Display page's *HUD placement* with its two sliders and *Reset to original*. Parts at the sides of the view move in by the horizontal inset, those also at the top or bottom by the vertical one; the middle stays. It works at the console's own shape as well as on a wider picture.
- **The sound device** (Billy Hatcher's): `[controls] sound_device`, a playback device by its name, and the Controls page's *Sound device* list, from the next start. One that isn't connected, or won't open, plays on the system's default, as before. `qilin_audio_callback_test` plays through a named device and a missing one.
- **More settings from Billy Hatcher**: `texture_lod_bias`, `sound_latency` (10-200 ms), low latency that can be switched off, `QILIN_SAVE_DIR` (the launcher's name for the data folder), and a `gamecontrollerdb.txt` next to the program for SDL's controller layouts. `PUNCHOUT_PROFILE` profiles on Windows too, named from the PDB.

### Performance

- **Performance**: the renderer keeps three frames in flight on the GPU instead of two (`PUNCHOUT_GPU_SLOTS=2` for two; from Grabbed by the Ghoulies QilinRecomp). With two, a frame the GPU took longer over had the main thread wait for it before recording the next, the GPU thread wait for the main thread, and the game for the GPU thread. In a practice fight drawn at 8x (GPU-bound, 16-19 ms of GPU time a frame), two runs each on a machine busy with other work: the main thread's wait for the GPU went from 6-12.6 ms a frame to 2.4-5.5 ms, and the fight's frame rate from 33-40 to 42-44 fps. With the GPU keeping up at 60 frames a second the third is never filled (the wait was 0.01 ms a frame either way at 5x), so it adds no latency.
- **Performance**: GX RGB565 and RGB5A3 texture decoding uses vector rows for full tiles on x86-64.
- **Performance**: GX CMPR decompression blends packed colours and writes pixel rows in blocks.
- **Performance**: GX C4 and C8 texture decoding expands the palette once per large mip and uses it for each output row.
- **Performance**: texture-cache cleanup skips frames before its earliest possible expiry, keeping the same release deadlines for decoded textures and EFB copies.
- **Performance**: full GX RGBA8 texture tiles interleave their colour planes in vector rows on x86-64 and AArch64.
- **Performance**: the GX recorder reuses a decoded vertex format and plan when the relevant CP registers match. Indexed vertex data is read from guest memory on each draw.
- **Performance**: verified SDK routines now use native host memory operations in cached guest RAM (`memcpy`, `__fill_mem`, `strlen`, `memcmp`, `strncmp`). Transfers that need the original interrupt or hardware behaviour use the lifted routines.
- **Performance**: single-mode functions with paired-single work keep each floating-point register as one vector (`ps::V`: SSE2, SSE4.1 and FMA where the build has them, NEON), `psq_l`/`psq_st` of the integer types included, with the scalar helpers' bits exactly (the difftest's 18,957 cases agree; `qilin lift --no-ps-vectors` lifts as before). From Billy Hatcher QilinRecomp.
- **Performance**: a texture is hashed again only when guest memory under it was written (its pages watched for writes, as Billy Hatcher's), not after every `GXInvalidateTexAll`: the practice fight re-read 5.4 MB of textures a frame. `PUNCHOUT_TEXTURE_WATCH=0` hashes as before; `punchout_watch_test` checks every kind of writer.
- **Performance**: the fighters' common vertex layouts decode through decoders made for them, with byte swaps, and the scissor search and shape lookup no longer allocate or hash each draw: a captured fight frame (`punchout_gpu_test --bench-dff`) decodes and records in about a third less time, pictures byte for byte the same.
- **Performance**: with every guest thread blocked, only the retrace and the game's alarms are waited for to the microsecond (a periodic alarm faster than the retrace wakes at the OS's slack); the rest no longer yields its way to the deadline, a third of the sound thread's CPU in an Exhibition fight. The AX mixer passes over voices that aren't playing and swaps blocks four words at a time, and the controls read the keyboard once a pass.

## [0.24.2] - 2026-12-08

### Fixed

- Keep compiler cache entries separate when source paths, compiler arguments, or environment overrides differ.
- Preserve complete launcher records during concurrent writes. Keep both streams when child output and errors share a log.
- Validate update names and sizes, honor cancellation before unpacking, and preserve files when a new launcher name is already in use.

## [0.24.1] - 2026-12-07

- The saver stays alive until shader compiler workers finish, so its final snapshot includes their results.

- Pipeline cache persistence uses Road Rage's checked, synced, unique temporary replacement. Failed writes remain pending for retry without losing concurrent pipeline additions. Shader-key batches are replaced whole so a short write cannot corrupt their journal.

### Changed

- Updated the project code and documentation notices to all rights reserved.

## [0.24.0] - 2026-12-04

### Added
- **F9 captures the next frames for a bug report**: the next four pictures shown as PNG (with the settings menu open, the paused one; with the game showing no new picture for a second after F9, the picture as it is, marked as stuck), the log so far, the settings and what the program knows of the machine, in one `.tar` in `captures` in the data folder; where it went is shown on screen and logged. F9 can no longer be bound to a control. From Mario Kart: Double Dash!!'s and Ridge Racer 7's, with their writers' test (`qilin_capture_test`); the pictures are the XFB as the game made it, read back (`host::read_image`).
- **Frame rates above 60: pictures between the game's frames** (`[display] frame_rate`, and the menu's Display page), ported from Mario Kart's (with Billy Hatcher's): `original` (the default, as before), `display` (a picture for each refresh of a display faster than 60 Hz) or `unlimited` (without vsync). The game still makes its 60 frames a second, its timing untouched; the renderer keeps the newest frame and the one before and draws the newer one's draws again with each object's matrices moved part of the way back (`interp.cpp`: rotations as rotations, cameras as rigid motions, cuts and jumps shown as the newer frame has them, objects new in the frame standing still in the world, texture scrolls blended unless they wrap). Which matrix is which comes from GX's position-matrix loader, now native (`mtxtag.cpp`; the plan replaces `GXLoadPosMtxImm`, `801F5AF4`, which writes the same bytes): Next Level Games' renderer loads every model through three call sites, and each load is tagged with its caller, the object's own matrix's address and the camera's view; indexed loads by their own address. Where the frame before didn't clear the whole EFB (Punch-Out's fights leave the depth), the EFB is kept as the frame starts, for its pictures between to start from, and the frame's change of the EFB's pixel format part way (every frame of Punch-Out's makes one) is converted again in each picture (Mario Kart's renderer gave neither any pictures between). **Seen in a fight (offscreen, a 120 Hz stand-in): pictures between are drawn for every frame, about 0.8 ms on the CPU and 1.2-1.9 ms on the GPU each at 2x; the camera and the arena's still models are blended, but the boxers aren't yet**: the matrices their items are loaded from are at a different address every frame (43 loads a frame never pair), so they step at 60 a second under a smooth camera (`docs/enhancements.md` has the numbers and the next step). Off by default. `punchout_interp_test` (Mario Kart's cases, with the wider picture's placing) and `punchout_render_test`'s new cases through the real recorder and renderer check pairing, half-way positions and turns, jumps, cuts, phase 0 and 1 pixel for pixel, frames that don't clear, and history dropped on a mode or filtering change. `PUNCHOUT_PRESENT_HZ`, `PUNCHOUT_DUMP_BURST` and `PUNCHOUT_INTERP_LOG` are for runs without a display (`docs/runtime.md`).
- **A picture wider than 16:9** (`[display] aspect` and `hud`, and the menu's Display page), ported from Mario Kart's and Billy Hatcher's: `aspect` is `console` (the default: the Wii's own 16:9, or 4:3 with `[console] widescreen` off, as before), `auto` (the window's shape) or any width:height from 4:3 to 4:1 (21:9, 32:9). Wider than the console's shape, a frame that holds a 3D scene across the screen (Billy Hatcher's rule) is shown that much wider: its cameras are widened at the GPU's level (Hor+: a copy of each scene draw's state with the projection's first row over the widening; the game itself isn't patched), and its flat parts are squeezed back to their own proportions by the siblings' flat squeeze (`hud`: at the screen's `edges`, in the `middle`, or `stretched`). Menus, movies and other flat screens keep the console's shape; each frame carries its own (`gx::Frame::widening`), so a change of scene never shows a frame at the wrong one. Punch-Out does 16:9 itself (the console's setting, read once in its video set-up at `801BA9A4`), so 16:9 is unchanged. `punchout_enhance_test` records scenes through the real recorder, unwidened and widened at 21:9, 32:9 and 16:9-on-4:3, and checks each camera and flat part (Mario Kart's cases, on the Wii's 640-wide frame); `punchout --render-dff` with `PUNCHOUT_ASPECT=21:9` draws a captured frame widened. The game still culls by its own 16:9 cameras, so something at the far sides may be missing (`docs/enhancements.md`).
- **iPad and iPhone (iOS 16 or newer) through the Mac download**, as Toy Commander's and Billy Hatcher's: the Mac app now carries the runtime built for iPadOS (`Contents/Resources/ios-kit`: `tools/player-kit/package-ios-kit.sh`, `ios.cmake`, the Xcode project in `tools/player-kit/ios/`), and its launcher's **Play on iPad** builds the game from it with the player's own Apple ID, installs it and copies the extracted disc into the app's Documents. **A controller is needed on the iPad** (Xbox, PlayStation or made-for-iPhone, or a keyboard): it plays the Wii Remote held sideways as on a computer, a second one is the second player, and there are no touch controls (a touch is the Wii Remote's pointer and its click, and works the settings menu); with neither a controller nor a keyboard connected the game says so on screen. The runtime on iPadOS (`QILIN_IOS`, every change behind it): SDL3 for UIKit, MoltenVK linked in statically, the one extracted disc found in Documents (none, several or half a copy: a message saying what to do, and Check again), the data folder with the NAND's saves and `punchout.log` in `Documents/qilin/punchout` where the Files app shows them, fatal errors shown in a message, the game parked with its clock and sound stopped while the app is in the background, the menu inside the safe area without its window and refresh-rate settings, and "auto" internal resolution at most 3x. The game's reset and *Restore and restart* close the app, to be opened again. CI (`macOS download`, job `ios-kit`) builds the kit for a device and for the Simulator, links an app from each with the kit's Xcode project, and runs the Simulator's in an iPad Simulator: the no-disc message, the guest's 4 GB of address space with MEM1 and MEM2, a MoltenVK device and 60 pictures presented (`tools/player-kit/check-ios-kit.sh`). `docs/platforms.md` has the design. (Begun by an earlier session, finished here.)
- **Stack overflows are reported, and a report names the host thread** (Mario Kart's `report.cpp`): the crash handler runs on a stack of its own on POSIX (`SA_ONSTACK`, a `sigaltstack` per guest thread) and with 64 KB kept for it on Windows (`SetThreadStackGuarantee`), so an overflow in deeply nested lifted calls leaves a report in `punchout.log` instead of ending the game without a word. A crash or fatal error away from a guest thread says where it was ("on the GPU thread", the main thread, the watchdog). `qilin_crash_report_test` takes a bad access and a real stack overflow on a named thread and is judged by the report: no project had a test that the handler writes one.
- **`qilin_seqtest`: the lifter's sequence test** (Billy Hatcher's, by way of Mario Kart's): 1,500 generated programs (forward branches, conditional returns, a CTR loop, calls and tail calls into a callee, the int-to-float idiom) lifted as the game's functions are and each run 32 times from random states against the reference interpreter, comparing every register, CR, XER, LR, CTR, the GQRs, the reservation, traps and memory. `qilin_difftest` lifts one instruction at a time and can't see what the lifter does across instructions (registers kept in locals and written back around calls, single mode); this needs no game data either. CI runs it, with `qilin_difftest` and `qilin_tests`, built by Clang for AVX2 processors at -O2 and -O3 (job `lifted-avx2`), as the downloads build the game with `-march=native`: there Mario Kart's and Billy Hatcher's lifted code was miscompiled (Clang's `vzeroupper` after `preserve_all`), and only this test showed it.
- **Texture packs**, from Billy Hatcher QilinRecomp: `texture_dump = true` saves each texture the game draws once to `textures/dump` in the data folder as `<hash>_<format>_<width>x<height>.png` (palette formats: `_<palette hash>` added, so palette swaps are textures of their own); PNG files so named in `textures/load` (or folders in it) are drawn in those textures' place, at any size, with mip levels made for them (`texture_load`, on by default). Both, and **Reload texture pack** (the folder read again while the game runs; only the textures whose files were added, edited or removed made again), on the menu's Display page. Files are read, decoded and written on a thread of their own, so no frame waits for the disk; a texture is hashed only when it is loaded and only while there is a pack or a dump; a texture rewritten every frame is dumped a few times only; a file that can't be read is named in the log and the game's own texture drawn. On the iPad the folders are in the app's Documents (the Files app). `punchout_pack_test` checks names, PNG files, dumps, replacements and reloads without a GPU. See the README.

### Changed
- **The lifter is Mario Kart's whole-program one** (`recomp/src/lift.cpp`, `lift.hpp`, `runtime/include/qilin/rt/cpu.hpp`, from Mario Kart: Double Dash!! QilinRecomp, which was seeded from this one's 0.22.0 and has carried it on since), with the Wii's memory kept (MEM2 at 0x90000000 and its uncached mirror at 0xD0000000 plain memory, the hardware up to 0xCD010000 through the hooks). Single mode (a function's floats in host floats) is no longer for leaf functions only: it runs across calls and `stfd`/`lfd`, keeps a value that isn't a single in the Cpu, and its double version takes over mid-function where a register turns out not to hold a single (Mario Kart's movie decoder went from 50.9 to 6.9 ms a frame). Around a direct call only the registers the callee, with everything it calls, may touch go back to the Cpu and are read again (`qilin lift` summarises every function and closes the sets over the call graph), and of those only the ones this function changed; guest memory is reached through a base held in a local, with one range check for an 8-byte access and for `lmw`/`stmw`; the floating-point helpers are cheaper, their rare paths out of line, and a fused multiply-add uses the processor's FMA instruction when it has one, chosen at run time (a baseline x86-64 build no longer calls the C library's software `fma`, measured at 17 ns against 1.8 in Mario Kart). The single-mode `fres` of a double keeps a NaN's whole payload, and with Clang and AVX the rare paths keep the usual calling convention (Clang's `vzeroupper` after `preserve_all` zeroed registers the caller kept: `lifted-avx2` and `qilin_seqtest` check it). `qilin lift --leaf-single` and `--full-sync` lift as before, to measure against.
- **Safe points on every backward branch of lifted code**: a loop that calls nothing tests a flag on its way round, and when the game's poll clock has set it (every millisecond, `punchout/src/os.cpp`'s `start_poll_clock`) delivers what's due there (`rt::set_poll`, `poll_point`), as Mario Kart's do: before, interrupts reached lifted code only at a replaced call or an idle poll loop, so a long loop held the sound's interrupt back. `PUNCHOUT_POLL=0` turns them off, to measure against.
- **The poll clock wakes only when a deadline is due** (`punchout/src/os.cpp`, ported from Mario Kart: Double Dash!! QilinRecomp's dbbefa3): instead of raising the safe points' flag every millisecond, its thread waits on a high-resolution timer for the next timer deadline the game's thread published (each safe point, each delivery, and an alarm as it is set publish it), raises the flag then, again each millisecond while it stays undelivered (interrupts off), and 4 ms after the last publication in case a timer was set without a word. Far fewer wake-ups of a core, which counts on a Raspberry Pi. `PUNCHOUT_POLL=ms` keeps the old ticker to compare; the 5 s report's line on the game's threads adds the safe points taken inside loops and the flags raised, a retrace. `punchout_threads_test` checks safe points in a loop, with interrupts off, and inside a handler that loops.
- **Billy Hatcher's later lifter and runtime speed-ups** (Billy Hatcher QilinRecomp, which carried Mario Kart's lifter further): an access through the stack pointer or the small-data bases (r1 plus a displacement, r2, r13) skips the slow range's test, plain memory as no lifted code here ever points them elsewhere; the GQRs a function's `psq_l`/`psq_st` use are kept in locals (read again only after a call that may write one), and single mode's paired loads and stores of every integer type are inline away from GQR0; `fctiwz` of a value in range is the host's truncating conversion, not a library call; a double rounded to single goes to its float in one helper (`single_to_f`), and single mode's common result takes one branch; `lfd` of a stack slot just written by `stw` (the int-to-float idiom) takes the stored words instead of waiting for the stores to reach memory; `fmr` of a register to itself reads nothing; and calls into replaced functions go through a direct-mapped cache instead of a binary search each. `qilin_tests` gains Billy Hatcher's checks of the int-to-float forwarding, the GQR locals and the inline integer `psq` forms against the general helpers. With Mario Kart's lifter above, measured in a headless run to the practice fight (`picture_scenes.json`'s script, Visual Studio build for AVX2): the game's threads' own work in the fight (less their wait for the GPU thread) fell from 9.5 to 10.2 ms a retrace to 3.8 to 4.1, and all of it with the wait from 15.2 to 16.7 ms to 8.7 to 9.1; retraces went from 3.4 to 5.6 ms late on average to 0.4, and the fight from 282 to 297 pictures in each 300 retraces. The executable is 32 MB, from 55.
- **The players' launcher is launcher 6** (copied from Toy Commander's): Play on iPad builds an app that asks for entitlements again without them when a free team can't sign them, and says what that may cost; this game's iPad app asks for none, so nothing changes for it.
- **CI**: every test now runs under AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer on Linux, the render tests on lavapipe among them (job `linux-x64-asan-ubsan`, with `tools/check/lsan.supp` for what the graphics stack and SDL keep until exit), and the thread hand-overs and the guest clock under ThreadSanitizer (`linux-x64-tsan`), as Mario Kart's; before, four tests ran under the sanitizers with the leak check off. Every job has a time limit, a newer push to a branch or pull request replaces the run before it, the workflow's token is read-only, compiler errors and warnings are shown as annotations on the commit, a check fails the build if a file `.gitignore` names (game data, lifted code) is ever tracked, every Python tool is compiled, the macOS runner is named (`macos-15`), and the downloads' workflows try their toolchain downloads three times.
- **Visual Studio builds compile the game's files six at a time** (`/MP6`, `QILIN_MSVC_MP` to change it): MSBuild compiled the 32 lifted files one after another, so `Play Punch-Out.bat`'s first build used one core for most of its 10 to 40 minutes. Bounded as in Mario Kart and Simpsons, where a lifted file's compiler was measured at about 1 GB.
- The system's volume mixer (Windows, PipeWire) shows the game's sound as "Punch-Out!!", not under SDL's default name (`SDL_HINT_APP_NAME`, as the Xbox projects and Rhythm Heaven Fever set it).

### Fixed
- **The boxers are smoothed between frames too** (`frame_rate` display or unlimited): the model items `801C0090` loads matrices for now pair by their order, the n-th of a frame with the n-th of the frame before. Their world matrices' addresses, the id first tried, are new every frame, and the items themselves (r31) are too (only 5-19% of a frame's items were the frame before's, `PUNCHOUT_INTERP_LOG`). In a fight 93.3 of 93.6 loads a frame now pair (50 before), with no jump and no camera cut; a punch moves across the pictures between, the boxers whole. A frame with another count of items draws them as it has them. `punchout_interp_test` has the case. `frame_rate` stays `original` by default.
- **Sound after a stall**: when the audio DMA was 100 ms or more behind (a shader compiled, the disc stalled), the old buffer was kept and played a period later, and the interrupt that asks AX for the next was put off as long. The stale buffer is now discarded, the DMA reloads and asks for fresh sound at once (Mario Kart's 0.1.3 fix). And a change of the AI's stream rate while its sample counter runs keeps the count: before, all the time since the counter started was counted again at the new rate, so the counter jumped (Mario Kart's 0.1.4). `punchout_audio_dma_test` drives the real DSP and AI registers through both.
- **A save restore that can't be carried out no longer stops every start**: a request whose backup is gone (or that names a file outside the history) was reported and left in place, so the game refused to start until `restore-save.txt` was deleted by hand. It is now set aside as `restore-save.failed.txt`: that start still says what went wrong, the next plays the current save (Mario Kart's 0.1.5 fix, with its test case). Game â†’ Previous saves shows each copy's time as the computer's own, not UTC.
- **Threads**: `OSCancelThread` leaves a thread that has already ended alone, as the console's OS does (it woke the thread's join queue a second time; Billy Hatcher's fix, where the same call also corrupted the list of active threads). The idle wait's length can no longer overflow when no timer has a deadline and only a masked interrupt is pending. The locks and condition variables that parked guest threads and the detached GPU thread wait on (the hand-over, the pause, the idle wait, the GPU's and the recorder's queues) are never destroyed, so a program that returns from `main` with them waiting can't hang in glibc's `pthread_cond_destroy` (Mario Kart's CI runs on Linux did).
- **The game's clock no longer leaps after the PC sleeps, or steps back after the menu's pause** (Mario Kart's `guest_clock.hpp`, with its test as `punchout_guest_clock_test`): Windows' steady clock counts on through sleep, so `OSGetTime` jumped by hours after a night asleep and code that times itself saw one enormous frame; a read that follows the last by more than two seconds now means nothing ran, and the clock carries on from where it was (the log says so). The settings menu's pause freezes the clock instead of subtracting the pause afterwards: before, a thread that read the time during the pause saw it advance and then fall back by the pause's length.
- **The guest's address space has a guard past 4 GB** (`runtime/src/memory.cpp`, as Mario Kart's): 64 KB more are reserved and never backed, so an access of up to 8 bytes at the very top of the space faults there instead of touching whatever the host mapped next.
- **NAND paths can't leave the save folder on Windows**: a name with `\` or `:` (which the host reads as a separator or a drive, as in `..\..\x` or `C:x`) is answered as invalid, as Rhythm Heaven Fever's NAND does. No path the game uses has either. `punchout_nand_test` has the cases.
- **A frame buffer VI shows is read only inside the console's memory**: one that would run past the end of MEM1 or MEM2 (a wild address or size in the game's render mode) stops with a message instead of reading past guest memory on the main thread (Billy Hatcher's fix, with MEM2 allowed here).
- **A damaged `pipelines.keys` can't feed bad values to the graphics driver at start**: the file is appended to every 20 s, and a record cut short (the game killed mid-write, a full disk) left every later record read out of step, its bytes taken as blend factors, topologies and logic ops while pipelines were built. A key out of range now ends the reading, keeping what came before (Billy Hatcher's fix; the built-in seed's 675 records pass the same check).
- **Errors found while decoding the game's graphics commands are reported safely**: on the GPU thread the report walked the guest CPU's registers and stack while the game's own thread went on running with them; it now names the GPU thread instead. The "unknown command" report read the bytes before the bad command through a pointer that had wrapped past the buffer (Billy Hatcher's fixes).
- **The window survives what a display can do to it** (Mario Kart's present path, `host/src/display.cpp`): a lost Vulkan surface (the display driver restarted, the window moved to a display another adapter drives) is made again instead of ending the game, five times in a row at most; waiting for the next image is bounded at 250 ms, so a compositor that stops handing out images drops a picture instead of freezing the game; a swapchain that stays "suboptimal" is rebuilt three times and then used as it is, where it used to be rebuilt, with a wait for the GPU, on every frame; a display change, a restore and a mode change rebuild it too; and a minimised window waits one display period for each picture instead of spinning. Integer scaling no longer divides by zero for a picture too narrow to have a width, and moving the window to another monitor while in full screen picks the full-screen mode on the monitor it is going to, so it no longer comes back to the old one (Billy Hatcher's fixes).
- **Full screen is remembered however it was switched**: F11 and Alt+Enter were kept for the next start only if the settings menu was opened afterwards, and F3 could write the old full-screen setting back. The window's own state is saved as it changes (Mario Kart's 0.1.5). Save recovery's message has its own line, no longer shared with the Controls page's.
- **The picture under the settings menu can't be freed or reused while it is shown**: the display draws the last picture again while the menu is open, but the renderer could hand that image out again as a spare, or destroy it, once the game copied a frame at another size and a few frames were drawn without one being shown. The shown image is now kept until another takes its place (Billy Hatcher's `Renderer::set_shown`).
- **The host layer's fatal errors reach `punchout.log` and say something a player can act on** (Mario Kart's `set_fatal_handler` and `result_name`): a Vulkan, SDL or sound failure used to be written to the console only, which closes with the game. A failed Vulkan call is named (`VK_ERROR_DEVICE_LOST`, not `-4`), and a lost device or an out-of-memory error says what to do about it.
- **The game starts and keeps running without a sound device**: no playback device at start (or a stuck sound driver) used to stop the game with "no sound output device", and any later failure of an SDL sound call ended it. The sound output is now tried again each second, a stream that fails is closed and opened again, the volume is kept meanwhile, and the log says when sound is missing and when it is back (Toy Commander's sound recovery, with its test: `qilin_audio_callback_test` starts with an invalid sound driver and recovers). The few errors that remain fatal are written to the log.
- **A mistake in `punchout.ini` no longer stops the game** (Mario Kart's 0.1.6): a line that doesn't read (an edit gone wrong, a setting from another version) used to end the start with "fix it, or delete the file". Now every line that reads is kept, each that doesn't goes back to its default, the file as it was is kept beside it as `punchout.ini.bad` and a clean one written, and the game says what happened on screen for 20 seconds (and in the settings menu) as well as in the log. A rejected line leaves nothing behind (an `anisotropy` that isn't a power of two, a control whose list has one bad item). A key name this keyboard layout doesn't have is left out with a line in the log instead of stopping the game, and so is a first start in a folder that can't be written. Monitor, graphics device and controller names with a `#` in them, or white space at their ends, are written in double quotes and read back whole (before, "Monitor #2" was cut at the `#` on the next start). `punchout_settings_test` has the cases.
- **The copy filter is not applied to copies of depth** (as on the console, by Dolphin's account, and as Mario Kart's recorder does): a depth copy's bytes are one number, not channels to blend with the lines above and below, so with the deflicker weights set an edge in depth came out with a line of values that were neither side's. `punchout_render_test` copies a step in depth with the weights set. Not compared against the game's own scenes here (that takes the disc).
- **A disc read that fails is tried again before the game stops**: a file of the extracted disc that is there but can't be opened, or gives less than it holds (a folder on a network or USB drive that stops answering for a moment), ended the game at once with "short read". It is now tried again for about six seconds, with a line in the log, before the game stops and says why (Mario Kart's retry). A file that isn't there at all still stops the game at once, naming it.

## [0.23.2] - 2026-11-29

### Added

- The launcher supports controller navigation. Use the D-pad or left stick to move and A/Cross to select Play, build options, or updates.

### Fixed
- **Disc folders with any characters on Windows**: `qilin` and the game read their arguments in UTF-8 from the UTF-16 command line (`runtime/include/qilin/command_line.hpp` and `path.hpp`, Toy Commander's), not in the system's code page, so a folder named in Japanese, or with accents the code page lacks, is identified, lifted and played. Every file named from an argument (the disc's `sys` and `files`, `--json`, `-o`, `--plan`), and the game's log, is opened through its Unicode name (`qilin::rt::open_file`). `qilin_command_line_test` runs the real `qilin identify`, `info` and `lift` on a folder with a Japanese and accented name.
- **Saves, settings and the log with any Windows user name**: the data folder is read from `LOCALAPPDATA` (and `PUNCHOUT_SAVE_DIR`) through the wide environment, `_wgetenv`, not in the system's code page, so a user name in Japanese or Cyrillic on an English Windows, or with accents the code page lacks, no longer puts saves in a mangled folder or fails to write them. The NAND's files, the pipeline cache and the settings' temporary file are opened through their Unicode names (`qilin::rt::open_file`, paths kept as `std::filesystem::path` throughout), and every path the log, the settings menu and the save history show is UTF-8 (`qilin::utf8_path`). `qilin_paths_test` sets `PUNCHOUT_SAVE_DIR` to a Japanese and accented folder and writes and reads a file there; `punchout_nand_test`, `punchout_settings_test` and `punchout_save_history_test` now save and load in such a folder.

## [0.23.1] - 2026-11-28

### Fixed
- **The launcher's build cache works when your data folder's path is very long**: past Windows' 260-character limit it used to fail without a word, so every build compiled everything again; a file it can't cache is now noted in build.log (launcher 4).

## [0.23.0] - 2026-11-28

### Added
- **Downloads for Windows, Linux (x86-64 and ARM64, the Raspberry Pi 4 and 5) and macOS (one universal app for Apple silicon and Intel)**, with the players' launcher shared by the QilinRecomp projects (`tools/player-kit/launcher/`, copied unchanged from Toy Commander's, launcher 2): unpack, double-click `Play Punch-Out`, choose the extracted disc's folder (or drop it onto the window), and the first start builds the game from it; after that Play starts it at once. The launcher checks the folder before building, remembers it, keeps a cache of compiled files, builds again only what an update changed, and updates itself from GitHub Releases. Windows bundles llvm-mingw, Linux bundles zig, and the Mac uses Apple's command line tools (the launcher offers Apple's installer) with MoltenVK inside the app. Each release now carries `PunchOutWii--QilinRecomp-X.Y.Z-windows-x64.zip`, `-linux-x86_64.tar.gz`, `-linux-arm64.tar.gz` and `-macos.dmg`, made by three workflows (`player-kit.yml`, `player-kit-linux.yml`, `player-kit-macos.yml`) on every push and attached to the release of a `vX.Y.Z` tag; CI checks each download as a player gets it (`smoke-linux.sh`, `check-macos.sh` on both kinds of Mac).
- **`qilin identify <extracted disc folder> --json`**, the launcher's identify contract (`recomp/src/identify.cpp`): one JSON object saying what the folder is, and exit 0 for the supported build, 3 for another (another game, region or revision, named from `sys/boot.bin` and `disc/header.bin`), 2 for what can't be used (a disc image, `main.dol` alone, the `sys` folder itself, Dolphin's folder of partitions, a folder without the rest of the disc), each with a plain sentence for the player. `qilin lift` also takes `--out` for `-o`.

### Changed
- **The Windows download's file is now named `PunchOutWii--QilinRecomp-X.Y.Z-windows-x64.zip`** (the project's name, as the other downloads), and it is the launcher's: `Play Punch-Out.exe` replaces `Play Punch-Out.bat` and `kit/play.ps1`, and the game is built into `work/`. A new download unzipped over an old folder removes the old `.bat`, `Punch-Out.exe`, `play.ps1`, `ninja.exe` and `kit.ninja`; `work/disc-folder.txt` and the build's Ninja files go too, and the extracted disc's folder it remembered is kept (game.txt's `old_files` and `old_input_file`).
- The player kit's archive is `kit/lib/libpunchout_kit.a` with `kit/build-flags.txt` (was `kit.ninja`), and has Linux (zig) and macOS (universal) builds besides Windows'.
- macOS: the Vulkan instance asks for the loader's portability enumeration only where it is offered, so the game also starts with MoltenVK's own library and no Vulkan loader (the macOS download's app), as Toy Commander's host does.
- README rewritten to the layout shared by the QilinRecomp projects: what works and how to build and play it, without the development history.

### Fixed
- Closing the window no longer ends SDL as a whole: the display quits only the video and gamepad subsystems it started, so the sound output's audio subsystem is still there when it closes (as Toy Commander's host since its 0.12.0).
- Save history, as Toy Commander's: a restore request saved by a Windows editor (a UTF-8 byte-order mark, CR LF) is accepted, one over 1024 bytes is refused, and failures to inspect, list or prune backups are reported instead of passing silently.

## [0.22.0] - 2026-11-23

There is no 0.21.0: the version went from 0.20.0 to 0.22.0 in one step.

### Added
- **Remembered controller assignments and tuning:** optional device identities per player, reserved automatic slots across disconnects, configurable stick/trigger press thresholds with a five-point release margin, pointer dead zone, rumble strength, playback volume and background muting. The default single-player mode still accepts every controller. Indistinguishable devices without serials use connection-instance order.
- **Save history and recovery:** keep five flushed pre-write copies per NAND file outside NAND. Game → Previous saves offers Restore and restart; restoration stages the selected version before pruning, backs up the current save and applies it before guest files open on the next boot. Missing, outside or symlinked backup paths fail explicitly.
- **Fight-timing comparator** (`tools/check/timing_check.py`): compare cue/attack/window intervals from paired capture annotations, video colour probes or audio onsets, with explicit frame tolerances and a JSON report. Missing evidence fails. Offscreen dumps write VI sequence metadata; indexed captures with missing retraces cannot pass. Synthetic fixtures exercise the tool (`docs/timing-validation.md`).
- **Complete runtime compilation in ordinary CI:** `punchout_runtime_check` links every native source against empty generated tables without game data. Linux graphics tests run under Xvfb/Mesa and fail, rather than skip, when that CI graphics setup is missing. Real SDL callback stress, cancellation/donation withdrawal, interrupted saves, restore, timing and launcher regressions are included; scheduler/save/audio tests also run under ASan/UBSan.
- **The Wii Remote's speaker is heard** from the PC's speakers, mixed into the game's sound (`[controls] speaker`, the Controls page's checkbox; on by default). The game encodes the remote's sound itself (4-bit ADPCM, 6,000 samples a second); `speaker.hpp` decodes it as the remote does. `punchout --check-speaker <disc>` runs the game's own encoder on test signals and checks the decoder against it: exact on every block. In the scenes played here (menus, the HOME Button Menu, fights) the game sends the remote only silence, so the speaker may be used rarely; the log says when it isn't silent.
- **A second player** (`[controls] second_player`, the Controls page's "Second player"): a controller becomes a second Wii Remote, for Head-to-Head, with the same pad buttons as the first. Either the second controller to have a button pressed (the first, with the keyboard and mouse, is player one's), or the first controller with player one on the keyboard. The second remote has buttons, rumble and a pointer of its own (its controller's right stick: Head-to-Head's menus ask player two to choose a Mii). A scripted Head-to-Head reached the split-screen fight with both players' punches landing; its frame matches Dolphin's (99.97% of pixels equal, none more than 1 off). Off by default: then every controller is player one's.
- **Mutexes lend priority** as the console's OS does: a thread that waits for a mutex lends its priority to the owner (and on through any mutex the owner waits for), so a thread in between can't hold both up. `punchout_threads_test` has the classic inversion.
- **`-DQILIN_SANITIZE=address,undefined`** builds everything with the sanitizers (GCC, Clang); the game's lifted code only with `QILIN_SANITIZE_LIFTED` (the differential test's lifted code always has them). The tests, the differential test and the render tests pass under both.
- **True colour** (`[display] true_color`, the Display page's checkbox; on in the desktop and low-end presets, off in "original"): every pixel keeps its 24 bits. The game draws parts of a fight (the practice hologram, Little Mac seen through) in the console's 18-bit mode, with dither, and copies the screen to narrower formats for its shadows; off, all of that is as the console has it, banding and dither included. As Dolphin's "Force 24-Bit Color".
- **The EFB's picture is reinterpreted when the game changes its pixel format** between RGB8 and RGBA6 (the console keeps the same 24 bits a pixel and reads them the other way). The practice fight changes it twice a frame; before, the alpha left by an earlier scene could show for a frame as a glow over the whole screen.
- **`punchout --render-dff <file.dff> <out.ppm> [loops]`** draws a frame captured with `PUNCHOUT_DFF` with our renderer and no game running, starting as Dolphin's FIFO player starts, and writes the picture at the console's size: the two renderers' pictures of the same commands then compare pixel for pixel.
- **`tools/check/picture_check.py` compares pixel for pixel**, in the console's colour and in true colour, and has the practice fight among its scenes (`--slow`): it captures headless, draws the log with both renderers at the console's size with the console's copy filter, and fails when more than 0.1% of pixels are over 8 of 255 off. Today no pixel of any scene is. It sets up Dolphin's user folder itself.
- **The log says how much of a frame the game's own code takes** (each 5 s: "the game's threads: 9.8 ms of work a retrace (59% of one), of which waiting for the GPU thread 2.1 ms"): at 100% the game can't keep 60 frames a second whatever the GPU does.
- **`PUNCHOUT_AUDIO=1`** gives a headless or offscreen run its sound (through SDL's dummy driver in tests), and **`PUNCHOUT_DEV_MISSING_FILES=<list file>`** lets a development run with part of the disc go on past a missing file (read as zeros, and listed), to find which files a scene needs.
- **Licence: GPL-3.0** (`LICENSE`; the README's Licence section). The project had none before, which left every right reserved. The Windows download has it in `LICENSES/`.
- **Project licence: MIT** (`LICENSE`), as in the other QilinRecomp projects. The README's new Licence section lists what keeps its own licence (the CC0 symbol list and the fetched libraries) and that the game is Nintendo's.
- **The Controls page's line of shortcut keys mentions F3 (frame times)**, as in Beat the Beat, Grabbed by the Ghoulies and APB.
- **Quit is at the top of the F1 menu**, beside Close, on every page (it was at the bottom of the Game page). Quitting, closing the window, the game leaving and a reset now all save the pipeline cache and the pipelines met since its last save first (they were lost if the program ended within 20 s of meeting them, so the same stutter came back next time).
- **Refresh rates as in Beat the Beat:** fullscreen on a display whose refresh isn't a whole multiple of 60 Hz (75, 144, 165 Hz) switches to the highest mode at the same resolution that is (`[display] match_refresh`, on): a 144 Hz monitor runs at 120 Hz and the game's frames are each shown twice, evenly, instead of a 2-3-2-3 judder, and the game's clock locks to it. **Variable refresh** (`variable_refresh`, off: turn it on for a G-Sync, FreeSync or VRR display with it on in the driver; no program can see that setting): no switch, no locking, the display follows the game's 60 frames a second. Both are in the Display page's new Refresh rate section, which also says what fullscreen chose; the log names the display's mode.
- **Internal resolution: auto** (`internal_scale = auto`, and the desktop preset's choice now): the smallest whole multiple whose 480 picture lines fill the screen's height (3x at 1440p, 5x at 2160p). The GPU's work grows with the square of the multiple: 8x draws 64 times 1x's pixels, 21.6 million a frame, which is most of the 9-11 ms of GPU time at 8x on a GTX 1080 Ti; the menu says so beside the slider.
- **`./punchout.sh`: one command to build and play on Linux, the Raspberry Pi 4 and macOS**, as `Play Punch-Out.bat` on Windows: `--disc <folder>` the first time, then `./punchout.sh` to play and `./punchout.sh update` to pull, rebuild and play. It checks for CMake, GCC 14+ or Clang 19+ and (Debian, Ubuntu, Raspberry Pi OS) SDL3's build packages, says what to install, builds for the machine's own CPU (the new `QILIN_NATIVE` option: `-mcpu=native` on ARM, `-march=native` on x86) and runs as many compiles at once as the memory allows (about 1.5 GB each). The README has the Pi's steps.
- **`tools/check/arm64_build.sh`** cross-builds everything for the Pi 4's Cortex-A72 (`tools/pi/aarch64-cross.cmake`, Debian's `g++-14-aarch64-linux-gnu`), the code lifted from the disc included (the lifter runs under qemu), and runs the unit tests under qemu. The whole game builds and links for ARM64 with warnings as errors.
- **`tools/check/picture_check.py`** compares our picture of a set of scenes with Dolphin's render of the same frame (`tools/check/picture_scenes.json`: a new save's notice, the title screen, the main menu; the VS screen with `--slow`), each from a fresh save or a copy of a given one with scripted input, and fails over a per-scene limit (RMSE, and pixels more than 48 off); `report.html` has them side by side with the difference. Today: 1.4%, 1.9% and 2.9% RMSE, under 0.6% of pixels off.
- **A log file, and crash reports in it:** everything the game prints also goes to `punchout.log` beside the settings (the run before is kept as `punchout.old.log`); on Windows the console closes with the game, so this is what's left to read or send after a problem. A crash the game didn't catch itself (an access violation, an illegal instruction, an exception nothing caught) is reported there with the guest thread's registers and call stack, as a fatal error already was, and every fatal error names the log.
- **A watchdog in the log:** when the game draws no new frame for 10 s while not paused, or the main loop (input, drawing, presenting) stops for 5 s, the log says so, and again when it goes on. It only watches.
- **Where a frame's time goes**, under F3's graph and in the log each 5 s: the game's recording, the main thread's drawing, the GPU's own time (timestamp queries, where the queue has them), waiting to present, and the sound queued.
- **Frame times on screen and in the log:** F3 (or `performance_overlay = true` in `[display]`, or the Display page's checkbox) shows the frame rate, the 1% and 0.1% lows (the frame rate of the slowest 1% and 0.1% of frames over the last 20 s), the worst frame and a graph of the last four seconds, top left. Every 5 s the log has the same numbers, and how late the game's retraces were posted (average, worst, how many over 1 ms and 4 ms). Pauses for the settings menu don't count. `qilin_frame_times_test` checks the maths. F3 can't be bound to a control.
- **`PUNCHOUT_DFF=<file>@<seconds>`** writes the first whole frame after that much game time as a Dolphin FIFO log (registers, the frame's commands, RAM as it starts, and each piece of memory the GPU reads that changed since, where it read it, as Dolphin's recorder does), our own picture of that frame (`<file>.ppm`) and every primitive's place in it (`<file>.prims`), so Dolphin's FIFO player can render the same frame as a reference.
- **`tools/make_pipeline_seed.py`** makes the built-in list of pipelines to compile at start (`punchout/src/pipeline_seed.inc`) from `pipelines.keys` files.
- **`tools/analysis/dff_cut.py`** cuts such a log after any primitive, optionally changing registers just before it, to see Dolphin's picture part way through the frame.
- **`PUNCHOUT_PROBE=x,y`** logs every draw and copy that changes one pixel of the captured frame, with the draw's state; `PUNCHOUT_PROBE_DIR` saves the frame's texture copies; `PUNCHOUT_PROBE_SOLO=<draw>` (with `PUNCHOUT_PROBE_SOLO_MODE`) draws one unblended. With the cuts, this found the main menu's bug below. (`docs/runtime.md`, "Comparing a frame with Dolphin".)

### Changed
- The audio queue and rate/resampler state use SDL's recursive stream lock, shared with the callback; producers are serialised, and large input batches retain only the bounded target instead of allocating the full backlog. Dropped-audio duration is recorded at its original rate.
- Mutex donations are recomputed from live, unsuspended waiters and propagated through owner chains; uncontended unlocks keep their fast path. Cancellation and suspension withdraw obsolete donations.
- The Windows kit rebuild stamp includes its archive, recompiler, plan and flag hashes. Executable updates are staged and keep the previous executable; changed disc selections are committed after successful builds. Source launchers validate complete extractions and respect explicit disc/update choices.
- **Fights need less of the CPU again: single-precision leaf functions are lifted as single precision.** The loops that skin a fight's vertices did every single operation as a double one, rounded and widened back. They now keep their registers as floats and use the host's single arithmetic, with the double code as the path for anything unusual and for callers that pass real doubles (`docs/recompiler-core.md`). No result changes (three million operands checked against the double helpers, and the differential test runs the single versions). In the practice fight on a 2-core test machine: 275-289 frames per 300 retraces before, 293-297 now.
- **The game's thread hands commands to the GPU thread 256 bytes at a time** instead of 32 (a fight's frame is 13,000 bursts, each of which took a lock), still at once whenever the game could wait for the GPU or read its registers; and a frame's vertex buffers are no longer zeroed before they are filled.
- **EFB copies round as the console does:** whole bytes through the copy filter, the intensity weights in integers (a half rounded up), narrower formats keeping their top bits instead of rounding, the half-scale box adding its four pixels and dropping the remainder, a six-bit EFB read as eight bits with the top two repeated. Shadows and glows built from copies were a step lighter or darker in places.
- **Fights need less of the CPU: the locked cache is plain memory.** The game skins every vertex of a fight in the Wii's 16 KB locked cache (`0xE0000000`), and each load and store there went through the slow branch meant for hardware registers (a call and three range checks). Lifted code now reaches it as it reaches RAM; only `0xC0000000`-`0xDFFFFFFF` (the uncached mirrors, the write-gather pipe, the hardware) takes the slow branch. In the practice fight on a 2-core test machine, frames drawn per 300 retraces went from 253-271 to 275-289. `punchout_threads_test` checks the map (locked cache, both mirrors, each access size).
- **`PUNCHOUT_PROFILE` says which thread** each sample was on (the report lists each thread's share and its hottest functions), names functions in libraries, and with `PUNCHOUT_PROFILE_FROM=<seconds of game time>` leaves out everything before one scene. **`--headless` takes `PUNCHOUT_INPUT` and `PUNCHOUT_POINTER`** (it had no input at all), so a scripted run reaches a fight without drawing it.
- **The repository is now Qilin1066/PunchOutWii--QilinRecomp** (renamed by the owner, as were the sister projects: GBTGhoulies--QilinRecomp, ApbArcade--QilinRecomp, and Beat the Beat's, now RhythmHeavenFever--QilinRecomp). Links, the docs and the download's name (`PunchOutWii--QilinRecomp-<version>-windows-x64.zip`, unpacking to `PunchOutWii--QilinRecomp`) follow; GitHub redirects the old addresses. The settings and saves folder is unchanged.
- **F3 says what the display does with the game's frames:** the game draws 60 frames a second, as on the Wii, at every refresh rate, so the counter stays at 60; a faster display shows each frame more than once, each sooner after it's drawn. Under the counter: "display 120 Hz: each frame shown 2 times", or, for a refresh that isn't a multiple of 60 (144 Hz in a window, say), that the frames reach the screen unevenly; fullscreen with `match_refresh` switches to an even mode.
- **Frames are presented just ahead of the display's refresh, every frame alike** (Windows, retraces locked to the display, vsync on, variable refresh off): the game's clock is nudged, by at most 0.2%, so each frame goes to the screen a few ms before a refresh (1 ms plus four times the spread, at least 3 ms) instead of drifting through the refresh period, which brought spells where every frame waited most of a refresh before it was seen. As in Beat the Beat. The log says how far ahead frames went and how many just missed a refresh.
- **Windows: the main loop waits on a high-resolution timer and a wake-up event** instead of a condition variable with 1.5 ms of spin, the drawing thread registers with the system's "Games" scheduling class (MMCSS), and the process opts out of Windows 11's power throttling, which could slow it when the window was covered.
- **Clearing the screen or depth costs the GPU less:** a copy that clears all of colour and depth (or one of them alone, whole) uses the GPU's own clear instead of drawing a rectangle over every pixel, at 8x 21.6 million of them.
- **New effects the first time (a power attack, say) slow the game far less:** a draw whose specialised pipeline isn't ready yet is drawn by the ubershader, which at high internal resolutions is slow; such pipelines now go to the front of the compile queue instead of waiting behind the ones remembered at start, up to 8 compiler threads instead of 4 (a core each kept for the game and drawing), and the built-in seed holds 661 specialised pipelines instead of 335 (adding those met in a play session, fights included), so most are ready, or in the driver's cache, before they're needed.
- **The game's own code takes about a quarter less CPU** (headless, the same 95 s of boot and menus: 6.3 → 4.6 CPU seconds in the lifted code and its helpers):
  - Loads and stores are forced inline (`QILIN_INLINE`), their rare paths (the uncached mirrors, the locked cache, the write-gather pipe, hardware) out of line: in the lifted code's large functions the compiler had been leaving a call behind most of them. The executable grows (here 53 → 70 MB) and the lifted code takes a little longer to compile.
  - Paired-single loads and stores of floats (the usual GQR type) are inline; the quantised types stay out of line.
  - The single-to-double conversion is forced inline.
  - Indirect calls (virtual functions, callbacks) look up their target in a 4,096-entry cache before the binary search over every function; an entry is one 64-bit word, so no thread sees one half-written.
  - The Windows download compiles the game for the PC's own processor (`-march=native`: the Wii's fused multiply-adds become one FMA instruction instead of a call into the C library), and builds it again if the folder moves to a PC with a different processor. `./punchout.sh` already did (QILIN_NATIVE); `Update Punch-Out.bat`'s Visual Studio build now does too (/arch:AVX2 when the CPU has AVX2 and FMA, checked when configuring), with MSVC using the FMA intrinsic. The lifted code is compiled with `-ffp-contract=off` in the download too, so no multiply and add is ever fused that the Wii does separately.
  - `--headless` no longer converts every frame to RGB for nobody to see.
- **Recording a frame takes about half the CPU it did, its vertices 42% fewer bytes, and its triangles no index data** (measured with the new `--bench-record` on two captured main-menu frames: 4.3 → 2.4 ms and 4.0 → 2.0 ms here):
  - A new draw state is copied from the one before and only the parts whose registers changed are redone (the matrices, normal matrices, post-transform matrices, lights, XF registers, or the BP side), instead of 5 KB rebuilt for each of the ~370 states a frame. `PUNCHOUT_CHECK_DECODE=1` also checks each against one built whole.
  - Each attribute's loop is compiled for its way of fetching (inline, 8- or 16-bit index), with the bounds and capture checks hoisted out, and its common formats (float positions and normals, float and signed 16-bit texture coordinates) unrolled.
  - Triangle strips (the game's models are all strips: 2.7 million vertices in 11,400 of them over 30 menu frames, and nothing else but a few quads), triangle lists, lines, line strips and points are drawn as Vulkan draws of the vertices in order, with the topology set per draw (Vulkan 1.3's dynamic topology, within the pipeline's class, so no new pipelines), instead of indices generated, uploaded and fetched: about 1 MB a frame less. Quads and fans keep indices. A new render test checks that a strip's alternate triangles wind as GX's do (with culling on, the whole strip shows or none of it) and that strips and lists cover what they should.
  - The compact vertex layout holds four texture coordinates instead of two (76 bytes instead of 60): the game's models mostly have three, so nearly all of its vertices (88,600 of the main menu's 88,900 a frame) were taking the full 132-byte layout. 11.7 MB of vertices a frame to write, upload and fetch became 6.8 MB.
  - Vertices are decoded an attribute at a time across a primitive's vertices, each loop one format and one way of fetching, instead of a switch per attribute per vertex; float, and signed 16-bit texture coordinates, have their own loops. `PUNCHOUT_CHECK_DECODE=1` checks it against the old decoder byte for byte (the two frames and a run from the title to the fight intro: identical).
  - Writing a register its own value again (the game reloads matrices and BP state that hasn't changed) no longer starts a new draw state.
  - Each texture map remembers its last lookup until its registers change, the texture cache is invalidated, a palette is loaded, an EFB copy is made or the frame ends.
- **Drawing records less per draw:** a draw's textures, viewport, scissor, culling and depth state are only set when they differ from the draw before, texture descriptor sets are found by a hash of a fixed-size key instead of a map of vectors allocated per draw, unused texture slots share one sampler, and the pipeline lookup reuses the last draw's answer while nothing new has been built.
- **No pipeline is ever built mid-frame for a new blend state** where the driver has `VK_EXT_extended_dynamic_state3`'s blend enable, equation and write mask (NVIDIA, AMD, Intel, Mesa's RADV, ANV and lavapipe, among others): blending, the write mask and (with `VK_EXT_extended_dynamic_state2`'s too) the logic op are set per draw, so the ubershader needs only a dozen pipelines (each topology, depth-writing or not, either vertex layout), all built before the first frame, and the specialised ones are shared across blend states (276 to warm up instead of 335). Elsewhere it works as before. `QILIN_NO_DYNAMIC_BLEND=1` turns it off; the log's "drawing with" line says whether it's on. The render tests pass both ways, and frames drawn both ways match.
- **Sound stays at a steady 40 ms of latency:** the sound card's clock and the game's differ by up to a few hundred parts per million, so the queue used to creep up to 150 ms and then drop it all (a skip), or drain to gaps. Now playback runs up to 0.5% faster or slower to hold the queue near 40 ms (far below hearing), a queue that runs dry starts again with 40 ms of silence instead of gap after gap, and only a stall leaving more than 200 ms queued drops sound. The log says how much was queued, the speed, and how often it ran dry or dropped.
- **Frame pacing, for even frames and less latency:**
  - The game's 60 Hz follows the display's own refresh when that is within 0.3 Hz of 60 Hz or of a whole multiple of it (59.94, 120, 119.88, 240 Hz...), checked every second, so its frames land one per refresh (or one per two...) instead of drifting against it and repeating or dropping one every few seconds. Otherwise, and without vsync, it stays a free 60 Hz, which a VRR display follows. The log says which.
  - After a stall of more than a frame the retraces start again from the present instead of firing the missed ones back to back, which ran several game frames at once and then stalled: one hitch, not a stagger.
  - Waits for the next retrace end on time: the OS sleeps until shortly before it and the rest is spent yielding (at most 1.5 ms of a core on Windows, 0.25 ms elsewhere, per retrace). Windows' timer runs at 1 ms (`timeBeginPeriod`) instead of 15.6 ms, which could wake a sleep to a retrace most of a frame late.
  - Thread priorities: the game's threads, the GPU command thread and the main loop above normal, the shader compilers and the cache saver below it (on Linux the background ones are niced; raising needs `CAP_SYS_NICE`), so background work never takes the core a frame is waiting on.
  - With vsync, where the driver has `VK_KHR_present_wait`, each frame waits (50 ms at most) until the one before it is on screen before taking a swapchain image, so at most one frame waits in the queue: up to a frame less input latency than a full FIFO queue. `QILIN_NO_PRESENT_WAIT=1` turns it off.
- **Faster on the CPU, for the Raspberry Pi above all:**
  - Stores to the write-gather pipe (the GPU's command stream; a fight sends about 11 MB every 5 s, four bytes at a time) go straight to it from the store helpers (`rt::g_pipe_write`), not through the hooks, the address checks and the hardware-register table, and a whole word goes into the burst at once.
  - Loads and stores to the uncached mirrors of MEM1 and MEM2 and to the locked cache (where the game does its paired-single work) are plain memory accesses in the helpers' slow branch instead of hook calls. Ordinary RAM accesses are unchanged. On the main menu these paths went from 0.96% to 0.44% of all CPU time (llvmpipe takes most of the rest here).
  - Draw recording decodes vertices straight into the frame's vertex array, in the compact layout when it fits, instead of into a 132-byte temporary that was then copied; triangle indices are written into an array sized once instead of appended a triangle at a time. Main menu: 8.2 ms of recording per frame before, 7.3–7.6 after. The render tests pass on both vertex layouts, and the main menu's frames match apart from its animated background.
- **The ubershader's pipelines are built before the first frame**, the specialised ones by the workers, so even the boot logo's first frame no longer compiles one while drawing.
- **The project is renamed PunchOutWii-QilinRecomp** (it was PunchOutWii-QilinComp), as on GitHub: github.com/Qilin1066/PunchOutWii-QilinRecomp. The README, docs, CMake project (`PunchOutWiiQilinRecomp`), the settings menu's and settings file's text, Vulkan's application name, and the Windows download (`PunchOutWii-QilinRecomp-<version>-windows-x64.zip`, its folder and its workflow) use the new name, and mentions of the sibling projects use theirs: ApbArcade-QilinRecomp, GBTGhoulies-QilinRecomp, BeatTheBeat-QilinRecomp. Unchanged, so nothing saved is lost: the `qilin` tools, the `QILIN_*` options, and the data folder (`qilin/punchout`, with `punchout.ini`); the move from the folder used up to v0.17.0 still looks for its old name. Entries below keep the names of their time.

### Fixed
- The player kit's launcher hashes files with .NET rather than `Get-FileHash`, which is missing when Windows PowerShell inherits a PowerShell 7 module path (started from pwsh, for example), and stopped the launcher. The hashes are the same, so existing builds aren't redone.
- Restoring a save from its history failed on Windows: the restore request file was still open when it was removed, so the restore reported failure and the request stayed (CI's Windows job had been red since 8103309 over it).
- Sample-rate changes no longer invert the SDL-stream/queue lock order against callbacks. Zero-length audio batches are harmless; invalid buffers/rates fail explicitly; audio queue zero-length pulls avoid null pointer operations.
- Cancelled native threads wake and unwind while retaining ownership of their condition variable and CPU state, so reusing the guest address cannot destroy live state. Cancellation releases held mutexes, withdraws donations and invalidates sleep deadlines; stale sleep completions cannot wake replacement threads or later sleeps.
- Focus loss clears physical inputs and stops rumble, including settings-menu shortcuts; short rumble leases expire after stalls. Menu-closing inputs are released before reaching gameplay, and pointer movement is capped after long host stalls.
- NAND operations check read, write, flush, close and length/seek errors. Safe-save failures are latched so a later successful flush cannot commit a partial copy. Backup failure leaves the previous safe save intact. Settings writes flush and close before replacement, reject duplicate keys, accept a UTF-8 BOM and preserve unreadable existing files.
- **Every controller plays the game, not only the first one SDL lists.** A virtual pad (ViGEm) or a wheel's base listed ahead of the real controller left it dead in the game (the F1 menu already read them all). All are opened and their buttons added up; rumble goes to all of them; a controller unplugged is dropped without disturbing the others.
- **An interrupt that arrives while the OS has it masked is held** and delivered when it is unmasked, as the hardware's line stays up, instead of being dropped (none was seen dropped in play).
- A frame with no vertices of one kind passed a null pointer to `memcpy` (found by the sanitizers; harmless in practice).
- **Sound lagging behind the picture in fights.** The sound queue could grow from its 40 ms to 110-200 ms (seen in the owner's log) whenever the sound device or the game stopped for a moment, and then took minutes to play off. The queue is now our own, fed to SDL as the device asks: its length is known exactly, sound over twice the target is dropped at once down to the target (the log says how much), and after a gap nothing plays until the cushion is back. The target follows the device: 40 ms, more where the device takes its sound in large pieces.
- **`PUNCHOUT_DFF` captures:** a log held only one of each TEV colour register and the konstant that shares its address, whichever was written last, so Dolphin drew some frames in one colour (the log now begins with writes for both); and one capture in a few gave Dolphin's player no FIFO at all, which drew black or garbage (the FIFO's addresses were read while the game was building a display list, which points them at the list).
- **Every controller works the F1 menu**, not only the first one SDL lists (which can be a virtual pad or a wheel's base): Dear ImGui's SDL3 backend is set to read them all, as APB's menu now does.
- **CI was red on every platform.** Linux: install the X11/Wayland, sound and input development libraries SDL3 needs to configure (as APB's CI does). Windows: MSVC rejected `[[gnu::noinline, gnu::cold]]` as an unknown attribute (C5030, an error with warnings as errors); `QILIN_COLD_OUTLINE` gives MSVC `__declspec(noinline)` instead, and the recorder's forced-inline helpers use `__forceinline` there; its two compact-layout checks are `if constexpr` (C4127, a constant condition). macOS: `qilin_padtest` failed where there's no Vulkan loader (no MoltenVK on the runners); it now skips there, as `qilin_vktest` does.
- **Saves can't be left half-written:** the game's "safe" save (NANDPrivateSafeOpen/NANDSafeClose) now works as on the Wii: it writes to a copy in the NAND's `/tmp`, flushes it to the disk, and swaps it in with one rename, so a crash or power cut mid-save keeps the previous save whole. A copy left by such a stop is removed at the next start (and the log says so). Before, it wrote the save in place.
- **Stutter while playing, worst at first:** pipelines are no longer compiled on the drawing thread in the middle of a frame. The ubershader's pipelines (one per blend state the game uses) were made there when first needed, about 180 ms each on llvmpipe and a large fraction of a second on a desktop driver the first time; and the pipeline cache was fetched and written to disk there whenever the background compiler caught up. Now every pipeline the game uses is remembered in `pipelines.keys` beside the settings and compiled by worker threads (up to four) as the game starts, ubershader's first; the ones seen while making this build are built in, so a first run has them too; the cache and keys are written by their own thread at most every 20 s and at exit. A pipeline new to every run still compiles where it's needed, and the log says how long it took (`docs/runtime.md`).
- **The write-gather pipe redirected into memory now writes there** (`GXRedirectWriteGatherPipe`), and the main menu and the Mii faces look as on Dolphin: Little Mac lit in the gym with the punching bag behind him and the spotlight on the floor, where he was a dark shape behind dark slabs and streaks; the profile Mii has its eyes and mouth back (only the hair and beard drew). The game streams the spotlight's light cones (360 positions a frame) into a vertex buffer in MEM2 that way. The SDK points the CPU's FIFO at the buffer with an end of 0x04000000; we read that end without bit 26 (the write pointer's wrap flag, but an ordinary bit of the end), took it as 0, and wrote nothing, so the cones drew from whatever the buffer held, the menu's own sprite vertices. The pointer now also wraps only after the block at its end, as on the hardware and in Dolphin, never because it is past the end. A compile-time check covers the step, redirected into MEM1 and MEM2 included. Earlier comparisons with Dolphin had replayed the same broken buffer from our RAM, which is why both looked dark.
- **EFB copies apply the copy filter** (BP 0x53/0x54), as the hardware does for every copy, to textures and to the frame buffer: the line above, the line and the line below, weighted in 8-bit integers over 64 (Dolphin's maths), colour only; the lines are the console's own at any internal resolution, and stop at the copy's rectangle when its command's clamp bits say so. `punchout_render_test` checks an edge blended with deflicker weights (255 191 63 0, exact; a planted bug fails it). The stripes on the main menu's floor were the light cones above, not the filter.
- **A copy's alpha is 255 unless the EFB's pixel format keeps alpha** (RGBA6_Z24), as on the hardware; it passed on stale alpha. A suspect for the Mii faces drawn transparent (being checked).
- **Textures use the game's own LOD bias and anisotropic filtering** (TEXMODE0's bias in 1/32 steps; its 2x/4x anisotropy, which the console has and a floor at a grazing angle relies on; a minimum LOD above the maximum taking the maximum), as Dolphin applies them. The player's anisotropy setting can raise it, never lower it.
- **The vertex position is `invariant`**, so a surface drawn again with the depth test EQUAL lands at exactly the same depth in every pipeline.

## [0.20.0] - 2026-11-19
A Windows download that needs nothing installed, as the APB recomp has.

### Added
- **The Windows download** (`tools/player-kit`, built by `.github/workflows/player-kit.yml` on every push, and attached to a GitHub Release for a version tag): `PunchOut-QilinComp-<version>-windows-x64.zip`, 78 MB. Unpack it and double-click **Play Punch-Out.bat**: the first time it asks for the extracted disc folder (checking it's the supported build), lifts its `main.dol` and compiles it with the bundled compiler (LLVM-MinGW 20261104, the same pinned release as APB's), then starts the game; after that it starts at once. It holds everything but the game's own code, prebuilt: `qilin.exe`, the library plan, and the runtime, renderer, host layer, SDL3, Dear ImGui and volk merged into `libpunchout_kit.a`. Nothing made from the game is distributed.
  - Checked here: the download built from scratch; `play.ps1` (run under PowerShell 7 with a cross compiler) lifted the game, compiled the 35 files and linked `Punch-Out.exe` (50 MB; Windows system DLLs only; 16 MB stack) in 2 min 48 s on 8 cores; a second start is immediate; an update that doesn't change the game's code takes 3 s; a folder without `sys/main.dol`, and a `main.dol` of another build, are refused with the reason. Wine crashes in this sandbox, so the .exe files weren't run here.
- **From the source, double-click:** `Play Punch-Out.bat` (builds the first time, then starts the game) and `Update Punch-Out.bat` (pulls, rebuilds what changed, starts it), through `tools/build-punchout.ps1`, which finds Visual Studio's CMake and Git itself and remembers the disc folder.

### Changed
- `qilin lift` leaves a file whose text is unchanged alone, so a rebuild after an update recompiles only what changed.
- `main.cpp` declares the lifted code's tables itself instead of including the generated `functions.hpp`, so the runtime builds without the lifted code (the download's prebuilt part).
- Fixed for Clang: a missing `<cstdlib>` in `display.cpp` and an unused table in `settings.cpp`.

## [0.19.0] - 2026-11-19
A whole-disc audit: is every byte of the game's code found? (`docs/code-analysis.md`, "The whole-disc audit".)

### Fixed
- **`exit` would have stopped at an unanswered call.** MSL's `stdin`/`stdout`/`stderr` hold `__read_console` and `__close_console`, in the dropped debugger stub; `exit`'s `__close_all` calls the latter through a pointer. They, and the four host-file procedures `fopen` stores, are replaced by what they return with no debugger (an I/O error).
- **Four Balance Board functions were classed as VI's** and not lifted (`80215B90`–`80215FF8`: the weight maths and two WPAD callbacks). Lifted now: 11,672 functions lifted, 1,630 replaced, 185 dropped, 0 stubs.

### Added
- `check_replacements.py --dol` checks function pointers too: every function whose address lifted code builds, and every one a data word points at. 0 unanswered now.
- `qilin coverage --list` lists the dead runs (712 words in 360 runs). An independent scan confirms no branch, data word or built address points at any of them.
- The disc's file table has no other executable (no `.rel`, `.dol`, `.elf`), the DOL has no module linker, and the game never invalidates the instruction cache: `main.dol` is all the code.

## [0.18.1] - 2026-11-19
### Fixed
- **Controllers already connected when the game starts are used.** The display opened a pad only when SDL announced one being added; it now opens the first one at start-up too, and another takes over when it's unplugged. Controller input is taken whichever window has the focus (the console the game was started from often keeps it).
- **The console says what it found:** each controller SDL sees (name, vendor, product, and whether SDL knows its layout), the one being played with, the first button press from it, and disconnections. `PUNCHOUT_INPUT_LOG=1` logs every change of the buttons.
- `qilin_padtest`: a virtual Xbox controller, connected before the window and another later, must reach the game (skips without a display).

## [0.18.0] - 2026-11-19
Enhancement options, with the same settings menu, file and data folder as the other Qilin recomps (BeatTheBeat and APB).

### Added
- **The settings menu** (Dear ImGui, pinned to the commit BeatTheBeat uses): F1 or Esc, or a controller's Back and Start together. It pauses the game (the guest parks at the next retrace and its clock stops) and saves on closing. A hint says how to open it for the first 8 seconds. Pages:
  - **Controls:** set each Wii Remote button by pressing: *Add*, then a key, a pad button or a click. An input on another button moves over (and says so); click one to remove it; *Back to the defaults*. Rumble on or off.
  - **Display:** full screen and which display; the picture's size (whole multiples, fit, fill); smooth or sharp; vsync; the enhancement preset, internal resolution (from the next start) and anisotropic filtering (at once); the graphics device (from the next start). *Look at the picture* hides the menu until a key.
  - **Game:** language, widescreen or 4:3, mono or stereo, as the game reads them from the Wii's settings; about; quit.
- **Picture looks:** plain, or a CRT television (raster lines on the console's lines, adjustable scanlines and phosphor stripes; after APB's shader). The window now draws the picture with a shader pass instead of a copy, so the menu draws over it.
- **Anisotropic filtering** (1-16x, where the GPU has it) for the game's filtered textures.
- **Pad buttons** LB, RB, LT, RT, L3 and R3 can be bound.
- **F11 or Alt+Enter** switch borderless full screen.

### Changed
- **The settings file is `punchout.ini`** with `[display]`, `[controls]` and `[console]` sections and presets (original, low-end, desktop), as BeatTheBeat's. v0.17.0's `settings.ini` is carried over once and kept as `settings.ini.old`.
- **The data folder is `qilin/punchout`** in the per-user application data (Windows: `%LOCALAPPDATA%\qilin\punchout`), as the other recomps'. The old `%APPDATA%\Qilin\PunchOut-QilinComp` (saves, pipeline cache) is moved there on the first run.
- **HOME's key is H**; Escape opens the menu. Escape, F1 and F11 can't be bound.
- The window's vsync can be turned off (mailbox, or immediate where there's no mailbox).

## [0.17.0] - 2026-11-19
The GPU's command stream is decoded and recorded on a thread of its own.

### Changed
- **A GPU thread.** The guest's thread now only queues the write-gather pipe's bursts (still writing the CPU's FIFO in memory, as before); a separate thread decodes them and records the frames, as the console's GPU works beside its CPU. The game's own thread no longer pays the ~13 ms a fight frame that recording costs, so on a machine with cores to spare (the Raspberry Pi 4 has four) the two run in parallel.
  - Draw-done and token interrupts come when the GPU thread reaches those commands, as on the hardware; a guest thread asleep waiting for one is woken then (`wake_idle`), not at the next timer.
  - The queue is 16 KB, about the hardware's lag. With 1 MB the decoder fell whole draws behind and read vertex arrays and matrices the game had already rewritten: fight frames were visibly corrupt. At 16 KB a scripted run from the title to a knockdown in round 1 is clean.
  - `PUNCHOUT_GPU_THREAD=0` decodes on the guest's thread, as before.
  - In this session's 2-core sandbox the software GPU takes the cores, so the frame rate is unchanged here (34-39 frames per 5 s in a fight); the gain needs spare cores.

## [0.16.0] - 2026-11-19
The recorder's CPU time per fight frame halved: 26 ms to 13 ms (on a Xeon core; a Raspberry Pi 4 core is roughly 3x slower).

### Changed
- **A compact vertex layout.** Draws without tangents, binormals or more than two texture coordinates (and none sent before: emboss texgen reads the last) store 60-byte vertices instead of 132, so less to write, upload and fetch. The renderer feeds the attributes they lack from a stride-0 binding of zeros, which is what the shader sees anyway. `PUNCHOUT_FULL_VERTICES=1` forces the full layout; the render test runs both ways (a planted bug in the compact path fails it).
- **Vertex formats are compiled to steps once per primitive**, and indexed arrays resolved to a host pointer and a bound, so a vertex runs only its format's attributes (23% fewer instructions in a decode benchmark).
- **Drawn frames are reused.** A fight frame's vectors hold 10-20 MB; they were allocated fresh each frame and regrown, with page faults and copies. The renderer now hands frames back (`recycle_frame`) and the recorder clears and refills them.
- **`load_single`** keeps the rare denormal case out of line, so the common path inlines into the lifted code.

## [0.15.0] - 2026-11-19
Efficiency for weak hardware: pixel shaders specialised to each draw, and no GPU image churn in fights.

### Added
- **Specialised pixel pipelines.** The ubershader interprets the TEV registers for every pixel, which is what a weak GPU (the Raspberry Pi 4's) can least afford. Each draw's TEV shape (70 words: stage counts, indirect commands, orders, combiners, konst and swap selects, the Z-texture mode, the alpha-test functions; colours stay dynamic) now gets a pipeline with those as specialisation constants, from a build of the same shader per stage count (`kGxFragStages1`-`16`), so the driver folds every decision away and compiles only the stages the draw has.
  - Compiled on a worker thread; the ubershader draws until each is ready, so there's no stutter. The Vulkan pipeline cache goes to `pipelines.bin` in the user folder.
  - Measured on a fight under a software GPU (lavapipe, 2 cores): GPU time per frame 250-307 ms → 126-154 ms, frames per 5 s 16-20 → 31-37. On the no-Mii dialog: 66 → 37 ms.
  - A fight uses about 195 such pipelines. Per-stage-count modules took a pipeline's compile from 14 s to about 2 s on lavapipe (LLVM); GPU drivers are much faster, and they keep them in the cache.
  - `punchout_render_test` runs on both paths with the same expectations (two new ctest entries).
  - `PUNCHOUT_UBERSHADER=1`, `PUNCHOUT_SPECIALIZE_SYNC=1` and `PUNCHOUT_SPECIALIZE_FROM=<seconds>` for comparing them.
- **`PUNCHOUT_PROFILE=<file>`** (Linux): a built-in SIGPROF sampler, for machines without perf or ptrace, and `tools/analysis/profile_report.py` to name the hot functions.

### Fixed
- **GPU images were destroyed and made again every frame in fights.** A fight makes ~75 EFB copies a frame; the spare pool was capped at 64, so each frame's returned images were trimmed and remade (about 9 a frame). The cap now covers the batch being recycled; images unused for two seconds still go. Now 0 a frame.

## [0.14.0] - 2026-11-19
The first fight: from the title screen through profile creation, the main menu and Career to round 1 against Glass Joe, with punches landing. Checked from frame dumps here (software GPU).

### Fixed
- **Display lists built at run time** (GXBeginDisplayList, used for the Mii heads among others) were decoded at once instead of written to memory, so the decoder lost its place right after the "no Mii characters" dialog. The write-gather pipe now writes each 32-byte burst to the CPU's FIFO in memory at the PI's write pointer, as the hardware does, and the decoder sees it only while the command processor is linked to that FIFO (CP control bit 4).
- **The PI's FIFO write pointer** wraps at the end with bit 26 set (GXGetFifoWrap) and keeps bit 28, so FIFOs in MEM2 work.
- **Writing WPAR** (PPCMtwpar) now resets the gather pipe, as the hardware does, so GXFlush's padding stays out of a new display list.
- **CALL_DL** takes a virtual address too: the GPU ignores the top three bits, and GXCallDisplayList passes the caller's pointer.

### Added
- A lost command decoder reports the last primitive's vertex formats and the last CP register writes.
- `PUNCHOUT_POINTER` takes a schedule (`"x,y;x,y@40"`), and `PUNCHOUT_DUMP_EVERY` sets how often frames are dumped; each dump logs its time.

### Changed
- `PUNCHOUT_INPUT` and `PUNCHOUT_POINTER` are timed in game frames (frames handed to VI, over 60), not wall-clock seconds. The game waits for the GPU, so on a slow one the clock drifted against what was on screen.

### Known
- Default Mii faces are drawn without eyes or eyebrows, and one is black. The menus and fights don't depend on them.

## [0.13.9] - 2026-11-19
The renderer's gaps: logic ops, line and point sizes, Z textures and depth copies.

### Added
- **Logic ops:** the GPU's own (GX and Vulkan number them alike), or Dolphin's blending approximation where the GPU has none.
- **Line widths and point sizes** from BP 0x22, scaled with the EFB. One pixel where the GPU can't, logged once.
- **Z textures:** the last texture weighted by type, plus a bias, replacing or adding to depth; fog uses it. Depth is written from a second build of the TEV shader, used only by draws with the Z test after texturing, so every other draw keeps the GPU's early depth test.
- **EFB copies of depth:** Z8, Z8M, Z8L and the rest, the depth's bytes through the copy formats.
- **The optional Vulkan features** `logicOp`, `wideLines` and `largePoints` are enabled where the device has them. Their absence is approximated, not fatal.
- **`punchout_render_test`:** the recorder and renderer end to end from GX register writes, with the frame read back. It has 34 checks covering the above on the GPU's own features and on the fallbacks. Planted bugs fail it.

### Fixed
- **RG8 and GB8 EFB copies** had intensity and alpha swapped (now as Dolphin's hardware-checked conversion has them).
- **Z textures were silently ignored.** Unlike the other gaps, they weren't even logged.

### Changed
- The recorder no longer logs these as "not drawn as the console draws it". The renderer logs only what it has to approximate on the GPU it runs on.
- `tools/build_shaders.py` builds shader variants with defines (`kGxFragDepth`), and the source hash covers the variant list.
- `docs/recompiler-core.md`: the differential test's figures brought up to date (193 instructions, 5,061 cases, FPRs compared).

## [0.13.8] - 2026-11-19
### Added
- **`qilin_fp_check`:** the runtime's floating-point helpers against exact rational arithmetic (`recomp/tests/fp/`). It covers every double and single arithmetic instruction, `round25`, `frsp`, `fctiw`/`fctiwz`, `lfs`/`stfs`, paired-single quantisation, and `fres`/`frsqrte` (with Dolphin's hardware-measured `frsqrte` results). That's 40,000 cases a run, including constructed double-rounding traps, on every CI platform's own FPU. The differential test already checked the floating-point wiring; this checks the arithmetic under it.

### Fixed
- **`fmadds`/`fmsubs` (and the paired-single multiply-adds) could round the wrong way** when the product was below the smallest subnormal and `b` was exactly halfway between two singles. The error-free transformation that keeps the rounding single couldn't see an error that small. Found by the new check.

## [0.13.7] - 2026-11-19
### Fixed
- **`fopen` reached dropped code:** MSL's `fopen`, which the game calls from four places, opens files through MetroTRK's host-file open, which was dropped with the rest of the debugger stub. That function is now replaced (a new override in `identify_libraries.py`, so `plan.tsv` gains a line) by what it does without a debugger: it fails, so `fopen` returns NULL as on a retail Wii.

### Changed
- `check_replacements.py` also reports lifted code that calls dropped code. That's how this was found; there's none left.
- The one suspect in `qilin suspects` (`0x801C95E8`, MetroTRK's exception entry reaching the `lmw r0,0(r3)` invalid form) is confirmed harmless: it's dropped, and only `__start` (replaced) calls it.

## [0.13.6] - 2026-11-19
Every replaced function that lifted code calls directly now has a replacement.

### Added
- **The five that didn't:**
  - `OSTicksToCalendarTime`;
  - the game's four ways out: `OSReturnToMenu`, `OSReturnToDataManager` and `OSShutdownSystem` close the program, and `OSRestart` (Reset) starts it again with the same command line.

  Without them, the game would have stopped the first time the player left through the HOME Button Menu, or when it worked out a date.
- **`tools/analysis/check_replacements.py`** lists any replaced function the lifted code calls that has no replacement, with its callers. It decides each address by the narrowest plan range, as the lifter does.
- **Tests** for dates (leap days, weekdays, before 2000, and `OSGetTime` against the PC's clock), and for the power-off exit and the restart. These are two new `ctest` entries: the restarted program must pass the whole thread test.

### Fixed
- **Dates:** the time base counted from start-up, so every date the game worked out was 1 January 2000. It now starts at the PC's local time counted from 1 January 2000, as the console's does.

## [0.13.5] - 2026-11-19
### Fixed
- **MinGW builds:** MinGW's standard library already defines `NOMINMAX`, so defining it again before `<windows.h>` (in `runtime/src/memory.cpp` and `punchout/src/threads.cpp`) was a warning, which is an error with `QILIN_WERROR`. Both now define it only if it isn't defined.

### Added
- **`tools/check/windows_compile.sh`** compiles the Windows-only code (memory reservation, host threads) and the tests that use it for Windows with MinGW-w64, on Linux. It runs the tests under Wine where Wine works. With a game build's fetched headers, it also checks that every hand-written game and host source compiles for Windows (they all do). This is how the two `<windows.h>` problems above and in v0.13.4 were found without a Windows machine.

## [0.13.4] - 2026-11-19
### Fixed
- **The game didn't compile with MSVC:** `threads.cpp` included `<windows.h>` without `NOMINMAX`, so its `min` and `max` macros broke the file's `std::min` calls. CI now builds that file on Windows (for the thread test), which would have caught it.

## [0.13.3] - 2026-11-19
The renderer stops leaking GPU memory, and does less work a frame.

### Fixed
- **A leak of GPU images:** a texture made and released in the same frame (two EFB copies to one address, three times a frame on the boot screens) was never freed. A frame's releases are now handled after it's drawn. A release of a texture that was never made is fatal.

### Changed
- **GPU images are reused** instead of being created and destroyed every frame. EFB copy targets, uploaded textures and XFB images become spares once their frame's fence passes, and spares unused for two seconds are freed. On the boot screens, nothing is created after start-up.
- **Texture checks are about 5x cheaper:**
  - A faster hash (four lanes, about 2.8x).
  - Each texture is hashed once per frame, or after each invalidation of the GPU's texture cache (BP `0x66`), rather than at every draw.
  - On the save dialog this went from 3 ms a frame to 0.6.
- **The stats line reports drawing:**
  - recording, texture checks and decoding;
  - waits on either side;
  - GPU waits;
  - textures held, spares and images made.

## [0.13.2] - 2026-11-19
The controls can be changed, in a settings file.

### Added
- **`settings.ini`** in the per-user folder, written with the defaults and comments on the first run.
  - It sets each Wii Remote button's inputs: pad buttons, keys by name, or the mouse.
  - It sets the render scale.
  - A mistake stops the game at start-up and names the line or key.
- **`punchout_settings_test`** for the settings file, in `ctest`.

### Changed
- The keyboard is no longer fixed to pad buttons. Each key is bound to a Wii Remote button in the settings, with the same defaults as before.
- The pad's button names moved to `host/include/qilin/host/pad.hpp`.

## [0.13.1] - 2026-11-19
Thread fixes, found by a new test of the thread model that needs no game files.

### Fixed
- **A lost wakeup in `OSWaitCond`:** it released the mutex with a reschedule before sleeping on the condition. A higher-priority thread could take the mutex and signal before anyone was waiting, and the signal was lost. Now releasing and sleeping are one step, as the OS does with its scheduler off.
- **Joining a thread that wakes someone as it ends:** a finishing thread that woke a higher-priority joiner was switched away from and put back as ready, so the joiner found it not finished and waited for ever (a deadlock). A finishing thread now wakes its joiners and mutex waiters without switching.

### Added
- **A test of the thread model** (`punchout_threads_test`, in `ctest`). The real scheduler and interrupt layer run small guest programs written in C++, and the order of events is checked against the OS's rules: preemption, message queues, mutexes and conditions, yield, suspend counts, exit and join, alarms and `OSSleepTicks`. It needs no game files, so CI runs it on every platform.
- **CI checks the shaders:** `punchout/src/shaders.inc` records a hash of the shader sources. `tools/build_shaders.py --check` fails if the sources have changed without regenerating, and it also compiles them where glslang is installed. The check uses a hash, not the SPIR-V bytes, because those differ between glslang versions.

## [0.13.0] - 2026-11-19
The renderer: the game draws, on Vulkan. It shows the strap screen and the save dialog, takes the pointer and A, creates its save and goes on to the intro movie.

### Added
- **The renderer** (`punchout/src/recorder.*`, `texture.*`, `renderer.*`, `gx.hpp`, `shaders/`). The game's thread records; the main thread draws.
  - **Recording:** the decoder hands each primitive to a recorder, which decodes its vertices by the vertex format into one canonical layout and turns quads, strips and fans into index lists. It snapshots the transform, lighting, TEV and pixel state when it changes, decodes textures from guest memory (every GX format, palettes from TMEM) into a cache keyed by address, format, size and a hash of the data, and records EFB copies. A copy to the XFB ends a frame, which goes to the main thread at most two frames ahead.
  - **Drawing:** the EFB is an RGBA8 image and a 32-bit depth buffer at a whole-number scale of 640×528, drawn with dynamic rendering. Pipelines are keyed by blending and primitive type; cull and depth are dynamic state. Copies to textures stay on the GPU and are found again by address. Copies to the XFB become the images VI shows.
  - **Shaders:** a vertex shader does XF's transform, lighting and texture-coordinate generation. One fragment ubershader does TEV: 16 stages, indirect textures, the hardware's rounding, compares, konst and swap tables, the alpha test, dither and fog. A copy shader does the copy formats, halving and gamma. All are GLSL compiled to SPIR-V ahead of time by `tools/build_shaders.py` into a committed header, so nothing compiles at run time and no shader compiler ships. The arithmetic follows Dolphin's documentation; the code is ours.
  - Features the game hasn't been seen to use are logged once when it uses them: line and point widths, logic ops other than copy, EFB depth copies, Z textures, and constant alpha with source-alpha blending.
- **The Wii Remote's pointer:** the sensor bar's two lights as the remote's camera would see them, so KPAD works out the pointer as on hardware. The mouse points over the picture, and its left button is A. The right stick moves the pointer too.
- **Testing aids:**
  - `--offscreen` runs the renderer without a window.
  - `PUNCHOUT_DUMP=dir` saves every 60th frame shown as a PPM.
  - `PUNCHOUT_SCALE` sets the EFB scale.
  - `PUNCHOUT_INPUT="Y@16,Start@20"` presses buttons at given seconds.
  - `PUNCHOUT_POINTER="x,y"` holds the pointer.

### Changed
- VI shows the renderer's XFB image when it has one, and otherwise converts the XFB in guest memory on the CPU, as before.
- Sound runs only with a window.

## [0.12.0] - 2026-11-18
Sound, and the front end running: past audio start-up, the game reaches its menus at 59 frames a second, mixing sound every 3 ms.

### Added
- **Sound** (`punchout/src/dsp.cpp`, `ax.cpp`, `host/audio.*`): AI, AX and DSP are lifted. The runtime emulates the DSP (registers, mailboxes, the level-triggered interrupt, the ROM's task loader, the audio DMA) and runs the AX microcode the game boots at a high level, after Dolphin's documentation of it:
  - command lists, voices (ADPCM, PCM8, PCM16, loops, resampling, envelope, low-pass and biquad filters, ramps);
  - aux buses, the compressor, output.
  - Out through SDL3 at 32 kHz. Polyphase resampling needs the DSP ROM's table as `dsp_coef.bin` in the user folder; without it, linear.
- **The audio interface's registers:** rates, volume, the sample counter.
- **Hardware registers by device** (`hw.cpp`): each device maps its ranges; anything else is fatal.
- **Poll loops** (`recomp/src/idle.*`): loops that wait on memory call the runtime's idle hook on their back edge, where interrupts arrive and an idle wait sleeps. The lifter tells them from scans by dataflow over registers and stack slots, with unit tests.

### Changed
- The OS's interrupt mask functions set the DSP control register's interrupt enables, as the real OS does.
- The five-second stats line reports sound: DMA buffers, command lists, voices, mails.

## [0.11.0] - 2026-11-18
Saves, and the game's frame loop: it shows its boot flow and loads its front end, up to audio.

### Added
- **NAND** (`punchout/src/nand.cpp`): the Wii's flash file system as a folder under the per-user folder (`host/paths.hpp`; `PUNCHOUT_SAVE_DIR` overrides it), with the SDK's paths, current directory, errors, file handles and asynchronous calls.
- **The game's console output:** the debug serial port it writes to becomes `game: ...` log lines.
- Screen-burn dimming calls (`VIResetDimmingCount` and the switch) answer without dimming.

### Fixed
- **The write-gather pipe** now gathers 32-byte bursts, so a command reaches the decoder when the hardware would send it.
- **The pixel engine's interrupts** come after a GPU latency (50 µs), not at once: the game installs its draw-done callback after issuing the command.
- **Library boundaries:**
  - MTX's vector functions at the start of the OS range, and CX's decompression after NAND, are lifted;
  - MetroTRK's `__TRK_write_console`, which MSL calls for every console write, is replaced by nothing;
  - `OSGetConsoleType` was taken for `__write_console`; it is now named and answered as itself.

## [0.10.0] - 2026-11-18
With the extracted disc, the game loads its data, sets up its front end and brings up the Wii Remote, on the button-only controls.

### Added
- **WPAD** (`punchout/src/wpad.cpp`): one sideways Wii Remote on channel 0, buttons only, connected, sampled at 200 Hz, with rumble; the other channels empty; no pointer, no extensions, no Balance Board. Buttons come from the pad or keyboard as the design doc maps them.
- **Pad and keyboard input** in the host layer (SDL gamepads by Xbox names, the left stick as a D-pad), and rumble.
- **`PUNCHOUT_TRACE=1`** logs every call into a replacement with its caller.

### Fixed
- `OSInit` leaves interrupts on, as the real one does: before, nothing queued (a read finishing) ever reached the main thread.
- `OSYieldThread` is a safe point: the game waits for its loader thread by yielding in a loop.
- The WBC/WPAD boundary: WBC's API (`8021636C`–`8021698C`) was on the WPAD side and is now lifted with the rest of WBC.
- Five WPAD names that size matching had one off (they're branches into WUD, and their targets name them).

## [0.9.0] - 2026-11-18
The host platform: a window, Vulkan 1.3, and the guest on threads of its own.

### Added
- **`host/`:** an SDL3 window with a Vulkan 1.3 swapchain, or a headless target. The device check requires dynamic rendering and synchronization2 and names anything missing. Frames are shown letterboxed at the game's aspect.
- **Dependencies fetched by CMake at pinned versions** and built in: SDL 3.4.20, Vulkan-Headers and volk (`vulkan-sdk-1.4.363.0`; the API used stays 1.3). Building needs no Vulkan SDK.
- **`qilin_vktest`:** presents a frame headless and checks it read back; skipped without a Vulkan 1.3 device.
- **`punchout` opens a window:**
  - the main thread handles the window and shows frames, while the guest runs on host threads of its own;
  - VI hands over each retrace's frame buffer, converted from YUV for now;
  - `--headless` runs without a window.

### Changed
- `docs/roadmap-and-design-targets.md` records the GX decision of 0.8.0, the thread model and the platform layer.

## [0.8.0] - 2026-11-18
GX is lifted whole, and the runtime decodes its command stream: the game brings up its graphics and starts loading data.

### Changed
- **GX is lifted** instead of replaced. The engine writes GPU commands straight into the FIFO, so the command stream is the boundary: GX's state tracking and register packing stay exactly as shipped (11,535 functions lifted, 1,759 replaced, 193 dropped, 0 stubs; 85% of the code lifted).

### Added
- **The GPU's front end** (`punchout/src/gpu.cpp`): the CP, PE and PI registers GX uses, the write-gather pipe, and a decoder for the whole command stream (CP, XF and BP loads, indexed loads, display lists, primitives sized from the vertex descriptor and attribute tables), raising the pixel engine's draw-done and token interrupts. An unknown command stops the runtime with the bytes around it.
- **Hardware registers reach the game layer** through `rt::set_mmio`.
- **Interrupt handlers and masks** (`__OSSetInterruptHandler`, `__OSUnmaskInterrupts` …), and the write-gather pipe's address register.

## [0.7.0] - 2026-11-18
The runtime skeleton: the recompiled game builds from your own `main.dol`, boots as `__start` boots it, runs its static constructors and enters `main`, as far as its first graphics call.

### Added
- **The library plan as data** (`data/R7PP01/plan.tsv`, written by `identify_libraries.py --plan-out`), with narrower ranges that lift pure code inside a replaced library: the OS's heap and arena code, `OSReport`, and the EABI's `__init_user`, `__init_cpp` and `exit`.
- **`qilin lift --plan`:** replaced and dropped functions become thunks into the runtime's registry; everything else is lifted: 11,350 functions lifted, 1,944 replaced, 193 dropped, 0 stubs. `--files n` writes a fixed number of files for the build.
- **The guest machine** (`runtime/src/system.cpp`): memory with MEM1, MEM2, the uncached mirrors and the locked cache; the dispatcher; the registry, which refuses a replacement for lifted code and names any replaced function called without one; fatal errors with the guest's call stack.
- **The `punchout` executable** (`punchout/`), built when CMake is given `QILIN_GAME_DOL`. It checks the build, writes the boot information a retail Wii with IOS53 leaves in low memory, and starts the game natively in `__start`'s order.
- **Replacements:**
  - OS start-up, interrupts, caches, the locked cache's DMA, time, memory sizes, reset and power callbacks, error handlers;
  - threads, mutexes, condition variables, message queues and alarms, with one host thread per guest thread and the OS's scheduling rules;
  - interrupts delivered at safe points;
  - DVD from `sys/fst.bin` and `files/`;
  - VI's retrace at 60 Hz;
  - the console settings.
- **`hardware_access.py`** classifies low-memory globals: lifted code reads only the bus clock.
- `docs/runtime.md`.

## [0.6.0] - 2026-11-18
Lifter slice 3: paired singles. 13,392 of 13,487 functions (99.3%) and 99.8% of the instructions are lifted: every function in the libraries we lift. The 95 stubs left are all in code we replace or drop.

### Added
- **Paired singles in the lifter:** every `ps_*` instruction the game uses (arithmetic, multiply-adds, `ps_sum`, `ps_merge`, moves, `ps_sel`, the estimates, compares), each half by the same rules as the scalar single-precision instructions, both halves read before either is written.
- **`psq_l`/`psq_st`** in all their forms, through `psq_load`/`psq_store` in the runtime, which apply the GQR at run time: float, u8, u16, s8 and s16 with signed scales, clamping and truncation on store, `W=1` single-element forms; an invalid GQR type traps. Quantising a NaN to an integer stores 0.
- **Known-answer tests** for the quantisation conversions.
- **The differential test** covers paired singles from random GQRs: 5,061 cases, 323,904 runs, 0 differences.

### Changed
- `dcbz_l` and paired-single record forms are the only paired-single encodings left out; they fail loudly with their own reasons.

## [0.5.0] - 2026-11-18
Lifter slice 2: floating point, bit for bit as Broadway computes it. 12,782 of 13,487 functions (94.8%) and 82.9% of the instructions are now lifted.

### Added
- **Floating point in the lifter:** every FP arithmetic, compare, move, conversion, load and store the game uses, with FPRs as host locals (ps0, and ps1 where single-precision results fill it). `rt::fp` reproduces Broadway: NI mode (the game's OS sets it), NaN selection and the PowerPC default NaN, rounding to single with frC at 25 bits, single multiply-adds rounded once, `fctiw`'s result pattern, the bitwise single conversions of `lfs`/`stfs`, and the `fres`/`frsqrte` tables. The rules and tables are those Dolphin's interpreter records from hardware tests; the code is our own. FPSCR access and FP record forms (only in the replaced OS, or nowhere) stay outside and fail loudly.
- **Known-answer tests** for those primitives, including Dolphin's 57 hardware-derived `frsqrte` results and the `fmadds` case where rounding twice differs from hardware.
- **The differential test** covers floating point: 1,080 more cases from random FPR states (special values, subnormals, single boundaries, singles, raw bits), comparing both halves of every FPR: 4,173 cases, 267,072 runs, 0 differences.

### Changed
- Everything builds with `-ffp-contract=off` (GCC, Clang), so the host compiler never fuses a multiply and an add on its own.
- The `divw` rule recorded in 0.4.0 is now confirmed against Dolphin's `Interpreter_Integer.cpp`.

## [0.4.0] - 2026-11-18
The lifter's first slice: integer code to C++, with every function either lifted or a stub that says why not, all of it compiling and linking, and a differential test against an independent reference interpreter.

### Added
- **`recomp/src/lift.*` and `qilin lift`:** one guest function to one C++ function over the runtime's `Cpu`. Guest registers and CR fields are host locals, synced at calls and returns; branches are `goto`s, jump tables a `switch` that traps on anything else, tail calls and fall-throughs calls; indirect calls go through the runtime's dispatcher. Slice 1 covers the integer instruction set the game uses, all branches, the CR operations, LR, CTR, XER and the GQRs. On the game: 10,917 of 13,487 functions (80.9%), 57.8% of the instructions; 2,455 of the 2,570 stubs wait for floating point.
- **`runtime/`:** `qilin/rt/cpu.hpp` (the guest state; memory access, byte-swapped, with everything from `0xC0000000` up sent to the runtime's hooks) and `qilin_rt`'s `GuestMemory` (the 4 GB guest address space, reserved, committed by range; POSIX and Windows).
- **`qilin_difftest`:** 3,093 generated cases (every slice instruction with random valid encodings, and `bc`/`bclr`/`bcctr` programs over every valid BO), 64 random states each, lifted against `recomp/tests/difftest/ref.cpp`, a reference interpreter written from the manual separately from the lifter. 197,952 runs, 0 differences; planted lifter bugs fail at once. In CI on every configuration.
- **Tests** for the lifter's control flow on the synthetic program (calls, tail calls, the switch, the get-PC idiom, indirect tail calls, falling into the next function, the reasons for a stub).

## [0.3.0] - 2026-11-18
The rest of roadmap step 1's code analysis: where the code touches the hardware, whether it can throw, and how it keeps time (`docs/runtime-analysis.md`).

### Added
- **`tools/analysis/hardware_access.py`:** traces the base of every load, store and cache-block instruction through its function and classifies the address (write-gather pipe, legacy and Hollywood registers, uncached MEM1/MEM2, locked cache), by library. Lifted code touches no register and no mirror; it writes the GX FIFO directly (the engine's mesh drawers, 803 stores in 26 functions; the HOME Button Menu; RFL), so the FIFO decoder is required.
- **Exceptions:** no `__throw`, unwinder or catch matching is linked, and only RFL, MSL and the runtime have exception tables. Nothing can throw; the tables are dead data.
- **Timing:** the engine swaps every retrace (swap mode 1, set in data, never changed), limits frames to 1/50 or 1/60 s by video mode, and drives gameplay with a float time step that pauses and scales. Whether the main loop's step is fixed or measured is left for the first boot to log; the port presents at 60 Hz either way.
- `identify_libraries.py` can be imported (`analyse`, `segment_of`) by the other analysis scripts.

### Removed
- `identify_libraries.py --segments`, which did nothing.

### Changed
- **Input is buttons only:** no motion controls and no Balance Board. The game runs its sideways Wii Remote scheme, mapped onto a modern pad or keyboard (`docs/roadmap-and-design-targets.md`).

## [0.2.0] - 2026-11-18
Every library in `main.dol` found and its range fixed, without a decomp of this game, and the lift / replace / drop boundary decided per library: 84% of the code lifted, 15% replaced, 1% dropped, with every privileged instruction and every unknown word outside the lifted code.

### Added
- **`tools/analysis/identify_libraries.py`:** labels functions from four kinds of evidence (size sequences against the Rhythm Heaven Fever decomp, C++ RTTI, the SDK's version banners, strings that name their library), then cuts the text into one contiguous run per library, placing each boundary by call evidence and reporting how far it could move. `--names-out` writes the 1,988 decomp names matched to PAL addresses (derived from the game: not committed).
- **`third_party/rhf`:** the Rhythm Heaven Fever decomp's `symbols.txt` and `splits.txt` (CC0), copied from BeatTheBeat-QilinComp.
- **`docs/code-analysis.md`:** the 40 ranges with function, instruction, floating-point, paired-single and privileged counts, and the plan for each. New against Beat the Beat: Wwise and its silence plug-in, THP and WBC lifted; `db` and ESP replaced; MetroTRK's `.init` vectors dropped. The SDK is linked in alphabetical order of library, and the seven init functions found both by banner and by size all carry the right decomp name.

## [0.1.0] - 2026-11-18
The start: GBTG-Qilincomp's requirements and scope applied to Punch-Out!! (Europe/Australia, `R7PP01` revision 1), on BeatTheBeat-QilinComp's recompiler core, and the first analysis of the PAL `main.dol`: the decoder agreeing with binutils on every word, 13,487 functions, all 187 jump tables proven, and every word of the code accounted for.

### Added
- **The recompiler core from BeatTheBeat-QilinComp v0.4.0:** the DOL loader, the Broadway decoder and its cross-check against GNU binutils, function discovery and CFG, coverage accounting, the `qilin` CLI (`info`, `insns`, `disasm`, `profile`, `cfg`, `coverage`, `suspects`), the tests and CI (Linux x64 with GCC 14 and Clang 19, Linux ARM64, macOS ARM64 and x64, Windows x64, warnings as errors, plus the decoder sweep).
- **The supported build:** `main.dol` of `R7PP01` revision 1, SHA-256 `6ae3388f…e66137`, from the user's copy.
- **Jump tables Punch-Out!! has**, each proven (`docs/recompiler-core.md`): the bound check placed after the index shift; a table base set at a loop's head after earlier uses of the register; a strength-reduced index in a loop (indexed by a register stepping by 4, checked on one stepping by 1); and for both region rules, no pointer in data into the region but the table's own.
- **Case labels of proven tables are never seeded as functions** from data pointers. A word of binary data in `.rodata` equal to a case label of a 416-case switch had split that switch into 286 false functions.
- **`qilin suspects`** lists the rejected starts' addresses.
- **Tests** for each new rule, with a negative case for each that must stay unproven.
- **Docs:** `docs/roadmap-and-design-targets.md` (the targets applied to this game: reaction timing, Wwise, Next Level Games' engine, motion and Balance Board input), `docs/prior-art.md` (no decomp or symbols for this game; where library names can come from), `docs/naming.md`, `docs/dol-analysis.md` (sections, what's linked in, instruction profile, decoder cross-check, functions, coverage, the 101 unknown words identified), `docs/recompiler-core.md`.

### Fixed
- **Soundness of the switch search:** looking back for a register's definition stepped straight through loop heads, so it could take a `lis` above a loop as the table base even when the loop rewrote the register. Crossing a branch target now requires the definition to be the only one reaching the use. No table in Punch-Out!! changed.
- **`qilin cfg` takes 1.9 s on the game instead of 44 s:** the slow part was the false functions above.
