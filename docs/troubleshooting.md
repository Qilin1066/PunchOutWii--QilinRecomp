# Troubleshooting

What the launcher and the game say when something is wrong, and what helps. The words in quotes are the messages' own, in English; the launcher and the menu show them in your language.

The data folder, with the saves (`nand/`), the settings (`punchout.ini`) and the log, is `%LOCALAPPDATA%\qilin\punchout` on Windows, `~/.local/share/qilin/punchout` on Linux and `~/Library/Application Support/qilin/punchout` on a Mac.

**Open the data folder** on the settings menu's Game page (F1 or Esc in the game) opens it.

## The disc or the build

| Message | What to do |
|---|---|
| "can't be read to its end" | Connect the drive again if it was taken out, or copy the image to this computer's own drive and choose it again. If the copy fails too, make the image again from your disc. |
| "The unpacked disc isn't whole any more" | Choose your disc image again: it is unpacked anew. |
| "The disk is full", "Building the game needs about" | Make room on the drive named, or move the whole download to another one. |
| "This computer ran out of memory" | Close other programs, then **Try again**. |
| "A file of this download is missing", "of this download's files are missing" | An antivirus program may have taken it, or not everything was unpacked. **More**, **Repair this download**, or unpack it again. If you trust the download, have the antivirus leave its folder alone: the game is made on your computer, so no such program has seen it before. |
| "An antivirus has probably taken it" | The same. |
| "This folder is in" (OneDrive and the like) | Move the download somewhere that isn't synchronised. |
| "This folder is on another computer or a network drive" | Move the download to a drive of this computer. |

Anything else: **Build again from scratch** (More) compiles everything anew. If that fails too, send the log it names.

## The game doesn't start

| Message | What to do |
|---|---|
| "no Vulkan loader was found", "The game needs a graphics driver with Vulkan 1.3" | Install the newest driver for the graphics card from its maker. The game needs Vulkan 1.3; without it, it can't be played. |
| "This account may not use the graphics card" (Linux) | Add your account to the groups the message names, then log in again. |
| "Vulkan finds no graphics card here" | The graphics card's driver is missing, and the processor would have to draw. Install the driver. |

A setting that makes the game unplayable: close the game and rename its settings file (`punchout.ini`) in the data folder. It starts with the default settings.

## Picture and speed

- **Slow or uneven:** F3 shows the frame times, and says when the graphics card or the processor is the limit. If it is the graphics card, take the **Low-end preset** on the Display page, or a lower **Internal resolution** (from the next start).
- **Pictures between the game's frames come and go:** they are drawn only as often as the graphics card can, and not at all while a phone or tablet is hot or saves its battery.
- **Uneven on a 75, 90 or 144 Hz screen:** tick **Fullscreen at a multiple of 60 Hz**, or choose **Frame rate: The display's refresh rate**.
- **A press shows late:** **Least delay** on the Display page.
- **The picture is wrong:** press F2 for the **Original** comparison, the console's own picture. If the fault goes, one of the Display page's settings causes it.
- **Too dark, too pale, colours hard to tell apart:** **Colours** on the Display page.

## Sound

- **No sound:** look at **Sound off** and the volume on the Controls page. "sound: no working output device" in the log: the computer has none just now, and the game takes one up when it is there again.
- **Gaps:** a higher **Sound latency** on the Controls page (from the next start).
- **One ear only, or too loud at night:** **Mono**, **Balance** and **Night mode** on the same page.

## Controllers

- **Is it the controller?** **Test the controllers** on the Controls page shows its sticks, triggers and buttons as they arrive, and its battery.
- **The pointer drifts:** raise the **Pointer dead zone**.
- "but this account may not read it" (Linux): install your distribution's `steam-devices` package, then connect the controller again.

## Saves

**Previous saves** on the Game page puts an earlier copy back.

## Reporting a problem

**Copy details for a report** on the Game page puts the version, the graphics card and the changed settings on the clipboard. After an error, **Save crash report** in the launcher packs the logs into one file. F9 in the game captures the next frames for a report. Say where in the game it happened, and whether it happens again there. On Android, **Save troubleshooting log** in the app collects the logs.
