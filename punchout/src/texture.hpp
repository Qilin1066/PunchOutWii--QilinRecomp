// Textures from guest memory (texture.cpp): GX's formats decoded to RGBA8,
// cached by what they were decoded from, and the textures EFB copies make.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "gx.hpp"

namespace punchout::gx {

// BP 0x65: copy `bytes` of palette from guest memory into TMEM.
void load_tlut(uint32_t source, uint32_t tmem_address, uint32_t bytes);

// The texture texture map `map` names in the BP registers `bp`: its id,
// decoded into `frame` if it's new or its memory changed. Width and height
// out. -1 if the map has no address.
int32_t texture_for(const uint32_t* bp, unsigned map, Frame& frame, uint32_t& width, uint32_t& height);

// An EFB copy to a texture at `address` in copy format `format` (Copy::format, for the bytes it
// covers): the id it becomes. Later reads of
// a texture of that size at that address get the copy, until the game
// writes that memory.
int32_t texture_from_copy(uint32_t address, uint32_t width, uint32_t height, uint32_t format, Frame& frame);

// Once per frame: forget what hasn't been used for a while (ten seconds; an EFB copy only once its
// memory has changed as well, as it can't be made again), and past kCacheEntries
// textures or kCacheBytes of them decoded, what was used least recently. Without that bound a
// palette changed every frame (a fade) makes a texture a frame, each kept ten seconds: 600 of them,
// gigabytes for a large one, and an image (one memory allocation) each, where some drivers allow
// 4096 allocations in all.
inline constexpr size_t kCacheEntries = 2048;
inline constexpr size_t kCacheBytes = size_t(512) << 20;
void textures_end_frame(Frame& frame);
// Every texture the renderer had is gone (it was made again after its device was lost): from the
// frame after the one being recorded, each is decoded from the game's memory and handed over again.
// The EFB's copies were only on the GPU and can't be decoded: those kept in the computer's memory
// (keep_copy) are handed over again too; any other stays lost until the game copies again (until
// then a texture there is read from memory, which a copy never reached here).
// Frames recorded with the textures of before (Frame::textures_age other than textures_age()) can't
// be drawn: main.cpp drops them. Any thread.
void textures_lost();
uint32_t textures_age();
// A copy of the EFB the game made once and goes on showing (a Mii's face, made as a scene loads), read
// back by the renderer once it has lasted a while: w * h * 4 bytes. Kept until copy_gone (the renderer
// was told that the copy is released), up to `most` bytes of them together, no more than a quarter of
// that each. The drawing thread.
inline constexpr size_t kKeptBytes = size_t(64) << 20;
void keep_copy(int32_t id, uint32_t w, uint32_t h, std::vector<uint8_t> rgba, size_t most = kKeptBytes);
void copy_gone(int32_t id);
// A new frame is being recorded: it brings the kept copies, the first after textures_lost.
void textures_begin_frame(Frame& frame);
// BP 0x66: the GPU's texture cache was invalidated (texture data may have changed).
void textures_invalidated();

// ---- texture memory watched for writes (texture.cpp; Billy Hatcher's)
//
// Whether a texture's bytes changed was answered by hashing them again after every cache
// invalidation and every frame: a fight's frame re-read 5.4 MB of textures, most of them loaded
// once with the fight. Instead the pages a hash read are write-protected; the first write to such
// a page afterwards faults, and the fault handler marks the page written and lets the write go on.
// A texture is hashed again only when a page under it was written since. MEM1 and MEM2 are each a
// watch. PUNCHOUT_TEXTURE_WATCH=0 (or a platform where protection can't be used: then the log says
// so once) hashes as before.
//
// Nothing may write guest memory through the kernel (a read() or ReadFile into it): a protected
// page there fails the call instead of faulting. Host code reads into its own buffers and copies
// (rt::read_file_to_guest).
class PageWatch {
public:
    // Watch [base, base + bytes), host memory whole pages of which are this watch's alone (base and
    // bytes multiples of page_size()). False, and nothing done, where protection can't be used.
    bool start(uint8_t* base, size_t bytes);
    void stop();  // every page writable again, the handler no longer looks here
    bool on() const { return base_ != nullptr; }
    // Protect the pages under [p, p + bytes) (inside the region); the mark to give written_since.
    // Read the bytes after this: what is written once it returns is seen. The pages it protects
    // are a run: a write to one of them marks every one of them still protected written (and
    // makes them writable), so one fault covers a texture the CPU rewrites whole.
    uint64_t protect(const uint8_t* p, size_t bytes);
    // Whether a page under [p, p + bytes) was written since protect returned `mark`.
    bool written_since(const uint8_t* p, size_t bytes, uint64_t mark) const;
    // Whether [p, p + bytes) is inside the region.
    bool covers(const uint8_t* p, size_t bytes) const { return base_ && p >= base_ && size_t(p - base_) + bytes <= pages_ * page_; }
    uint64_t faults() const { return faults_.load(std::memory_order_relaxed); }
    // One more for each write seen, before the write lands: while it stands still, whatever wasn't
    // written since some mark still isn't. (Read it before asking written_since.)
    uint64_t writes_seen() const { return seen_.load(std::memory_order_acquire); }
    static size_t page_size();
    // The fault handler's part: the write at `address` is to a page this watch protected (now
    // marked written and writable again: the write can be retried), or not.
    bool fault(const void* address);

private:
    uint8_t* base_ = nullptr;
    size_t pages_ = 0, page_ = 0;
    std::unique_ptr<std::atomic<uint64_t>[]> written_;  // each page's last write (a tick of ticks_), 0 none
    std::unique_ptr<std::atomic<uint8_t>[]> protected_;
    struct Run {
        uint32_t first, last;  // the pages the protect() call that protected a page covered (under lock_)
    };
    std::unique_ptr<Run[]> run_;
    void take_lock();
    std::atomic<uint64_t> ticks_{1}, faults_{0}, seen_{0};
    mutable std::atomic_flag lock_ = ATOMIC_FLAG_INIT;  // (a spin lock: the handler may take it, as signal handlers may)
};
// Whether the texture cache watches guest memory (started at its first use; tests).
bool texture_watch_on();
// Writes the texture cache's watches have seen (faults taken), for the log.
uint64_t texture_watch_faults();
// The same watches for what else is read from guest memory (the recorder's kept runs), where
// texture_watch_on(): PageWatch's calls for bytes inside MEM1 or MEM2.
uint64_t watch_guest(const uint8_t* p, size_t bytes);
bool guest_written_since(const uint8_t* p, size_t bytes, uint64_t mark);
uint64_t guest_writes_seen();

// GX's texture formats and their sizes in memory.
uint32_t texture_bytes(unsigned format, uint32_t width, uint32_t height);
// Decode one level (tests): RGBA8 out, width * height * 4 bytes.
void decode_texture(unsigned format, const uint8_t* src, uint32_t width, uint32_t height, const uint8_t* tlut,
                    unsigned tlut_format, uint8_t* out);

// ---- texture packs: textures dumped to PNG files, and PNG files drawn in their place (texture.cpp)
//
// A texture is known by what the game gave the GPU for it, not where: a hash of its bytes in guest
// memory (every mip level the sampler reaches), its format, size and level count, and for the
// palette formats (C4, C8, C14X2) a second hash of the palette's colours and format, so one
// picture under two palettes is two textures. Its file is <hash>_<format>_<width>x<height>.png,
// with _<palette hash> before .png for a palette format: 1a2b3c4d5e6f7a8b_CMPR_128x64.png,
// 0123456789abcdef_C8_64x64_fedcba9876543210.png. The hashes are a file format: the same bytes
// give the same name on every system and in every version (pack_id must never change).
//
// Dumping saves each texture decoded, once a run, as RGBA8 (its first level), to the dump folder;
// a file already there is kept. A place in memory whose texture changes three times running within
// half a second of the last (a movie's frame, an animation the CPU writes) is not dumped again until
// it rests. Loading: every PNG so named in the load folder, or in folders inside it, is drawn in that
// texture's place, at any size; its mip levels are made (2x2 averages) as many as the original has,
// plus one for each doubling of its size, and the draw's LOD range moves by those (Texture::lod_shift),
// so the same distances pick the same detail. The files are read, written and given their levels on
// a thread of their own: the game's thread never waits for the disk (the original is drawn until its
// replacement is ready, a frame or two). Textures are hashed for this only while there is something
// to dump or replace, and then only when one is decoded (new, or its memory written), never per frame.
struct PackId {
    uint64_t texture = 0;  // the bytes, format, size and levels
    uint64_t palette = 0;  // the palette's colours and format (the palette formats only)
    // A file named with $ in the palette hash's place (<hash>_C8_64x64_$.png, as Dolphin's packs
    // write it): the picture under any palette it's drawn with, unless one has a file of its own.
    bool any_palette = false;
    bool operator==(const PackId&) const = default;
};
// `palette`: the palette's entries, 2 bytes each (null for the other formats).
PackId pack_id(unsigned format, uint32_t width, uint32_t height, uint32_t levels, const uint8_t* data, size_t bytes,
               const uint8_t* palette, size_t palette_bytes, unsigned palette_format);
std::string pack_name(const PackId& id, unsigned format, uint32_t width, uint32_t height);
// A file name made by pack_name (any case): its identity. False for any other name. A mip level's
// file, <name>_mip<n>.png (n from 1), gives its level in `level` (0 for the texture's own file); a
// caller without `level` takes only the texture's own.
bool parse_pack_name(std::string_view file_name, PackId& id, unsigned* level = nullptr);
// The file name of mip level `level` (from 1) of a texture: pack_name's with _mip<level> before .png.
std::string pack_mip_name(const PackId& id, unsigned format, uint32_t width, uint32_t height, unsigned level);
// GX's name for a texture format (I4 ... CMPR); "F<n>" for one that isn't.
std::string texture_format_name(unsigned format);
// The folders, empty for off (any thread; the game's thread takes them at its next frame's end, after
// the load folder has been read: every texture is then decoded again). The same ones again read the
// load folder again, and only the textures whose file is new, edited (its time or size) or gone are
// decoded again: a pack is changed while the game runs (the menu's Reload).
//
// Options (any thread, read at the next set_texture_packs): `dump_mips`, each mip level after the
// first dumped as well (pack_mip_name), and a pack's own levels so named are drawn in place of made
// ones in either case; `preload`, every replacement read into memory when the load folder is read
// (up to kPreloadBytes), and then put in its texture's place at the decode that first wants it,
// rather than a frame or two after.
void set_texture_packs(const std::filesystem::path& load, const std::filesystem::path& dump);
void set_texture_pack_options(bool dump_mips, bool preload);
inline constexpr size_t kPreloadBytes = size_t(1) << 30;
// The largest texture the GPU takes, each way (the renderer's, from its limits; 0: no limit). A
// replacement larger (16384 pixels where the GPU takes 4096) is halved until it fits, as its levels
// would be, where making it would have failed.
void set_largest_texture(uint32_t pixels);
// Until the packs' thread has nothing left to do (tests).
void wait_texture_packs();
// Since start-up, for the log.
struct PackStats {
    uint64_t files = 0;     // replacements in the load folder now
    uint64_t hashed = 0;    // textures hashed for their identity, and the time that took
    uint64_t hash_ns = 0;
    uint64_t replaced = 0;  // textures drawn as a replacement
    uint64_t dumped = 0;    // files written to the dump folder
    uint64_t kept = 0;      // ... found there already
    uint64_t skipped = 0;   // not dumped: their place in memory changes too often
    uint64_t dropped = 0;   // not dumped: the writer was 64 MB behind
};
PackStats texture_pack_stats();

}  // namespace punchout::gx
