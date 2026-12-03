// GX's position-matrix loader, natively (Mario Kart's mtxtag.cpp): the same
// bytes to the write-gather pipe as the original, and for the recorder who is
// loading and under which camera, so a matrix can be found again in the next
// frame and pictures drawn between the two (interp.hpp).
//
//   GXLoadPosMtxImm(Mtx m, u32 id)   801F5AF4, 0x50 bytes, 11 callers
//     stb 0x10; stw (id * 4) | 0x000B0000; then six psq_l/psq_st pairs of m
//     through GQR0 (floats as they are). A leaf.
//
// What the original leaves in r0, r4, r5 and f0-f5 (and their paired halves)
// is not reproduced: they are volatile and no caller reads them after the call
// (read at each of the eleven call sites). The paired-single copy would quieten
// a signalling NaN where this copies the bits; a matrix holds none.
//
// The game's own loads all come from Next Level Games' renderer (read from its
// code; no symbols):
//
//   801C0090  draws one item of a model: the item in r31, its world matrix's
//             address at item+24 (cached: the view times it is worked out
//             again only when it changes), the view at 803AAC50 (the
//             renderer's current camera: a 4x4 the camera's function writes,
//             rows as vectors, which 801BFE84 turns into GX's 3x4 by
//             transposing), the product loaded into slot 0. One load per item.
//             The world matrix's address doesn't tell one object from another:
//             seen in a fight, every animated item's is at a new address each
//             frame (43 loads a frame never paired). So these pair by their
//             order, the n-th load of the site with the n-th, as Mario Kart's
//             sites without an id do (a frame with another count draws them as
//             it has them; the jump rule catches any two that swap places).
//             PUNCHOUT_INTERP_LOG also logs how many items (r31) were in the
//             frame before, for judging the item as an id instead.
//   801BEC9C  a list of matrices (r3, 48 bytes each, walked in r28), each
//             times the view (r5, turned into GX's 3x4 at r1+104 in its frame)
//             into the slots one by one: a skinned model's bones.
//   801BEC24  one matrix into all nine slots.
//
// The rest (the 2D set-up at 801BF0C4, the HOME Button Menu, the Mii library)
// are left untagged: their draws are never blended. Pictures between frames are
// offered only with this replacement in the build (interp::supported()).
#include <atomic>
#include <bit>
#include <cstdint>
#include <span>

#include <cstdlib>
#include <unordered_set>

#include "gpu.hpp"
#include "interp.hpp"
#include "video.hpp"
#include "qilin/rt/system.hpp"

namespace punchout::mtxtag {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint32_t kView = 0x803AAC50u;  // the renderer's current view, a 4x4 with rows as vectors

std::atomic<bool> g_installed{false};

// The engine's 4x4 at `at` as GX's three rows of four: transposed, as 801BFE84 does it.
void view_of_4x4(uint32_t at, float out[12]) {
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 4; ++c) out[4 * r + c] = std::bit_cast<float>(rt::peek32(at + 4 * (4 * c + r)));
}
// GX's 3x4 at `at`, as it is.
void view_of_3x4(uint32_t at, float out[12]) {
    for (unsigned i = 0; i < 12; ++i) out[i] = std::bit_cast<float>(rt::peek32(at + 4 * i));
}

// The call sites, by return address: which thing each load is (Load::id) and where the view is.
enum class ViewAt : uint8_t { kCurrent, kCallerStack };
struct Site {
    uint32_t lr;        // the return address
    uint8_t reg;        // the register that tells which thing (0: none)
    int16_t field;      // the thing is the word at that register plus this (-1: the register itself)
    ViewAt view;
    uint16_t view_offset;  // kCallerStack: the view's place in the caller's frame
};
constexpr Site kSites[] = {
    {0x801C0218u, 0, -1, ViewAt::kCurrent, 0},           // 801C0090: an item of a model, by its order
    {0x801BED04u, 28, -1, ViewAt::kCallerStack, 104},    // 801BEC9C: the bone matrix's own address
    {0x801BEC68u, 0, -1, ViewAt::kCurrent, 0},           // 801BEC24: one matrix in every slot
};

// PUNCHOUT_INTERP_LOG: whether 801C0090's items (r31) would tell objects apart, every 600
// frames: the share of a frame's items that were items of the frame before too.
struct ItemProbe {
    bool on = false;
    uint32_t frame = 0, frames = 0;
    uint64_t items = 0, again = 0;
    std::unordered_set<uint32_t> before, now;
    void note(uint32_t item) {
        const uint32_t f = frame_count();
        if (f != frame) {
            if (++frames >= 600) {
                rt::log("mtxtag: 801C0090's items over 600 frames: %.1f a frame, %.1f%% of them items of the frame before too",
                        double(items) / 600.0, items ? 100.0 * double(again) / double(items) : 0.0);
                frames = 0, items = again = 0;
            }
            before.swap(now), now.clear(), frame = f;
        }
        ++items, again += before.count(item);
        now.insert(item);
    }
};
ItemProbe g_items = [] {
    ItemProbe p;
    const char* e = std::getenv("PUNCHOUT_INTERP_LOG");
    p.on = e && *e;
    return p;
}();

void GXLoadPosMtxImm(Cpu& c) {
    const uint32_t matrix = c.r[3], xf_address = c.r[4] << 2;
    if (g_items.on && c.lr == 0x801C0218u) g_items.note(c.r[31]);
    for (const Site& s : kSites) {
        if (s.lr != c.lr) continue;
        float view[12];
        if (s.view == ViewAt::kCallerStack) view_of_3x4(c.r[1] + s.view_offset, view);
        else view_of_4x4(kView, view);
        const uint32_t id = s.reg == 0 ? 0u : s.field < 0 ? c.r[s.reg] : rt::peek32(c.r[s.reg] + uint32_t(s.field));
        // Who called, bit 1 set: one call site is one kind of thing drawn.
        return load_position_matrix(c, matrix, xf_address, (c.lr & ~3u) | 2u, view, id);
    }
    load_position_matrix(c, matrix, xf_address, 0, nullptr);  // untagged: never blended
}

const rt::Provided kReplacements[] = {
    {0x801F5AF4u, "GXLoadPosMtxImm", GXLoadPosMtxImm},
};

}  // namespace

std::span<const rt::Provided> replacements() {
    g_installed.store(true, std::memory_order_relaxed);
    return kReplacements;
}
bool installed() { return g_installed.load(std::memory_order_relaxed); }

}  // namespace punchout::mtxtag
