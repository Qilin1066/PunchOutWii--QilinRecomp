# The licences every download carries (sourced by package.sh,
# package-linux.sh and package-macos.sh, which add their compiler's or
# MoltenVK's): project_licenses <LICENSES folder>, with $root (the source),
# $build (the build folder) and $PACKAGE set; crlf=1 gives the project's own
# texts Windows line ends.
#   <PACKAGE>/LICENSE.txt      this project (all rights reserved: no licence granted)
#   rhf-decomp/                third_party/rhf (CC0 1.0): its symbols named the
#                              libraries in kit/plan.tsv's ranges
#   SDL3/, Dear ImGui/, Vulkan-Headers/, volk/
#                              what the launcher and the game's runtime are built with
#   SMAA/, FidelityFX-FSR/     compiled in: SMAA's tables and shaders, FSR 1's shaders and constants
#   FidelityFX-FSR3/           compiled in: FSR 3's passes (third_party/fsr3, AMD FidelityFX SDK v2.4.0)
#   libchdr/                   compiled into kit/qilin: the decompressors that
#                              read .rvz and .wia images (libchdr's, the LZMA
#                              SDK's, miniz's and zstd's licences)
project_licenses() {
    lic=$1
    to_text() { if [ "${crlf:-0}" = 1 ]; then sed 's/$/\r/' "$1"; else cat "$1"; fi; }
    mkdir -p "$lic/$PACKAGE" "$lic/rhf-decomp" "$lic/SDL3" "$lic/Dear ImGui" "$lic/Vulkan-Headers" "$lic/volk" "$lic/libchdr" \
             "$lic/SMAA" "$lic/FidelityFX-FSR" "$lic/FidelityFX-FSR3"
    to_text "$root/LICENSE" > "$lic/$PACKAGE/LICENSE.txt"  # (all rights reserved)
    to_text "$root/third_party/rhf/LICENSE" > "$lic/rhf-decomp/LICENSE.txt"  # CC0 1.0
    {
        echo "kit/plan.tsv (and kit/plans/, each build's), the plan of which parts of main.dol are recompiled and which"
        echo "are replaced, names the libraries in its ranges. They were found with the"
        echo "symbols and splits of the Rhythm Heaven Fever decompilation"
        echo "(https://github.com/conhlee/rhf, commit 02b140c9e7007e2a4ddd61c80ac3f2eb35251ed7),"
        echo "which the project keeps in third_party/rhf under CC0 1.0: LICENSE.txt here."
    } > "$lic/rhf-decomp/README.txt.tmp"
    to_text "$lic/rhf-decomp/README.txt.tmp" > "$lic/rhf-decomp/README.txt"
    rm "$lic/rhf-decomp/README.txt.tmp"
    cp "$build/_deps/sdl3-src/LICENSE.txt" "$lic/SDL3/"
    imgui=$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_IMGUI:PATH=//p' "$build/CMakeCache.txt")
    [ -n "$imgui" ] || imgui="$build/_deps/imgui-src"
    cp "$imgui/LICENSE.txt" "$lic/Dear ImGui/"
    cp "$build/_deps/vulkanheaders-src/LICENSE.md" "$lic/Vulkan-Headers/" 2>/dev/null || cp "$build/_deps/vulkanheaders-src/LICENSE"* "$lic/Vulkan-Headers/"
    cp -R "$build/_deps/vulkanheaders-src/LICENSES" "$lic/Vulkan-Headers/"  # (the texts: LICENSE.md only names them)
    cp "$build/_deps/volk-src/LICENSE.md" "$lic/volk/"
    cp "$build/_deps/qilin_post/smaa/LICENSE.txt" "$lic/SMAA/"
    cp "$build/_deps/qilin_post/fsr1/license.txt" "$lic/FidelityFX-FSR/"
    to_text "$root/third_party/fsr3/LICENSE.txt" > "$lic/FidelityFX-FSR3/LICENSE.txt"  # MIT
    # libchdr's bundled decompressors (RVZ and WIA images, qilin extract: recomp/src/compressed_disc.cpp):
    # libchdr's licence, the LZMA SDK's, miniz's (from miniz.c) and zstd's (downloaded by CMake: libchdr lacks it).
    chdr=$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_LIBCHDR:PATH=//p' "$build/CMakeCache.txt")
    [ -n "$chdr" ] || chdr="$build/_deps/libchdr-src"
    cp "$chdr/LICENSE.txt" "$lic/libchdr/LICENSE.txt"
    cp "$chdr"/deps/lzma-*/LICENSE "$lic/libchdr/LZMA-LICENSE.txt"
    sed -n '/This is free and unencumbered/,/unlicense.org/p' "$chdr"/deps/miniz-*/miniz.c > "$lic/libchdr/miniz-LICENSE.txt"
    cp "$build/_deps/zstd-LICENSE.txt" "$lic/libchdr/zstd-LICENSE.txt"
    mkdir -p "$lic/bzip2"
    cp "$build/_deps/bzip2-LICENSE.txt" "$lic/bzip2/LICENSE.txt"
    for f in "$lic/$PACKAGE/LICENSE.txt" "$lic/rhf-decomp/LICENSE.txt" "$lic/SDL3/LICENSE.txt" "$lic/Dear ImGui/LICENSE.txt" "$lic/volk/LICENSE.md" \
             "$lic/SMAA/LICENSE.txt" "$lic/FidelityFX-FSR/license.txt" "$lic/FidelityFX-FSR3/LICENSE.txt" \
             "$lic/libchdr/LICENSE.txt" "$lic/libchdr/LZMA-LICENSE.txt" "$lic/libchdr/miniz-LICENSE.txt" "$lic/libchdr/zstd-LICENSE.txt" "$lic/bzip2/LICENSE.txt"; do
        [ -s "$f" ] || { echo "no licence text: $f" >&2; exit 1; }
    done
}
