# The game's details for the packaging scripts (sourced), as Toy Commander's
# games.sh. Everything game-specific in a download comes from here: the
# README templates' @NAME@ places (fill) and kit/game.txt (write_game_txt),
# which is all the launcher knows about the game
# (tools/player-kit/launcher/ADOPTING.md).
game=punchout
REPO="Qilin1066/PunchOutWii--QilinRecomp"
TITLE="Punch-Out"; PACKAGE="PunchOutWii--QilinRecomp"; EXE="Punch-Out.exe"; BOOT="main.dol"
# BUILD_TITLE, PRODUCT and DISC_VERSION name the supported build (identify --build checks it).
# identify also takes another region's disc of the game (the USA's R7PE01) once it has a library
# plan of its own (data/<ID>_<revision>/plan.tsv); until then it is named as recognised, not yet
# supported. step.1's --plans picks each build's own plan from kit/plans.
BUILD_TITLE="Punch-Out!! (Europe, Australia)"; PRODUCT="R7PP01"; DISC_VERSION="1"
RELEASE="the Europe/Australia release, disc R7PP01, revision 1"
STUDIO="Next Level Games / Nintendo, Wii, 2009"
# The oldest macOS and iOS the downloads are for, as the README names them: what the app says to
# Finder, and what check-macos.sh holds every part of it to. (The parts themselves are built for
# older ones, CMakeLists.txt; Apple's command line tools the game is compiled with need 14.5.)
MACOS_MINIMUM=14.5
IOS_MINIMUM=16.0
# The game's full name, for the READMEs' prose; TITLE (the launcher's "Play
# Punch-Out", the app, the menu entry) is the first downloads' "Play Punch-Out",
# whose .bat the launcher then removes from an old folder (tidy.cpp).
FULL_TITLE="Punch-Out!!"
# Fills a template's @NAME@ places with the game's details.
fill() (
    export FILL_GAME="$game"
    export FILL_FULL_TITLE="$FULL_TITLE"
    export FILL_TITLE="$TITLE"
    export FILL_PACKAGE="$PACKAGE"
    export FILL_EXE="$EXE"
    export FILL_BOOT="$BOOT"
    export FILL_BUILD_TITLE="$BUILD_TITLE"
    export FILL_RELEASE="$RELEASE"
    export FILL_STUDIO="$STUDIO"
    awk '
        function subst(line,   out, i, rest, j, name) {
            out = ""
            while ((i = index(line, "@")) > 0) {
                rest = substr(line, i + 1)
                j = index(rest, "@")
                if (j == 0) break
                name = substr(rest, 1, j - 1)
                if (name ~ /^[A-Z][A-Z0-9_]*$/ && ("FILL_" name) in ENVIRON) {
                    out = out substr(line, 1, i - 1) ENVIRON["FILL_" name]
                    line = substr(rest, j + 1)
                } else {
                    out = out substr(line, 1, i)
                    line = rest
                }
            }
            return out line
        }
        { print subst($0) }
    ' "$1"
)
# Writes kit/game.txt, one name=value a line:
#   write_game_txt <file> <exe> <compiler> [<compiler_args>]
# with Windows line ends where GAME_TXT_CRLF=1. Every key is written, the
# launcher's defaults too, so the file says the whole story: the game's
# names, the data it builds from (an extracted disc's folder; `build` is
# recomp/src/dol.cpp's known build's title, which `qilin identify --build`
# checks), how it is recompiled (one step: qilin lift of sys/main.dol with
# its build's own library plan, --plans kit/plans/<ID>[_<rev>].tsv, into 32 files, as CMakeLists.txt's punchout target),
# what a compile needs, how the game starts (punchout <folder>), and where
# releases are published (tags vX.Y.Z).
#
# compile_memory_mb: measured, not guessed. The largest of the 32 files
# qilin lift writes from the supported main.dol (lifted_003.cpp, 5.0 MB of
# C++) peaked at 750 MB of working set compiled with the kit's cxxflags and
# -march=native by zig 0.17.1's clang 22 on Windows x86-64 (2026-11-28; the
# next largest, 4.8 MB, at 690 MB). 1200 leaves about 60% for the other
# compilers (llvm-mingw's, Apple's), ARM64 and a larger file after a lifter
# change. The whole lift's output (gen/) is 64 MB.
write_game_txt() {
    {
        printf 'game=%s\ntitle=%s\nexe=%s\nboot=%s\n' "$game" "$TITLE" "$2" "$BOOT"
        printf 'build=%s\nproduct=%s\ndisc_version=%s\nrelease=%s\n' "$BUILD_TITLE" "$PRODUCT" "$DISC_VERSION" "$RELEASE"
        printf 'package=%s\nrepo=%s\nrelease_tag_prefix=v\nrelease_asset_prefix=%s-\n' "$PACKAGE" "$REPO" "$PACKAGE"
        printf 'input=folder\ninput_noun=disc\ndolphin_images=wbfs;iso;rvz;wia;gcz;ciso\nnative_images=rvz;wia\n'
        printf 'input_hint=Choose your disc image (.wbfs, .iso, .rvz, .wia, .gcz or .ciso), or the folder you extracted the disc into (the one holding sys and either files or root, or the DATA folder inside it), or sys/main.dol inside the extracted disc. Nothing is uploaded: an .rvz or .wia image is read by this download, the others by Dolphin\x27s disc tool, which it downloads once from dolphin-emu.org.\n'
        # The disc's sys folder or its main.dol, chosen or dropped, stands for the disc's folder (the launcher
        # refused them: "That's a file, not a folder"); ADOPTING.md's input_inside.
        printf 'input_inside=sys/main.dol\n'
        printf 'identify={qilin} identify {input} --json --build {game:build}\n'
        printf 'step.1={qilin} lift {input}/sys/main.dol -o {gen} --plans {kit}/plans --files 32\n'
        printf 'compile_memory_mb=1200\nbuild_space_mb=2048\ncache_mb=2048\nrun_args={input}\n'
        # "Save crash report" once the game stopped with an error, with its newest F9 capture (its data folder's).
        printf 'crash_report=1\ncrash_captures=captures\n'
        # What the downloads before the launcher (Play Punch-Out.bat and
        # kit/play.ps1, up to 0.22.0) left, and where play.ps1 remembered
        # the disc folder: removed, and the folder taken over (launcher 2).
        printf 'old_files=Play Punch-Out.bat;kit/play.ps1;kit/ninja.exe;kit/kit.ninja;work/build.ninja;work/.ninja_log;work/.ninja_deps;work/disc-folder.txt.tmp;Punch-Out.exe.new;Punch-Out.exe.previous\n'
        printf 'old_input_file=work/disc-folder.txt\n'
        printf 'compiler=%s\n' "$3"
        if [ -n "${4:-}" ]; then printf 'compiler_args=%s\n' "$4"; fi
    } | if [ "${GAME_TXT_CRLF:-0}" = 1 ]; then sed 's/$/\r/'; else cat; fi > "$1"
}
