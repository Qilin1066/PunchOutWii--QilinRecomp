// `qilin extract <image> --out <folder>`: a disc image unpacked into the
// folder layout Dolphin's "Extract Entire Disc" writes for the game's
// partition (sys/boot.bin, bi2.bin, apploader.img, main.dol, fst.bin;
// files/...), which is what `qilin identify`, the lift and the game read. The
// launcher runs it for an image the player chooses (tools/player-kit/launcher,
// ADOPTING.md: extract_disc_images).
//
// Read here, with no key: RVZ and WIA images (compressed_disc.hpp), which
// keep a Wii disc's partitions decrypted, and GameCube discs as ISO, GCM, GCZ,
// WIA or RVZ. A Wii disc as an ISO, WBFS, CISO or GCZ image is encrypted:
// that is exit code 4, "needs Dolphin", and the launcher has Dolphin's disc
// tool unpack it instead.
//
// For a Wii disc it writes, as Dolphin does, disc/header.bin and
// disc/region.bin (the disc's own header, whose revision `identify` reads)
// and the partition's ticket.bin, tmd.bin, cert.bin and h3.bin: all of them
// stored unencrypted on the disc.
//
// Nothing is written until the image is known to be readable (its header,
// the game's boot.bin, apploader, main.dol and file system table read and
// checked); then everything goes into a hidden folder beside `out`, renamed
// to `out` once complete. A failure leaves no folder behind. `out` must not
// exist, or be an empty folder.
#pragma once

#include <filesystem>
#include <string>

namespace qilin {

struct Extracted {
    int code = 2;         // 0 extracted, 4 needs Dolphin (an encrypted Wii image), 2 any other failure
    std::string message;  // one line, for the player and the launcher's log
};

Extracted extract_image(const std::filesystem::path& image, const std::filesystem::path& out);

}  // namespace qilin
