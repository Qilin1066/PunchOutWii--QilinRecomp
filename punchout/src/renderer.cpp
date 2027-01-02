// The renderer (renderer.hpp).
//
// The EFB is an RGBA8 colour image and a depth image at `scale` times the
// console's 640x528; both stay in the GENERAL layout, drawn to with dynamic
// rendering and read by EFB copies. Draws use one pipeline layout and the GX
// shaders (punchout/shaders/), with the frame's states in a storage buffer;
// a pipeline is made for each blend and topology combination the game uses
// (the rest is dynamic state). EFB copies become textures (sampled later by
// the id the recorder gave them) or external frame buffers, kept by address
// for VI to show.
//
// With multisampling (set_msaa) the draws go into a multisampled twin of each (efb_ms,
// efb_depth_ms), which keeps its samples from one EFB pass to the next; a pass that something
// reads the EFB after (a copy, a conversion) resolves into the two above at its end, in the pass
// (a tiled GPU writes the resolved pixels from its tile memory): colour averaged, depth from
// sample 0. Every reader reads those as without. (From Billy Hatcher QilinRecomp's renderer.)
//
// Copies end the EFB's rendering, some ten times a frame, and a pass that loads and stores the
// whole of both images each time costs a phone's GPU (which draws in its own small memory) more
// than the draws. The EFB's passes are therefore planned (begin_planned): one begins only when
// something is drawn, covers only that, starts from the clear the last copy asked for instead of
// loading, and leaves unwritten what the next copy clears unread. With multisampling it resolves
// only what it covers, joined with what the next copy reads that isn't resolved yet (`stale`). (From
// Mario Kart: Double Dash QilinRecomp's renderer.)
//
// Three frames are in flight at most (PUNCHOUT_GPU_SLOTS=2 for two): each has its own command
// buffer, fence, buffers and descriptor pool, and frees what the guest released once its fence
// says the GPU is done with it. With two, a GPU that took longer than usual over one frame (a
// busy GPU: other programs, a high internal resolution) had the main thread wait for it before
// it could record the next, the GPU thread wait for the main thread, and the game for the GPU
// thread; at 60 frames a second with the GPU keeping up the third is never filled, so it adds
// no latency. (From Grabbed by the Ghoulies QilinRecomp's renderer.)
//
// Runtime code: no std::format (macOS 10.15).
#include "renderer.hpp"
#include "qilin/host/cache_file.hpp"
#include "kept_geometry.hpp"
#include "qilin/host/phone_cores.hpp"
#include "recorder.hpp"
#include "texture.hpp"
#include "priority.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iterator>
#include <map>
#include <new>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <bit>
#include <system_error>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/thread.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/system.hpp"
#include "shaders.inc"
#include "fsr3_shaders.inc"  // kFsr3MotionVert (punchout/shaders/fsr3)
#include "fsr3_fg.hpp"
#include "fsr3_inputs.hpp"
#include "fsr3_upscale.hpp"
#include "pipeline_seed.inc"  // kPipelineSeed: pipelines.keys as this build's runs left it

namespace punchout {
namespace host = qilin::host;
namespace rt = qilin::rt;
using host::Buffer;
using host::check;
using host::Image;

namespace {

constexpr uint32_t kEfbWidth = 640, kEfbHeight = 528;
constexpr VkFormat kColor = VK_FORMAT_R8G8B8A8_UNORM;

struct Push {
    uint32_t state, has, flags;
    float scale;
    float point_size;
};

// GX's logic ops as blending, for GPUs without logic ops. On single bits each op is a polynomial in
// the source s and the destination d (and is s d; xor is s (1 - d) + d (1 - s)), and blending makes
// s times one factor plus d times another. So each op's factors are its polynomial's, for alpha as for
// colour; where it needs another source than s, the shader puts it out (help: 1 zero, 2 one, 3 the
// inverse of s). `subtract` is Vulkan's reverse subtract, which none of them needs.
//
// Exact for clear, copy, no-op, invert, copy-inverted and set. The others are exact where a channel
// is all zeros or all ones, and between those in between, but for or-reverse and nand: with d = 0
// both are one whatever s is, so that s would have to be put out as a one and be lost where d = 1.
// They are drawn as the copy that is right in three of the four cases.
struct LogicBlend {
    bool blend, subtract;
    VkBlendFactor src, dst;
    uint32_t help;
};
constexpr LogicBlend kLogicBlend[16] = {
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 1},                                        // clear: 0
    {true, false, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ZERO, 0},                                   // and: s d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 0},                         // and reverse: s (1 - d)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0},                                        // copy: s
    {true, false, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},                         // and inverted: d (1 - s)
    {true, false, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, 0},                                         // no-op: d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},          // xor: s (1 - d) + d (1 - s)
    {true, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},                          // or: s + d (1 - s)
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 3},                         // nor: s' (1 - d), s' = 1 - s
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 3},          // equivalent: s' xor d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 2},                         // invert: 1 - d
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0},                                        // or reverse: as copy (wrong for s = d = 0)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 3},                                        // copy inverted: s'
    {true, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 3},                          // or inverted: s' + d (1 - s')
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 3},                                        // nand: as copy inverted (wrong for s = 1, d = 0)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 2},                                        // set: 1
};

// Once per run: something drawn differently from the console on this GPU.
void approximated(bool& said, const char* what) {
    if (said) return;
    said = true;
    rt::log("render: %s", what);
}
struct FullscreenPush {
    float src[4];
    float color[4];
    float depth;
    uint32_t format, flags;
    float gamma;
    uint32_t filter[3];   // copies: the copy filter's weights for the line above, the line, the line below
    float clamp_top, clamp_bottom;  // copies: the lines the filter may read, in the EFB's 0..1
    float line;           // copies: one line of the console's EFB, in the EFB's 0..1
};

// An image no longer in use, kept to be used again rather than destroyed:
// creating and destroying images every frame (EFB copies, textures that
// change) costs more than drawing them.
struct Spare {
    Image image;
    VkImageUsageFlags usage = 0;
    uint64_t since = 0;  // the frame it became spare
    int8_t lod_shift = 0;  // a texture pack's replacement: its draws' LOD range moves by this (gx::Texture::lod_shift)
};
constexpr VkImageUsageFlags kUploaded = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kCopied = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;  // read back by PUNCHOUT_PROBE
constexpr VkImageUsageFlags kEfbUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
// The EFB's depth: drawn into, sampled by depth copies, and copied whole (pictures between frames).
constexpr VkImageUsageFlags kDepthUsage =
    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kXfb = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;  // sampled: the window draws it through a look
constexpr uint64_t kSpareFrames = 120;  // spares unused for two seconds are destroyed
constexpr size_t kMaxSpares = 64;
constexpr unsigned kMaxSlots = 3;  // frames in flight at most (slot_count: 3, or PUNCHOUT_GPU_SLOTS's 2)
unsigned slot_count() {
    static const unsigned n = [] {
        const char* e = std::getenv("PUNCHOUT_GPU_SLOTS");
        return e && std::atoi(e) == 2 ? 2u : kMaxSlots;
    }();
    return n;
}

struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    Buffer vertices, indices, states, staging;
    Buffer motion_states;  // FSR 3's motion: the frame's states with the frame before's matrices (draw_motion)
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    // A copy that lasts (keep_lasting), read back by this slot's frame.
    Buffer lasting;
    int32_t lasting_id = -1;
    uint32_t lasting_w = 0, lasting_h = 0;
    // More descriptor sets for a frame that needs more than `descriptors` holds (made as they're
    // first needed, kept for the frames after); `more_used`: those this frame has drawn from.
    std::vector<VkDescriptorPool> more_descriptors;
    size_t more_used = 0;
    std::vector<Buffer> old_buffers;  // buffers this frame outgrew that frames before it may still read: gone once its fence has passed
    std::vector<Spare> garbage;  // images this frame stopped using: spare once its fence has passed
    uint32_t staging_quiet = 0;  // frames in a row whose uploads needed under a quarter of a large staging
};

struct SamplerKey {
    gx::Sampler s;
    bool operator<(const SamplerKey& o) const { return std::memcmp(&s, &o.s, sizeof s) < 0; }
};
// GX's three kinds of primitive as Vulkan lists (a pipeline's class).
constexpr VkPrimitiveTopology kTopologyLists[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                   VK_PRIMITIVE_TOPOLOGY_POINT_LIST};

// A draw's eight (view, sampler) pairs: its texture descriptor set's key.
struct TextureSetKey {
    std::array<uint64_t, 16> v;
    bool operator==(const TextureSetKey&) const = default;
};
struct TextureSetHash {
    size_t operator()(const TextureSetKey& k) const {
        uint64_t h = 1469598103934665603ull;  // FNV-1a over the words
        for (uint64_t w : k.v) h = (h ^ w) * 1099511628211ull;
        return size_t(h ^ (h >> 32));
    }
};
// A pipeline's key: the game's (pipelines.keys keeps these) and the samples a pixel it draws with
// (Renderer::set_msaa; the device's choice, not the game's, so not in the file).
struct PipelineKey {
    gx::PipelineKey k;
    uint32_t samples = 1;
    bool operator<(const PipelineKey& o) const {
        const int c = std::memcmp(&k, &o.k, sizeof k);
        return c != 0 ? c < 0 : samples < o.samples;
    }
};

// gx.frag's inputs (the colours and texture coordinates: every Input variable with a Location and
// not Flat) interpolated at the centroid, for multisampled draws: a pixel whose centre is outside
// the triangle but some of whose samples are inside is shaded from inside it, not from values
// carried past the edge (which, where a mesh's texture coordinates or colours jump at an edge,
// left dots of the wrong colour along it). One Centroid decoration a variable, beside its
// Location, rather than a second copy of every module in shaders.inc.
std::vector<uint32_t> with_centroid(const uint32_t* code, size_t bytes) {
    std::vector<uint32_t> spv(code, code + bytes / 4);
    std::set<uint32_t> inputs, located, skip;
    size_t first_decorate = 0;
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 59 && i + 3 < spv.size() && spv[i + 3] == 1) inputs.insert(spv[i + 2]);  // OpVariable, Input
        if (op == 71 && words >= 3) {                                                     // OpDecorate
            if (!first_decorate) first_decorate = i;
            if (spv[i + 2] == 30) located.insert(spv[i + 1]);                              // Location
            if (spv[i + 2] == 14 || spv[i + 2] == 11 || spv[i + 2] == 16) skip.insert(spv[i + 1]);  // Flat, BuiltIn, Centroid already
        }
        i += words;
    }
    if (!first_decorate) rt::fatal(nullptr, "render: a pixel shader with no decorations to put centroid inputs beside");
    std::vector<uint32_t> add;
    for (uint32_t id : inputs)
        if (located.contains(id) && !skip.contains(id)) add.insert(add.end(), {(3u << 16) | 71u, id, 16u});  // OpDecorate Centroid
    spv.insert(spv.begin() + long(first_decorate), add.begin(), add.end());
    return spv;
}

// gx.frag's second output (`factor`, at location 1, where no attachment is) made dual-source
// blending's second source: location 0, index 1 (SPIR-V's Location 0 and Index 1), for a device
// with dualSrcBlend. Constant destination alpha (BP 0x42) with a blend that reads the source's
// alpha then writes the constant to the frame buffer's alpha, as the console does, while the
// colour blends by the TEV's alpha (the factors SRC1_ALPHA: recorder.cpp's pipeline_key). One
// decoration changed and one added, rather than another copy of every module in shaders.inc.
std::vector<uint32_t> with_dual_source(std::vector<uint32_t> spv) {
    std::set<uint32_t> outputs;
    size_t location = 0;
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 59 && words >= 4 && i + 3 < spv.size() && spv[i + 3] == 3) outputs.insert(spv[i + 2]);  // OpVariable, Output
        i += words;
    }
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 71 && words == 4 && spv[i + 2] == 30 && spv[i + 3] == 1 && outputs.contains(spv[i + 1])) location = i;  // Location 1
        i += words;
    }
    if (!location) rt::fatal(nullptr, "render: a pixel shader with no second output for dual-source blending");
    const uint32_t id = spv[location + 1];
    spv[location + 3] = 0;
    const uint32_t index[4] = {(4u << 16) | 71u, id, 32u, 1u};  // OpDecorate %id Index 1
    spv.insert(spv.begin() + long(location + 4), index, index + 4);
    return spv;
}

// Dual-source blending's factors as the plain ones (a device without dualSrcBlend: the shader's
// second source is never read, and the blend takes the TEV's alpha from the first).
constexpr uint8_t single_source(uint8_t f) {
    return f == VK_BLEND_FACTOR_SRC1_COLOR             ? uint8_t(VK_BLEND_FACTOR_SRC_COLOR)
           : f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR ? uint8_t(VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR)
           : f == VK_BLEND_FACTOR_SRC1_ALPHA           ? uint8_t(VK_BLEND_FACTOR_SRC_ALPHA)
           : f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA ? uint8_t(VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA)
                                                       : f;
}

VkShaderModule module(VkDevice dev, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m;
    check(vkCreateShaderModule(dev, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

// What interrupted cache writes left beside the cache (host/src/cache_file.cpp's temporary,
// ".qilin.tmp.cache.<pid>.<n>", and "pipelines.bin.tmp.<pid>.<n>" of earlier builds): a whole copy
// of the pipelines each, tens of MB, that nothing removed (a data folder was found holding twenty,
// 570 MB). One copy of the game runs on a data folder at a time (main.cpp's lock), and a write
// takes seconds: one an hour old is no running copy's.
void remove_stale_cache_temporaries(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    unsigned removed = 0;
    uintmax_t bytes = 0;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = qilin::utf8_path(it->path().filename());
        if (!name.starts_with("pipelines.bin.tmp.")) continue;  // (an earlier version's; cache_file.cpp takes away its own)
        std::error_code e;
        if (!it->is_regular_file(e) || e) continue;
        const auto written = it->last_write_time(e);
        if (e || now - written < std::chrono::hours(1)) continue;
        const uintmax_t size = it->file_size(e);
        if (fs::remove(it->path(), e) && !e) ++removed, bytes += size;
    }
    if (removed)
        rt::log("render: removed %u temporary files that interrupted cache writes left in %s (%llu MB)", removed,
                qilin::utf8_path(folder).c_str(), static_cast<unsigned long long>(bytes >> 20));
}

}  // namespace

struct Renderer::Impl {
    host::Gpu& gpu;
    unsigned scale;
    // PUNCHOUT_PROBE: the captured frame's texture copies, read back as they're made.
    struct CopyDump {
        Buffer buf;
        uint32_t w, h, format;
    };
    std::vector<CopyDump>* copy_dumps = nullptr;
    float anisotropy = 1.0f;  // for filtered textures (set_anisotropy)
    float lod_bias = 0.0f;    // added to mipmapped textures' own (set_lod_bias)
    bool true_color = false;  // set_true_color: the shaders' flag
    VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    Image efb, efb_depth, white;
    Image efb_other;  // made at the first change of pixel format: convert() draws into it, and the two swap
    // Multisampling (set_msaa): `samples` a pixel (1: none). With more, the draws go into efb_ms and
    // efb_depth_ms, and an EFB pass resolves into efb and efb_depth at its end what efb_resolve says
    // (render(): what reads the EFB after it; nothing at a frame's end). The pictures between frames
    // have twins of their own, and the EFB kept as a frame starts (keep_start) is kept as samples.
    static constexpr unsigned kResolveColor = 1, kResolveDepth = 2, kResolveAll = 3;
    uint32_t samples = 1, wanted_samples = 1, max_samples = 1;
    VkSampleCountFlags sample_counts = VK_SAMPLE_COUNT_1_BIT;  // the device's (create)
    Image efb_ms, efb_depth_ms, efb_ms_between, efb_depth_ms_between;
    unsigned efb_resolve = 0;
    std::vector<uint8_t> resolve_need;  // render(): what each pass resolves (its own comment there)
    // The EFB's passes (begin_planned). `lazy`: this frame's are planned; if not (FSR 3's scene, the
    // probe, pictures between frames), one is open all along but for what interrupts it.
    // `owed_color`, `owed_depth`: what copies clear, not done yet: the next pass begins with it, in the
    // next frame if this one has none left. settle() does it without waiting for one.
    bool lazy = false, in_pass = false;
    std::optional<gx::Copy> owed_color, owed_depth;
    // With multisampling, where the samples may have been drawn since they were last resolved: a pass over
    // part of the EFB resolves only that part, so what is read has to be looked up here (need_resolved).
    // Exact, as rectangles that may overlap: a pass may leave the samples it has resolved unwritten, and
    // those must never be resolved again.
    struct Region {
        std::vector<VkRect2D> parts;
        void add(const VkRect2D& r) {
            if (!r.extent.width || !r.extent.height) return;
            std::erase_if(parts, [&](const VkRect2D& p) { return covers(r, p); });
            for (const VkRect2D& p : parts)
                if (covers(p, r)) return;
            parts.push_back(r);
            if (parts.size() > 32) parts = {within({{0, 0}, {INT32_MAX, INT32_MAX}})};  // (all of these have their samples)
        }
        void remove(const VkRect2D& r) {
            std::vector<VkRect2D> left;
            for (const VkRect2D& p : parts) {
                const VkRect2D both = shared_part(p, r);
                if (!both.extent.width) {
                    left.push_back(p);
                    continue;
                }
                const uint32_t above = uint32_t(both.offset.y - p.offset.y), before = uint32_t(both.offset.x - p.offset.x);
                const uint32_t below = p.extent.height - above - both.extent.height, after = p.extent.width - before - both.extent.width;
                if (above) left.push_back({p.offset, {p.extent.width, above}});
                if (below) left.push_back({{p.offset.x, both.offset.y + int32_t(both.extent.height)}, {p.extent.width, below}});
                if (before) left.push_back({{p.offset.x, both.offset.y}, {before, both.extent.height}});
                if (after) left.push_back({{both.offset.x + int32_t(both.extent.width), both.offset.y}, {after, both.extent.height}});
            }
            parts = std::move(left);
        }
        // The least rectangle around what of it is in `r`.
        VkRect2D within(const VkRect2D& r) const {
            VkRect2D all{};
            for (const VkRect2D& p : parts) all = joined(all, shared_part(p, r));
            return all;
        }
    };
    struct Stale {
        Region color, depth;
    };
    Stale stale, stale_between;  // (the second: the EFB's for pictures between frames)
    EfbTraffic traffic;
    static constexpr VkImageUsageFlags kSampledColor =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    static constexpr VkImageUsageFlags kSampledDepth =
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // The most samples at or below `n` the device has for the EFB's colour and depth.
    uint32_t supported_samples(unsigned n) const {
        uint32_t s = 1;
        for (uint32_t c = 2; c <= 8; c *= 2)
            if (c <= n && (sample_counts & c)) s = c;
        return s;
    }
    // Multisampled colour and depth for the EFB's size (none without multisampling); and their end.
    // False, and neither made, where the graphics card hasn't the memory.
    bool make_samples(Image& color, Image& depth) {
        if (samples == 1) return true;
        return make_pair(color, depth, efb.width, efb.height, kSampledColor, kSampledDepth, samples);
    }
    // A colour and a depth image, both or neither.
    bool make_pair(Image& color, Image& depth, uint32_t w, uint32_t h, VkImageUsageFlags color_usage, VkImageUsageFlags depth_usage, uint32_t n = 1) {
        color = Image::try_create(gpu, w, h, kColor, color_usage, 1, VkSampleCountFlagBits(n));
        if (color.image) depth = Image::try_create(gpu, w, h, depth_format, depth_usage, 1, VkSampleCountFlagBits(n));
        if (color.image && depth.image) return true;
        if (color.image) color.destroy(gpu);
        color = depth = {};
        return false;
    }
    // Short of graphics memory: what that costs, in the log and for the menu (Renderer::take_notice).
    std::mutex notice_lock;
    std::string notice;
    bool textures_shrunk = false;  // (said once)
    void went_short(const std::string& what) {
        rt::log("render: the graphics card is short of memory: %s", what.c_str());
        const std::lock_guard lock(notice_lock);
        if (!notice.empty()) notice += "\n";
        notice += "The graphics card is short of memory: " + what;
    }
    // Multisampling given up for this run, the settings' choice left as it is.
    void refuse_samples() {
        went_short(std::to_string(samples) + "x multisampling is off for now (a lower internal resolution needs less).");
        for (uint32_t c = 2; c <= 8; c *= 2)
            if (c >= samples) sample_counts &= ~VkSampleCountFlags(c);
        samples = 1;
        wanted_samples = supported_samples(wanted_samples);
        max_samples = supported_samples(8);
    }
    void destroy_samples(Image& color, Image& depth) {
        if (color.image) color.destroy(gpu), depth.destroy(gpu);
        color = depth = {};
    }
    // Multisampled images just made, into GENERAL: the depth at the far plane, the colour `c`
    // (none: left for fill_samples). Nothing without them.
    void clear_samples(VkCommandBuffer cmd, Image& color, Image& depth, const VkClearColorValue* c) {
        if (!color.image) return;
        host::transition(cmd, color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        host::transition(cmd, depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (c) vkCmdClearColorImage(cmd, color.image, VK_IMAGE_LAYOUT_GENERAL, c, 1, &all);
        const VkClearDepthStencilValue far{1.0f, 0};
        const VkImageSubresourceRange d{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd, depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &d);
    }
    // The resolved EFB's picture drawn into every sample of efb_ms (made anew at a change of
    // samples), so the next frame goes on from it: the copy shader's RGBA8 in true colour, a byte
    // for a byte. (Outside the EFB's rendering; `s`: the slot whose descriptors it takes.)
    void fill_samples(VkCommandBuffer cmd, Slot& s) {
        if (!efb_ms.image) return;
        barrier(cmd);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = efb_ms.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {efb.width, efb.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, VkDescriptorImageInfo{efb_sampler, efb.view, VK_IMAGE_LAYOUT_GENERAL}, samples);
        FullscreenPush p{};
        p.src[2] = p.src[3] = 1.0f;
        p.format = 6;     // RGBA8
        p.flags = 4 | 8;  // with alpha, all eight bits
        p.gamma = 1.0f;
        p.filter[1] = 64;
        p.line = 1.0f / float(kEfbHeight);
        p.clamp_bottom = 1.0f;
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        const VkRect2D sc{{0, 0}, {efb.width, efb.height}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        barrier(cmd);
    }
    // The samples resolved into efb and efb_depth now (outside the EFB's rendering): an EFB pass
    // with nothing drawn, resolving both at its end.
    void resolve_now(VkCommandBuffer cmd) {
        if (samples == 1) return;
        barrier(cmd);
        const unsigned was = efb_resolve;
        efb_resolve = kResolveAll;
        begin_efb(cmd);
        vkCmdEndRendering(cmd);
        efb_resolve = was;
        barrier(cmd);
    }
    Slot slots[kMaxSlots];
    unsigned slot = 0;
    // GPU time per frame: two timestamps a slot, where the queue has them.
    VkQueryPool timestamps = VK_NULL_HANDLE;
    double ns_per_tick = 0;
    uint64_t tick_mask = 0;
    bool timed[kMaxSlots] = {};
    uint64_t frames = 0;
    // Pictures between frames (render_held, render_between; Mario Kart's): the two frames
    // held, how the newer one's draws were drawn (to draw them again), an EFB of their own,
    // command buffers and state buffers of their own, and three pictures in turn (one may be
    // on screen while the next is drawn).
    struct Replay {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet textures = VK_NULL_HANDLE;
    };
    std::unique_ptr<gx::Frame> held, held_prev;
    std::vector<Replay> replay;  // one for each of the held frame's draws
    bool keep_replay = false, can_blend = false;
    int why_not = -1;
    interp::Blender blender;
    gx::Copy between_clear{};    // the clearing copy the frame before ended with
    // Where the frame before didn't end by clearing the whole EFB (Punch-Out's fights leave the
    // depth: docs/runtime.md), what the held frame started from: the EFB as it was, copied at the
    // start of its drawing (start_wanted), for its pictures between to start from (start_kept).
    Image start_color, start_depth;
    bool start_wanted = false, start_kept = false;
    bool between_refused = false;  // no memory for the pictures between frames' images: none this run
    Slot between[2];
    unsigned between_slot = 0, between_next = 0;
    Image efb_between, efb_depth_between, between_xfb[3];
    bool between_timed[2] = {};
    uint64_t between_gpu_ns = 0, between_gpu_timed = 0;
    uint64_t cost_frames = 0, cost_pictures = 0, cost_cpu_ns = 0, cost_gpu_ns = 0, cost_gpu_timed = 0;  // PUNCHOUT_INTERP_LOG

    VkShaderModule gx_vert, gx_frag, gx_frag_depth, fs_vert, clear_frag, copy_frag;
    // Z before texturing with an alpha test that can fail (gx::kDepthEarly): the depth test and
    // write before the shader; multisampled, the cover kind (its test can fail), or on Metal gx_frag_early_ms (early_cover).
    VkShaderModule gx_frag_early, gx_frag_early_ms, gx_frag_early_cover;
    VkShaderModule gx_frag_stages[16];  // specialised, by TEV stage count
    // The alpha test for each sample (build_gx): the ubershader's, and specialised to 1-4 TEV stages
    // (more: the ubershader's, specialised by its constants).
    static constexpr unsigned kCoverStages = 4;
    VkShaderModule gx_frag_cover, gx_frag_cover_stages[kCoverStages];
    // The plain modules with centroid inputs (with_centroid), for multisampled draws: the same kinds.
    VkShaderModule gx_frag_ms, gx_frag_depth_ms, gx_frag_stages_ms[16];
    VkDescriptorSetLayout states_layout, textures_layout, copy_set_layout;
    VkPipelineLayout gx_layout, clear_layout, copy_layout;
    std::map<PipelineKey, VkPipeline> pipelines;  // the ubershader's (main thread)
    // Pipelines specialised to a draw's shape (gx.hpp, gx.frag): compiled by
    // worker threads into a pipeline cache kept on disk, the ubershader's
    // pipeline drawing until each is ready, so a new shape never stalls a
    // frame. PUNCHOUT_UBERSHADER=1 keeps to the ubershader.
    //
    // The ubershader's own pipelines (one per blend, write mask, logic op,
    // topology and vertex layout) can't wait: a draw needs one. So every
    // pipeline the game has used is remembered in pipelines.keys beside the
    // cache (and those seen while making this build are built in,
    // pipeline_seed.inc): the ubershader's are built before the first frame,
    // the specialised ones by the workers as the game starts; from the
    // driver's cache after the first run, a few milliseconds each. A draw
    // only compiles on the drawing thread when its pipeline is new to every
    // run so far, and the log says how long it took.
    enum class Specialize { kOff, kAsync, kSync } specialize = Specialize::kAsync;
    bool specialize_on = true;  // set_specialization
    struct SpecKey {
        gx::PipelineKey k;
        uint32_t shape;
        uint32_t samples;  // (PipelineKey's)
        bool operator<(const SpecKey& o) const {
            const int c = std::memcmp(&k, &o.k, sizeof k);
            return c != 0 ? c < 0 : shape != o.shape ? shape < o.shape : samples < o.samples;
        }
    };
    std::map<SpecKey, VkPipeline> specialized;  // ready (main thread)
    std::set<SpecKey> requested;                 // asked of the worker (main thread)
    std::mutex spec_lock;
    std::condition_variable spec_wake;
    struct Job {
        bool uber;  // the ubershader's pipeline for key.k, or key specialised
        SpecKey key;
    };
    std::deque<Job> spec_queue;                                     // to compile
    // Shapes a draw is waiting for (drawn by the ubershader meanwhile): the
    // workers take these before the rest of the queue, so what's on screen now
    // (a new effect, the first time) is specialised first, not after the
    // remembered ones queued at start. A job taken from either is done once.
    std::deque<SpecKey> spec_urgent;
    std::set<SpecKey> spec_started;                                 // taken by a worker (under spec_lock)
    std::set<SpecKey> promoted;                                     // already sent to spec_urgent (main thread)
    std::vector<std::pair<SpecKey, VkPipeline>> spec_done;          // compiled, not yet taken
    std::vector<std::pair<PipelineKey, VkPipeline>> uber_done;      // the same, the ubershader's
    std::set<PipelineKey> uber_requested;                           // queued or built (main thread)
    bool spec_quit = false;
    std::vector<std::thread> spec_workers;
    // pipelines.keys: what the game used, appended to as new ones appear.
    std::filesystem::path keys_path;
    // Records not yet handed to the saver (under spec_lock: the main thread adds them; the program
    // ending, on whichever thread, writes them with Renderer::save_now). keys_waiting: some are.
    std::vector<uint8_t> keys_new;
    std::atomic<bool> keys_waiting{false};
    std::mutex save_io;  // one writer of the files at a time (the saver, or the program ending)
    // Writing the cache and the keys: a thread of its own, the keys at most every 20 s, the cache ever less (save_every)
    // (and at the end), never the drawing thread.
    std::thread saver;
    std::condition_variable save_wake;
    bool save_wanted = false, save_quit = false;
    bool save_cache_too = false;  // (under spec_lock) the cache as well as the keys
    std::atomic<bool> save_retry{false};
    host::SaveFailures save_failures;    // under spec_lock
    std::atomic<bool> saves_off{false};  // (save_failures gave up: nothing is written again)
    std::vector<uint8_t> keys_to_write;  // under spec_lock
    std::chrono::steady_clock::time_point last_save = std::chrono::steady_clock::now(), last_keys = last_save;
    // The driver hands the whole cache over as one piece, tens of megabytes, and each save hashes and writes it and
    // waits for the disk: ever more seldom as the game goes on finding a few more pipelines. (The keys, a few
    // kilobytes, have the next start compile what the cache hasn't. At the end it is saved.)
    std::chrono::seconds save_every{20};
    static constexpr size_t kFewPipelines = size_t{256} << 10;  // some thirty (save_now)
    size_t cache_file_bytes = 0;  // of the cache in the file, as read or last written (the saver's, after the start)
    uint64_t stalls = 0;      // pipelines compiled on the drawing thread
    double stall_ms = 0;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    std::filesystem::path cache_path;
    size_t cache_saved_at = 0;  // pipelines (both kinds) when the cache was last written
    uint64_t draws_specialized = 0, draws_total = 0;
    // The kept geometry (kept_geometry.hpp), for the frames of every slot: what a frame's draws name in it
    // is never written while they may be drawn.
    // (Where the mapped memory is the host's, the draws read a copy in the GPU's own.)
    Buffer kept_vertices, kept_indices, kept_local_vertices, kept_local_indices;
    gx::KeptGeometry::Held kept_held;
    std::vector<VkBufferCopy> kept_regions[2];
    bool kept_refused = false;  // (said in the log)
    VkDeviceSize small_at = 0, zeros_at = 0;  // this frame's compact vertices and zeros, in the vertex buffer
    double spec_ms = 0;      // time the worker spent compiling (under spec_lock)
    unsigned warm_workers = 2;  // the workers that take remembered pipelines (compile_specialized)
    // From then on every worker takes them (compile_specialized); never with PUNCHOUT_PIPELINE_WARM_WORKERS.
    std::chrono::steady_clock::time_point all_warm_at = std::chrono::steady_clock::time_point::max();
    uint64_t spec_count = 0;
    std::map<unsigned, VkPipeline> clear_pipelines;  // colour mask | depth write << 4 | samples << 8
    std::map<uint32_t, VkPipeline> copy_pipelines;   // by samples (more than one: drawing into efb_ms)
    std::map<SamplerKey, VkSampler> samplers;
    struct RecentSampler {
        gx::Sampler key{};
        VkSampler value = VK_NULL_HANDLE;
    };
    std::array<RecentSampler, 32> recent_samplers{};
    VkSampler unused_sampler = VK_NULL_HANDLE;  // for texture slots a draw doesn't use (one of samplers)
    VkSampler efb_sampler = VK_NULL_HANDLE, efb_depth_sampler = VK_NULL_HANDLE;  // linear for colour, nearest for depth

    std::unordered_map<int32_t, Spare> textures;  // by id, with the usage they were made for
    std::vector<Spare> spares;
    std::map<uint32_t, Image> xfbs;  // by guest address
    // The picture the display shows (Renderer::set_shown): never handed out again or destroyed
    // as a spare, since the display draws it again under the menu.
    VkImage shown = VK_NULL_HANDLE;

    // ---- AMD FSR 3 (host/src/fsr3; docs/enhancements.md, C)
    // In a frame with a 3D scene (find_scene) the scene's draws are offset by AMD's jitter, a
    // fraction of a pixel, and, upscaling, drawn into the EFB's top left at the render size (the
    // EFB's over the ratio). At the scene's end its motion is drawn (draw_motion), FSR 3 makes the
    // whole EFB from it, and what follows (the HUD, the EFB copies) is drawn as ever.
    float fsr3_div = 0.0f;      // set_fsr3: 0 off, else how many times smaller the scene is drawn (1 native)
    bool fsr3_fg_wanted = false;  // ... its frame generation for the pictures between frames
    float fsr3_sharpness = 0.8f;
    int fsr3_ready = -1, fg_ready = -1;  // made (1), not on this device (0), not tried yet (-1)
    // FSR 3's pipelines (the upscaler's, and frame generation's when wanted) made on a thread of
    // their own from its first frame on (fsr3_on), so the first 3D scene doesn't wait for them; taken
    // up (fsr3_join) before anything else of FSR 3's is called.
    std::thread fsr3_warm;
    int fg_warm = -1;
    std::string fg_warm_why;
    uint32_t fsr3_off_frames = 0;  // frames since FSR 3 was turned off (release_fsr3)
    bool fsr3_released = true;     // its images given back (or never made)
    host::fsr3::Inputs fsr3_inputs;      // the motion image and the upscaler's output
    VkPipelineLayout motion_layout = VK_NULL_HANDLE;
    VkPipeline motion_pipelines[2] = {};  // the full and the compact vertices
    VkShaderModule motion_vs = VK_NULL_HANDLE, motion_fs = VK_NULL_HANDLE;
    // At the render size: the EFB shrunk as the scene starts (upscaling), and the scene's depth
    // as it ends (scaled up again for what's drawn after, and frame generation's).
    Image fsr3_color_small, fsr3_depth_small;
    bool depth_blits = false;  // depth_format can be blitted (else the depth isn't scaled)
    interp::Blender motion_blender;          // this frame's matrices paired with the frame before's
    std::unique_ptr<gx::Frame> motion_prev;  // the frame before (finished), for that
    std::vector<int8_t> persp;               // find_scene's: each state's projection is a perspective one (-1 not known)
    struct Scene {
        bool on = false;       // this frame's packets begin to end are FSR 3's scene
        size_t begin = 0, end = 0;
        uint32_t w = 0, h = 0;  // the render size, in the EFB's top left
        float sx = 1, sy = 1;   // EFB pixels to render pixels
        float jx = 0, jy = 0;   // this frame's jitter, render pixels
        float near_z = 0.1f, far_z = 1000.0f, fov_y = 1.0f;
        bool motion = false;    // the frame before paired: the motion is drawn
        bool reset = true;
    } scene;
    bool fsr3_reset = true;      // the next scene's history starts afresh
    uint32_t fsr3_index = 0;     // into the jitter sequence
    uint64_t fsr3_last_ns = 0;   // the last scene's time (dt)
    uint64_t fsr3_frames = 0, fsr3_motion_draws = 0;  // PUNCHOUT_FSR3_TRACE's counts
    // Frame generation (render_held's frames): the frame halfway between the one before and this
    // one, made from both by FSR 3 at the EFB's size, then copied to a picture as the frame's own
    // copy to the frame buffer is (fg_made), which render_between gives for the middle phases.
    Image fg_with_hud, fg_out, fg_made[3];
    unsigned fg_next = 0;
    const Image* fg_picture = nullptr;  // the held frame's made picture, or none
    host::Fsr3UpscaleInput fsr3_last{};  // what this frame's scene was upscaled with
    bool fsr3_did = false;               // this frame's scene was upscaled

    // A frame's main-thread costs, for the log when one takes long (render).
    struct FrameCost {
        uint64_t images = 0, image_ns = 0, upload_bytes = 0, upload_ns = 0, wait_ns = 0;
    } frame_cost;
    unsigned slow_frames_said = 0;
    // What is only kept for later, destroyed.
    size_t give_back_spares() {
        const std::lock_guard lock(image_lock);
        for (Spare& sp : spares)
            if (sp.image.image != shown) destroy_image(sp.image);
        return std::erase_if(spares, [](const Spare& sp) { return !sp.image.image; });
    }
    // An image of this size and use: a spare one if there is one.
    Image obtain(uint32_t w, uint32_t h, uint32_t levels, VkImageUsageFlags usage) {
        if (Image found = spare(w, h, levels, usage, shown); found.image) return found;
        gx::recorder_stats().images_made.fetch_add(1, std::memory_order_relaxed);
        const uint64_t t0 = gx::now_ns();
        const auto make = [&] {
            if (pooled(usage)) return create_pooled(w, h, levels, usage);
            if (usage == kCopied && levels == 1)
                if (const Image im = create_together(w, h); im.image) return im;
            return Image::try_create(gpu, w, h, kColor, usage, levels);
        };
        Image made = make();
        if (!made.image) {  // no memory: what is only kept for later goes first
            give_back_spares();
            made = make();
        }
        frame_cost.images++, frame_cost.image_ns += gx::now_ns() - t0;
        return made;
    }
    // obtain, at half the size, and half again, until there is memory for it: what is drawn into it or
    // read from it goes by its share of the whole, so the picture only loses sharpness.
    Image obtain_copy(uint32_t& w, uint32_t& h, VkImageUsageFlags usage) {
        for (;; w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
            if (Image im = obtain(w, h, 1, usage); im.image) return im;
            if (!std::exchange(textures_shrunk, true)) went_short("some pictures are drawn less sharp (a lower internal resolution needs less).");
            if (w == 1 && h == 1) host::die("Vulkan: the graphics card has no memory left for the smallest image");
        }
    }
    // The top level of `t` left out: its next one is the largest, or it is averaged down where it has no other.
    static void halve(gx::Texture& t) {
        const uint32_t w = std::max(1u, t.width / 2), h = std::max(1u, t.height / 2);
        if (t.levels > 1) {
            t.rgba.erase(t.rgba.begin(), t.rgba.begin() + std::ptrdiff_t(size_t(t.width) * t.height * 4));
            --t.levels;
            t.lod_shift = int8_t(std::max(t.lod_shift - 1, -15));
        } else {
            std::vector<uint8_t> out(size_t(w) * h * 4);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                    for (uint32_t c = 0; c < 4; ++c) {
                        const auto at = [&](uint32_t px, uint32_t py) {
                            return unsigned(t.rgba[(size_t(std::min(py, t.height - 1)) * t.width + std::min(px, t.width - 1)) * 4 + c]);
                        };
                        out[(size_t(y) * w + x) * 4 + c] = uint8_t((at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
                    }
            t.rgba = std::move(out);
        }
        t.width = w, t.height = h;
    }
    // Which images are placed in the shared blocks: the game's textures. What is drawn into, a copy
    // too, has memory of its own: with NVIDIA's 581.80 on a GTX 1080 Ti, one bound into a block already
    // in use, just after buffers were allocated, lost all that was drawn into it for as long as it
    // lived. An allocation costs about 0.75 ms more, once an image: they are kept and used again.
    static_assert(kCopied == kXfb, "EFB copies and frame buffer copies share their spares");
    // Copies' images wanted one after another with no spare of their size: a fight's crowd begins with 73 in each of its
    // first four frames, which held the picture up for a quarter of a second. So from the third of a size on, several
    // are made at once in one allocation, all bound before any is drawn into, and the others kept as spares. The
    // memory goes with the last of them. Nothing where there is none: then one with memory of its own.
    struct {
        uint32_t w = 0, h = 0, made = 0;
        uint64_t frame = 0;
    } wanted_copies;
    std::unordered_map<VkImage, VkDeviceMemory> together;
    std::unordered_map<VkDeviceMemory, uint32_t> together_left;
    Image create_together(uint32_t w, uint32_t h) {
        if (uint64_t(w) * h * 4 > kPooledMost) return {};  // (the whole picture's: one or two in a while, and large)
        if (wanted_copies.w != w || wanted_copies.h != h || frames - wanted_copies.frame > 8) wanted_copies = {w, h, 0, frames};
        wanted_copies.frame = frames;
        if (wanted_copies.made++ < 2) return {};
        const uint32_t most = uint32_t(std::min<uint64_t>(32, (uint64_t(32) << 20) / (uint64_t(w) * h * 4)));
        const uint32_t count = std::min(std::max(8u, wanted_copies.made), most);
        if (count < 2) return {};
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = kColor;
        ici.extent = {w, h, 1};
        ici.mipLevels = ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = kCopied;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        std::vector<Image> made;
        VkMemoryRequirements req{};
        for (uint32_t i = 0; i < count; ++i) {
            Image im;
            im.format = kColor, im.width = w, im.height = h, im.levels = 1;
            if (vkCreateImage(gpu.device, &ici, nullptr, &im.image) != VK_SUCCESS) break;
            if (!i) vkGetImageMemoryRequirements(gpu.device, im.image, &req);
            made.push_back(im);
        }
        const auto away = [&](VkDeviceMemory memory) {
            for (const Image& im : made) {
                if (im.view) vkDestroyImageView(gpu.device, im.view, nullptr);
                vkDestroyImage(gpu.device, im.image, nullptr);
            }
            if (memory) vkFreeMemory(gpu.device, memory, nullptr);
            return Image{};
        };
        VkDeviceMemory memory = VK_NULL_HANDLE;
        // (Images made alike need memory alike: Vulkan 1.3, 12.6.)
        const VkDeviceSize each = (req.size + std::max<VkDeviceSize>(req.alignment, 1) - 1) / std::max<VkDeviceSize>(req.alignment, 1) * std::max<VkDeviceSize>(req.alignment, 1);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = each * made.size();
        if (made.empty() || host::image_refused()) return away(memory);
        mai.memoryTypeIndex = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(gpu.device, &mai, nullptr, &memory) != VK_SUCCESS) return away(VK_NULL_HANDLE);
        for (size_t i = 0; i < made.size(); ++i) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = made[i].image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = kColor;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (vkBindImageMemory(gpu.device, made[i].image, memory, each * i) != VK_SUCCESS || vkCreateImageView(gpu.device, &vci, nullptr, &made[i].view) != VK_SUCCESS) return away(memory);
        }
        std::lock_guard lock(image_lock);
        for (size_t i = 0; i < made.size(); ++i) {
            together[made[i].image] = memory;
            if (i) spares.push_back({made[i], kCopied, frames});
        }
        together_left[memory] = uint32_t(made.size());
        gx::recorder_stats().images_together.fetch_add(made.size(), std::memory_order_relaxed);
        return made[0];
    }
    static bool pooled(VkImageUsageFlags usage) { return usage == kUploaded; }
    // spares, blocks, placed and made_ahead: the drawing thread and the recorder's (make_ahead).
    // Held only to look up or change them, never while an image is made.
    std::recursive_mutex image_lock;
    // A spare image of this size and use (not `not_this`), taken; or none.
    Image spare(uint32_t w, uint32_t h, uint32_t levels, VkImageUsageFlags usage, VkImage not_this) {
        std::lock_guard lock(image_lock);
        for (size_t i = 0; i < spares.size(); ++i) {
            const Image& im = spares[i].image;
            if (spares[i].usage == usage && im.width == w && im.height == h && im.levels == levels && im.image != not_this) {
                Image found = im;
                spares[i] = spares.back();
                spares.pop_back();
                return found;
            }
        }
        return {};
    }

    // The game's new textures' images, made on the recorder's thread when its frame ends
    // (gx::set_texture_images) instead of on the drawing thread as the frame is drawn: a scene's
    // first frame made 120 of them there. Taken by upload(); a frame never drawn gives its back.
    std::unordered_map<uint64_t, Image> made_ahead;
    uint64_t next_ahead = 0;
    std::atomic<uint64_t> ahead_made{0}, ahead_used{0};
    bool images_hooked = false;
    static bool ahead_on() {
        static const bool on = rt::env_integer<int>("PUNCHOUT_TEXTURES_AHEAD").value_or(1) != 0;
        return on;
    }
    void make_ahead(gx::Texture& t) {
        if (t.made || !t.width || !t.height || !t.levels) return;
        Image im = spare(t.width, t.height, t.levels, kUploaded, VK_NULL_HANDLE);  // (a texture is never the picture shown)
        if (!im.image) {
            gx::recorder_stats().images_made.fetch_add(1, std::memory_order_relaxed);
            gx::recorder_stats().images_ahead.fetch_add(1, std::memory_order_relaxed);
            im = create_pooled(t.width, t.height, t.levels, kUploaded);
            if (!im.image) return;  // (no memory: upload() sees to it)
        }
        std::lock_guard lock(image_lock);
        t.made = ++next_ahead;
        made_ahead.emplace(t.made, im);
        ahead_made.fetch_add(1, std::memory_order_relaxed);
    }
    // The image made ahead for `t`, or none (then obtain makes it).
    Image take_ahead(gx::Texture& t) {
        if (!t.made) return {};
        std::lock_guard lock(image_lock);
        Image im;
        if (const auto it = made_ahead.find(t.made); it != made_ahead.end()) {
            im = it->second;
            made_ahead.erase(it);
        }
        t.made = 0;
        if (im.image && (im.width != t.width || im.height != t.height || im.levels != t.levels)) {  // (never: the texture's own size)
            destroy_image(im);
            return {};
        }
        if (im.image) ahead_used.fetch_add(1, std::memory_order_relaxed);
        return im;
    }
    // A frame not drawn: its textures' images made ahead are destroyed (never used by the GPU).
    void drop_ahead(gx::Texture& t) {
        if (!t.made) return;
        std::lock_guard lock(image_lock);
        if (const auto it = made_ahead.find(t.made); it != made_ahead.end()) {
            destroy_image(it->second);
            made_ahead.erase(it);
        }
        t.made = 0;
    }
    static void make_ahead_hook(void* self, gx::Texture& t) {
        const bool before = host::throw_lost(true);
        try {
            static_cast<Impl*>(self)->make_ahead(t);
        } catch (const host::DeviceLost&) {  // (the main thread says it, at its next call; this frame isn't drawn)
        }
        host::throw_lost(before);
    }
    static void drop_ahead_hook(void* self, gx::Texture& t) { static_cast<Impl*>(self)->drop_ahead(t); }

    // The game's textures' memory, in blocks of 64 MB shared by many images. Each image had an
    // allocation of its own (vkAllocateMemory), about half a millisecond each on this PC's driver:
    // the first frame of a fight made 120 of them in 62 ms, a 67 ms frame. An image of more than
    // 4 MB still gets its own, and so does one when a block can't be had.
    static constexpr VkDeviceSize kBlockSize = VkDeviceSize(64) << 20, kPooledMost = VkDeviceSize(4) << 20;
    struct Block {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint32_t type = 0;
        VkDeviceSize used = 0;
        std::map<VkDeviceSize, VkDeviceSize> free;  // offset -> size, merged with neighbours
    };
    std::vector<Block> blocks;
    struct Placed {
        size_t block;
        VkDeviceSize offset, size;
    };
    std::unordered_map<VkImage, Placed> placed;  // the images in blocks
    // A range of `size` aligned to `align` in block b, or false.
    bool take(size_t b, VkDeviceSize size, VkDeviceSize align, Placed& out) {
        Block& k = blocks[b];
        if (kBlockSize - k.used < size) return false;
        for (auto it = k.free.begin(); it != k.free.end(); ++it) {
            const VkDeviceSize first = it->first, start = (first + align - 1) / align * align, end = first + it->second;
            if (start + size > end) continue;
            k.free.erase(it);
            if (start > first) k.free[first] = start - first;
            if (end > start + size) k.free[start + size] = end - (start + size);
            k.used += size;
            out = {b, start, size};
            return true;
        }
        return false;
    }
    // A range in a block of memory type `type` (a new block if none has room), or false.
    bool place(uint32_t type, VkDeviceSize size, VkDeviceSize align, Placed& out) {
        size_t empty = blocks.size();
        for (size_t b = 0; b < blocks.size(); ++b) {
            if (!blocks[b].memory) empty = b;
            else if (blocks[b].type == type && take(b, size, align, out)) return true;
        }
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = kBlockSize;
        mai.memoryTypeIndex = type;
        VkDeviceMemory memory;
        if (vkAllocateMemory(gpu.device, &mai, nullptr, &memory) != VK_SUCCESS) return false;
        if (empty == blocks.size()) blocks.emplace_back();
        blocks[empty] = Block{memory, type, 0, {{0, kBlockSize}}};
        return take(empty, size, align, out);
    }
    void unplace(const Placed& p) {
        Block& k = blocks[p.block];
        k.used -= p.size;
        auto it = k.free.emplace(p.offset, p.size).first;
        if (const auto next = std::next(it); next != k.free.end() && it->first + it->second == next->first) {
            it->second += next->second;
            k.free.erase(next);
        }
        if (it != k.free.begin())
            if (const auto prev = std::prev(it); prev->first + prev->second == it->first) {
                prev->second += it->second;
                k.free.erase(it);
            }
        // An empty block goes back, unless it is the last of its type (the next scene would make it again).
        if (k.used == 0) {
            size_t of_type = 0;
            for (const Block& o : blocks) of_type += o.memory && o.type == k.type;
            if (of_type > 1) {
                vkFreeMemory(gpu.device, k.memory, nullptr);
                k = Block{};
            }
        }
    }
    Image create_pooled(uint32_t w, uint32_t h, uint32_t levels, VkImageUsageFlags usage) {
        Image im;
        im.format = kColor, im.width = w, im.height = h, im.levels = levels;
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = kColor;
        ici.extent = {w, h, 1};
        ici.mipLevels = levels;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(gpu.device, &ici, nullptr, &im.image) != VK_SUCCESS) return Image::try_create(gpu, w, h, kColor, usage, levels);
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(gpu.device, im.image, &req);
        Placed where{};
        const bool refused = host::image_refused();  // (tests)
        std::unique_lock lock(image_lock);
        if (refused || req.size > kPooledMost || !place(gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), req.size,
                                             std::max<VkDeviceSize>(req.alignment, 1), where)) {
            lock.unlock();
            vkDestroyImage(gpu.device, im.image, nullptr);
            if (refused) return {};
            return Image::try_create(gpu, w, h, kColor, usage, levels);
        }
        placed[im.image] = where;
        const VkDeviceMemory memory = blocks[where.block].memory;
        lock.unlock();
        check(vkBindImageMemory(gpu.device, im.image, memory, where.offset), "vkBindImageMemory");
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = im.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = kColor;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
        check(vkCreateImageView(gpu.device, &vci, nullptr, &im.view), "vkCreateImageView");
        return im;
    }
    // Any image of the renderer's: in a block, or with memory of its own.
    void destroy_image(Image& im) {
        std::lock_guard lock(image_lock);
        if (const auto t = im.image ? together.find(im.image) : together.end(); t != together.end()) {
            const VkDeviceMemory memory = t->second;
            vkDestroyImageView(gpu.device, im.view, nullptr);
            vkDestroyImage(gpu.device, im.image, nullptr);
            together.erase(t);
            if (--together_left[memory] == 0) vkFreeMemory(gpu.device, memory, nullptr), together_left.erase(memory);
            im = {};
            return;
        }
        const auto it = im.image ? placed.find(im.image) : placed.end();
        if (it == placed.end()) return im.destroy(gpu);
        vkDestroyImageView(gpu.device, im.view, nullptr);
        vkDestroyImage(gpu.device, im.image, nullptr);
        unplace(it->second);
        placed.erase(it);
        im = {};
    }
    // A frame's garbage, its fence passed: spare now. Old spares go.
    void recycle(Slot& s) {
        // The cap: at least a frame's worth of what comes back. A fight makes
        // ~75 EFB copies a frame, each replacing last frame's image; capping
        // below that destroyed images every frame only to make them again.
        const size_t cap = std::max(kMaxSpares, 2 * s.garbage.size());
        std::lock_guard lock(image_lock);
        for (Spare& g : s.garbage) {
            g.since = frames;
            spares.push_back(g);
        }
        s.garbage.clear();
        std::erase_if(spares, [this](Spare& sp) {
            if (frames - sp.since <= kSpareFrames || sp.image.image == shown) return false;
            destroy_image(sp.image);
            return true;
        });
        while (spares.size() > cap) {  // the oldest first
            const auto age = [this](const Spare& sp) { return sp.image.image == shown ? UINT64_MAX : sp.since; };  // (the shown one stays)
            auto oldest = std::min_element(spares.begin(), spares.end(), [&](const Spare& a, const Spare& b) { return age(a) < age(b); });
            destroy_image(oldest->image);
            *oldest = spares.back();
            spares.pop_back();
        }
    }

    explicit Impl(host::Gpu& g, unsigned s) : gpu(g), scale(s) {}

    void set_anisotropy(unsigned level) {
        const float a = std::clamp(float(level), 1.0f, gpu.max_anisotropy);
        if (a == anisotropy) return;
        discard_held();  // the replay's descriptor sets name the old samplers (Mario Kart's A1)
        vkDeviceWaitIdle(gpu.device);  // the samplers may be in use
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        samplers.clear();
        recent_samplers = {};
        anisotropy = a;
    }
    // state.glsl's FLAG_LOD_BIAS and the player's bias in quarters, 8 more: for a device whose samplers have none.
    uint32_t shader_lod_bias() const { return (1u | uint32_t(std::lround(lod_bias * 4.0f) + 8) << 1) << 10; }
    void set_lod_bias(float bias) {
        const float b = std::clamp(bias, -2.0f, 2.0f);
        if (b == lod_bias) return;
        discard_held();  // the replay's descriptor sets name the old samplers, as set_anisotropy's
        vkDeviceWaitIdle(gpu.device);  // the samplers may be in use
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        samplers.clear();
        recent_samplers = {};
        lod_bias = b;
    }

    // ---- setup

    void create() {
        start_specialization();
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu.physical, VK_FORMAT_D32_SFLOAT, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) depth_format = VK_FORMAT_X8_D24_UNORM_PACK32;
        // (Texture packs' replacements: at most 8192 a side, halved to fit. At the device's limit,
        // 16384 on most, one replacement took 1 GB decoded, 2 GB of staging and 1.3 GB on the GPU,
        // and running out of either ended the game.)
        gx::set_largest_texture(std::min(gpu.properties.limits.maxImageDimension2D, 8192u));
        {  // the samples the EFB's colour and depth can both have
            const VkPhysicalDeviceLimits& l = gpu.properties.limits;
            VkSampleCountFlags counts = l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;
            VkImageFormatProperties ip;
            const auto format_counts = [&](VkFormat f, VkImageUsageFlags usage) {
                return vkGetPhysicalDeviceImageFormatProperties(gpu.physical, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &ip) == VK_SUCCESS
                           ? ip.sampleCounts : VkSampleCountFlags{VK_SAMPLE_COUNT_1_BIT};
            };
            counts &= format_counts(kColor, kSampledColor);
            counts &= format_counts(depth_format, kSampledDepth);
            sample_counts = counts | VK_SAMPLE_COUNT_1_BIT;
            for (uint32_t c = 2; c <= 8; c *= 2)
                if (counts & c) max_samples = c;
            if (max_samples > 1 && !gpu.properties.limits.standardSampleLocations)  // (gx.frag's COVERAGE assumes them: a cut-out's edge a little off)
                rt::log("render: the GPU's sample locations aren't Vulkan's standard ones: alpha-tested edges are smoothed as if they were");
            samples = wanted_samples = supported_samples(wanted_samples);
            if (samples > 1) rt::log("render: %ux multisampling (the device has up to %ux)", samples, max_samples);
        }
        // The largest internal resolution there is memory for, up to the one asked for (an 8x saved in
        // the settings of a card without the memory for it ended the game at every start).
        const unsigned asked = scale;
        while (!make_pair(efb, efb_depth, kEfbWidth * scale, kEfbHeight * scale, kEfbUsage, kDepthUsage)) {
            if (scale == 1) host::die("Vulkan: the graphics card hasn't the memory for the game's picture at its smallest");
            --scale;
        }
        if (scale != asked) went_short("the internal resolution is " + std::to_string(scale) + "x this time, not " + std::to_string(asked) + "x (the setting is kept).");
        if (!make_samples(efb_ms, efb_depth_ms)) refuse_samples();
        white = Image::create(gpu, 1, 1, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        {
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> qs(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &qn, qs.data());
            const uint32_t bits = gpu.family < qn ? qs[gpu.family].timestampValidBits : 0;
            if (bits && gpu.properties.limits.timestampPeriod > 0) {
                VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qi.queryCount = 2 * kMaxSlots + 4;  // two a slot, and two for each of the slots pictures between frames use
                check(vkCreateQueryPool(gpu.device, &qi, nullptr, &timestamps), "vkCreateQueryPool");
                ns_per_tick = gpu.properties.limits.timestampPeriod;
                tick_mask = bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
            }
        }
        for (Slot* each : {&slots[0], &slots[1], &slots[2], &between[0], &between[1]}) {
            Slot& s = *each;
            VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            pci.queueFamilyIndex = gpu.family;
            check(vkCreateCommandPool(gpu.device, &pci, nullptr, &s.pool), "vkCreateCommandPool");
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = s.pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(gpu.device, &cai, &s.cmd), "vkAllocateCommandBuffers");
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            check(vkCreateFence(gpu.device, &fi, nullptr, &s.fence), "vkCreateFence");
            s.descriptors = descriptor_pool();
        }
        gx_vert = module(gpu.device, kGxVert, sizeof kGxVert);
        // Every GX pixel shader: where the device blends with two sources, its second output made
        // the second source (with_dual_source).
        const auto pixel_module = [&](std::vector<uint32_t> spv) {
            if (gpu.dual_source) spv = with_dual_source(std::move(spv));
            return module(gpu.device, spv.data(), spv.size() * 4);
        };
        const auto as_built = [&](const uint32_t* code, size_t bytes) { return pixel_module(std::vector<uint32_t>(code, code + bytes / 4)); };
        gx_frag = as_built(kGxFrag, sizeof kGxFrag);
        gx_frag_depth = as_built(kGxFragDepth, sizeof kGxFragDepth);
        gx_frag_early = as_built(kGxFragEarlyZ, sizeof kGxFragEarlyZ);
        static constexpr struct {
            const uint32_t* code;
            size_t bytes;
        } kStages[16] = {{kGxFragStages1, sizeof kGxFragStages1}, {kGxFragStages2, sizeof kGxFragStages2}, {kGxFragStages3, sizeof kGxFragStages3}, {kGxFragStages4, sizeof kGxFragStages4}, {kGxFragStages5, sizeof kGxFragStages5}, {kGxFragStages6, sizeof kGxFragStages6}, {kGxFragStages7, sizeof kGxFragStages7}, {kGxFragStages8, sizeof kGxFragStages8}, {kGxFragStages9, sizeof kGxFragStages9}, {kGxFragStages10, sizeof kGxFragStages10}, {kGxFragStages11, sizeof kGxFragStages11}, {kGxFragStages12, sizeof kGxFragStages12}, {kGxFragStages13, sizeof kGxFragStages13}, {kGxFragStages14, sizeof kGxFragStages14}, {kGxFragStages15, sizeof kGxFragStages15}, {kGxFragStages16, sizeof kGxFragStages16}};
        for (unsigned i = 0; i < 16; ++i) gx_frag_stages[i] = as_built(kStages[i].code, kStages[i].bytes);
        // With centroid inputs (with_centroid): for multisampled draws; the cover modules are only ever that.
        const auto centroid = [&](const uint32_t* code, size_t bytes) {
            return pixel_module(with_centroid(code, bytes));
        };
        gx_frag_ms = centroid(kGxFrag, sizeof kGxFrag);
        gx_frag_depth_ms = centroid(kGxFragDepth, sizeof kGxFragDepth);
        for (unsigned i = 0; i < 16; ++i) gx_frag_stages_ms[i] = centroid(kStages[i].code, kStages[i].bytes);
        gx_frag_cover = centroid(kGxFragCoverage, sizeof kGxFragCoverage);
        gx_frag_early_ms = centroid(kGxFragEarlyZ, sizeof kGxFragEarlyZ);
        gx_frag_early_cover = centroid(kGxFragEarlyZCoverage, sizeof kGxFragEarlyZCoverage);
        static constexpr struct {
            const uint32_t* code;
            size_t bytes;
        } kCover[kCoverStages] = {{kGxFragCoverStages1, sizeof kGxFragCoverStages1}, {kGxFragCoverStages2, sizeof kGxFragCoverStages2},
                                  {kGxFragCoverStages3, sizeof kGxFragCoverStages3}, {kGxFragCoverStages4, sizeof kGxFragCoverStages4}};
        for (unsigned i = 0; i < kCoverStages; ++i) gx_frag_cover_stages[i] = centroid(kCover[i].code, kCover[i].bytes);
        fs_vert = module(gpu.device, kFullscreenVert, sizeof kFullscreenVert);
        clear_frag = module(gpu.device, kClearFrag, sizeof kClearFrag);
        copy_frag = module(gpu.device, kCopyFrag, sizeof kCopyFrag);
        // Layouts.
        VkDescriptorSetLayoutBinding b0{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 1;
        li.pBindings = &b0;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &states_layout), "vkCreateDescriptorSetLayout");
        VkDescriptorSetLayoutBinding b1{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        li.pBindings = &b1;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &textures_layout), "vkCreateDescriptorSetLayout");
        VkDescriptorSetLayoutBinding b2{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        li.pBindings = &b2;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &copy_set_layout), "vkCreateDescriptorSetLayout");
        const VkDescriptorSetLayout gx_sets[] = {states_layout, textures_layout};
        VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = gx_sets;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &gx_layout), "vkCreatePipelineLayout");
        VkPushConstantRange fpr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FullscreenPush)};
        pli.setLayoutCount = 0;
        pli.pPushConstantRanges = &fpr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &clear_layout), "vkCreatePipelineLayout");
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &copy_set_layout;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &copy_layout), "vkCreatePipelineLayout");
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &efb_sampler), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;  // depth: many GPUs can't filter D32
        check(vkCreateSampler(gpu.device, &sci, nullptr, &efb_depth_sampler), "vkCreateSampler");
        // First use: the EFB in GENERAL, cleared; the white texture filled.
        one_time([&](VkCommandBuffer cmd) {
            host::transition(cmd, efb.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, efb_depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
            host::transition(cmd, white.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            const VkClearColorValue black{{0, 0, 0, 1}}, one{{1, 1, 1, 1}};
            const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
            vkCmdClearColorImage(cmd, white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &one, 1, &all);
            const VkClearDepthStencilValue far{1.0f, 0};
            const VkImageSubresourceRange d{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
            vkCmdClearDepthStencilImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &d);
            host::transition(cmd, white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            clear_samples(cmd, efb_ms, efb_depth_ms, &black);
        });
        start_warmup();
    }

    template <class F>
    void one_time(F&& record) {
        Slot& s = slots[0];
        host::wait_fence(gpu.device, s.fence, "a frame");
        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        check(vkBeginCommandBuffer(s.cmd, &bi), "vkBeginCommandBuffer");
        record(s.cmd);
        check(vkEndCommandBuffer(s.cmd), "vkEndCommandBuffer");
        submit(s);
    }

    std::atomic<LoseAt> lose_at{LoseAt::never};  // (Renderer::lose_device)
    void submit(Slot& s) {
        VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = s.cmd;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        host::queue_submit(gpu, si, s.fence, [this] { give_back_spares(); });
        if (lose_at.load(std::memory_order_relaxed) == LoseAt::submit) [[unlikely]] lose_at = LoseAt::never, check(VK_ERROR_DEVICE_LOST, "vkQueueSubmit2");
    }

    VkPipeline make_pipeline(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout, bool vertices, VkPrimitiveTopology topology,
                             const VkPipelineColorBlendAttachmentState& blend, bool depth, bool depth_dynamic, int logic_op = -1,
                             bool line_width_dynamic = false, const VkSpecializationInfo* fs_constants = nullptr,
                             bool small_vertices = false, bool blend_dynamic = false, uint32_t samples_here = 1) {
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", fs_constants}};
        VkVertexInputBindingDescription binds[2] = {{0, sizeof(gx::Vertex), VK_VERTEX_INPUT_RATE_VERTEX},
                                                    {1, 0, VK_VERTEX_INPUT_RATE_VERTEX}};  // binding 1: zeros, stride 0
        std::vector<VkVertexInputAttributeDescription> attrs = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, pos)},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, normal)},
            {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, tangent)},
            {3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, binormal)},
            {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::Vertex, color0)},
            {5, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::Vertex, color1)},
        };
        for (uint32_t i = 0; i < 8; ++i)
            attrs.push_back({6 + i, 0, VK_FORMAT_R32G32_SFLOAT, uint32_t(offsetof(gx::Vertex, uv) + 8 * i)});
        attrs.push_back({14, 0, VK_FORMAT_R32G32B32_UINT, offsetof(gx::Vertex, matrices)});
        if (small_vertices) {  // gx::SmallVertex; what it lacks reads zeros
            binds[0].stride = sizeof(gx::SmallVertex);
            attrs = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::SmallVertex, pos)},
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::SmallVertex, normal)},
                {2, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
                {3, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
                {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::SmallVertex, color0)},
                {5, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::SmallVertex, color1)},
            };
            for (uint32_t i = 0; i < gx::kSmallUvs; ++i)
                attrs.push_back({6 + i, 0, VK_FORMAT_R32G32_SFLOAT, uint32_t(offsetof(gx::SmallVertex, uv) + 8 * i)});
            for (uint32_t i = gx::kSmallUvs; i < 8; ++i) attrs.push_back({6 + i, 1, VK_FORMAT_R32G32_SFLOAT, 0});
            attrs.push_back({14, 0, VK_FORMAT_R32G32B32_UINT, offsetof(gx::SmallVertex, matrices)});
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (vertices) {
            vi.vertexBindingDescriptionCount = small_vertices ? 2 : 1;
            vi.pVertexBindingDescriptions = binds;
            vi.vertexAttributeDescriptionCount = uint32_t(attrs.size());
            vi.pVertexAttributeDescriptions = attrs.data();
        }
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topology;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VkSampleCountFlagBits(samples_here);
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = depth;
        ds.depthWriteEnable = depth;
        ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        if (logic_op >= 0) {
            cb.logicOpEnable = VK_TRUE;
            cb.logicOp = VkLogicOp(logic_op);  // GX numbers its logic ops as Vulkan does
        }
        std::vector<VkDynamicState> dyn = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        if (line_width_dynamic) dyn.push_back(VK_DYNAMIC_STATE_LINE_WIDTH);
        if (blend_dynamic) {
            dyn.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT);
            dyn.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT);
            dyn.push_back(VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT);
            if (gpu.dynamic_logic) {
                dyn.push_back(VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT);
                dyn.push_back(VK_DYNAMIC_STATE_LOGIC_OP_EXT);
            }
        }
        if (depth_dynamic) {  // the GX pipelines
            dyn.insert(dyn.end(), {VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
                                   VK_DYNAMIC_STATE_DEPTH_COMPARE_OP});
            dyn.push_back(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY);  // list or strip (Vulkan 1.3: within the class)
        }
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = uint32_t(dyn.size());
        dy.pDynamicStates = dyn.data();
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &kColor;
        ri.depthAttachmentFormat = depth ? depth_format : VK_FORMAT_UNDEFINED;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dy;
        pci.layout = layout;
        VkPipeline p;
        check(vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &p), "vkCreateGraphicsPipelines");
        return p;
    }

    // Whether a draw blends by the first source's alpha (gx.frag's flag 1): the TEV's is then written
    // and not constant destination alpha. With dual-source blending the blend reads the second
    // source's under a constant, which is kept.
    bool blends_by_first(const gx::PipelineKey& k) const {
        const auto first = [this](uint8_t factor) {
            if (!gpu.dual_source) factor = single_source(factor);
            return factor == VK_BLEND_FACTOR_SRC_ALPHA || factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        };
        return k.blend && (first(k.src) || first(k.dst));
    }

    // The blend state for a key, and its logic op (-1: none, or approximated
    // by blending where the GPU has no logic ops).
    VkPipelineColorBlendAttachmentState blend_for(const gx::PipelineKey& k, int& logic) const {
        VkPipelineColorBlendAttachmentState b{};
        b.blendEnable = k.blend;
        b.srcColorBlendFactor = VkBlendFactor(k.src);
        b.dstColorBlendFactor = VkBlendFactor(k.dst);
        b.colorBlendOp = VkBlendOp(k.op);
        b.srcAlphaBlendFactor = VkBlendFactor(k.src_alpha);
        b.dstAlphaBlendFactor = VkBlendFactor(k.dst_alpha);
        b.alphaBlendOp = VkBlendOp(k.op_alpha);
        b.colorWriteMask = k.write_mask;
        if (!gpu.dual_source && (single_source(k.src) != k.src || single_source(k.dst) != k.dst)) {
            // (The TEV's alpha is then the first source's, and the constant is lost: blends_by_first.)
            b.srcColorBlendFactor = VkBlendFactor(single_source(k.src));
            b.dstColorBlendFactor = VkBlendFactor(single_source(k.dst));
            static bool said = false;
            if (k.blend) approximated(said, "constant destination alpha under a blend that reads the source's alpha keeps the source's: this GPU has no dual-source blending");
        }
        logic = -1;
        if (k.logic) {
            const unsigned op = k.logic - 1u;
            if (gpu.logic_op) {
                logic = int(op);
                b.blendEnable = VK_FALSE;
            } else {
                static bool said = false;
                approximated(said, "logic ops are approximated with blending: this GPU has none");
                const LogicBlend& l = kLogicBlend[op];
                b.blendEnable = l.blend;
                b.srcColorBlendFactor = b.srcAlphaBlendFactor = l.src;
                b.dstColorBlendFactor = b.dstAlphaBlendFactor = l.dst;
                b.colorBlendOp = b.alphaBlendOp = l.subtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
            }
        }
        return b;
    }

    // With dynamic blend state (Gpu::dynamic_blend), the part of a key that
    // still needs a pipeline of its own: the blend (and the logic op, where
    // it's dynamic too or only approximated by blending) is set per draw.
    gx::PipelineKey base_key(gx::PipelineKey k) const {
        if (!gpu.dynamic_blend) return k;
        k.blend = k.src = k.dst = k.src_alpha = k.dst_alpha = k.op = k.op_alpha = 0;
        k.write_mask = 0xF;
        if (!gpu.logic_op || gpu.dynamic_logic) k.logic = 0;
        return k;
    }
    // Set a draw's blend state on the command buffer (dynamic blend only).
    void set_dynamic_blend(VkCommandBuffer cmd, const gx::PipelineKey& k) {
        int logic;
        const VkPipelineColorBlendAttachmentState b = blend_for(k, logic);
        const VkBool32 enable = b.blendEnable;
        vkCmdSetColorBlendEnableEXT(cmd, 0, 1, &enable);
        const VkColorBlendEquationEXT eq{b.srcColorBlendFactor, b.dstColorBlendFactor, b.colorBlendOp,
                                         b.srcAlphaBlendFactor, b.dstAlphaBlendFactor, b.alphaBlendOp};
        vkCmdSetColorBlendEquationEXT(cmd, 0, 1, &eq);
        const VkColorComponentFlags mask = b.colorWriteMask;
        vkCmdSetColorWriteMaskEXT(cmd, 0, 1, &mask);
        if (gpu.dynamic_logic) {
            vkCmdSetLogicOpEnableEXT(cmd, logic >= 0);
            if (logic >= 0) vkCmdSetLogicOpEXT(cmd, VkLogicOp(logic));
        }
    }

    // A GX pipeline: the ubershader's, or specialised to `shape`, drawing `n` samples a pixel (thread-safe).
    VkPipeline build_gx(const gx::PipelineKey& k, const gx::ShapeWords* shape, uint32_t n) {
        if (lose_at.load(std::memory_order_relaxed) == LoseAt::pipeline) [[unlikely]] check(VK_ERROR_DEVICE_LOST, "vkCreateGraphicsPipelines");
        int logic;
        VkPipelineColorBlendAttachmentState b = blend_for(k, logic);
        if (gpu.dynamic_blend && gpu.dynamic_logic) logic = 0;  // logic op enable and op are dynamic: any value
        static constexpr VkPrimitiveTopology kTopology[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
        // Specialisation: constants 1-70 are the shape's words (constant 0, the
        // switch, is fixed on in the specialised modules; an entry for it is ignored),
        // 73 the samples (the cover modules').
        constexpr uint32_t kCount = 1 + gx::kShapeWords;
        uint32_t values[kCount + 1];
        VkSpecializationMapEntry entries[kCount + 1];
        VkSpecializationInfo info{};
        if (shape) {
            values[0] = 1;
            for (uint32_t i = 0; i < gx::kShapeWords; ++i) values[1 + i] = (*shape)[i];
            for (uint32_t i = 0; i < kCount; ++i) entries[i] = {i, uint32_t(i * sizeof(uint32_t)), sizeof(uint32_t)};
            info = {kCount, entries, sizeof values, values};
        }
        // Multisampled, a draw whose alpha test can fail (by its shape; the ubershader's, any) makes
        // the test for each sample (gx.frag's COVERAGE): a cut-out's edges smoothed as a polygon's,
        // the TEV still run once a pixel. Z-texture depth writers (rare) keep the plain test.
        const bool early = k.depth_out == gx::kDepthEarly;
        const bool cover = n > 1 && k.depth_out != gx::kDepthFromShader && (k.depth_out == 0 || early_cover()) &&
                           (early || !shape || !gx::alpha_test_always_passes((*shape)[gx::kShapeWords - 1]));
        if (cover) {
            values[kCount] = n;
            entries[kCount] = {73, uint32_t(kCount * sizeof(uint32_t)), sizeof(uint32_t)};
            info = shape ? VkSpecializationInfo{kCount + 1, entries, sizeof values, values} : VkSpecializationInfo{1, entries + kCount, sizeof values, values};
        }
        const unsigned stages = shape ? (((*shape)[0] >> 10) & 15) : 0;  // (less one)
        const VkShaderModule fs = early ? cover ? gx_frag_early_cover : n > 1 ? gx_frag_early_ms : gx_frag_early
                                  : cover ? shape && stages < kCoverStages ? gx_frag_cover_stages[stages] : gx_frag_cover
                                  : n > 1 ? shape ? gx_frag_stages_ms[stages] : k.depth_out ? gx_frag_depth_ms : gx_frag_ms
                                  : shape ? gx_frag_stages[stages] : k.depth_out ? gx_frag_depth : gx_frag;
        return make_pipeline(gx_vert, fs, gx_layout, true, kTopology[k.topology], b, true, true, logic,
                             k.topology == 1 && gpu.wide_lines, shape || cover ? &info : nullptr, k.small_vertices != 0, gpu.dynamic_blend, n);
    }

    // pipelines.keys records: a kind byte (0 the ubershader's, 1 specialised),
    // the key, and for 1 the shape's words.
    static constexpr char kKeysMagic[8] = {'P', 'O', 'P', 'K', 'E', 'Y', 'S', '1'};
    static constexpr size_t kKeysHeader = sizeof kKeysMagic + 8;
    void remember(bool uber, const gx::PipelineKey& k, uint32_t shape) {
        if (keys_path.empty()) return;
        std::lock_guard lock(spec_lock);
        keys_waiting.store(true, std::memory_order_relaxed);
        keys_new.push_back(uber ? 0 : 1);
        const auto* kb = reinterpret_cast<const uint8_t*>(&k);
        keys_new.insert(keys_new.end(), kb, kb + sizeof k);
        if (!uber) {
            const gx::ShapeWords w = gx::shape_words(shape);
            const auto* wb = reinterpret_cast<const uint8_t*>(w.data());
            keys_new.insert(keys_new.end(), wb, wb + sizeof w);
        }
    }
    // Queue every remembered pipeline (records after the header).
    void queue_remembered(const uint8_t* p, size_t n, std::deque<Job>& uber, std::deque<Job>& spec) {
        const size_t one = 1 + sizeof(gx::PipelineKey);
        while (n >= one) {
            const uint8_t kind = p[0];
            gx::PipelineKey k;
            std::memcpy(&k, p + 1, sizeof k);
            // A record cut short (the program stopped, or the disk full, mid-append) puts every one
            // appended after it out of step: its fields would index the tables here (kTopology,
            // kLogicBlend) and reach Vulkan as invalid enums. Stop there, keeping what came before.
            const auto factor = [](uint8_t f) { return f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; };  // (SRC1: constant destination alpha)
            if (k.topology >= 3 || k.blend > 1 || !factor(k.src) || !factor(k.dst) || !factor(k.src_alpha) || !factor(k.dst_alpha) ||
                k.op > VK_BLEND_OP_MAX || k.op_alpha > VK_BLEND_OP_MAX || k.write_mask > 15 || k.logic > 16 || k.depth_out > gx::kDepthEarly ||
                k.small_vertices > 1)
                return;
            k = base_key(k);
            if (kind == 0) {
                if (uber_requested.insert({k, samples}).second) uber.push_back({true, {k, 0, samples}});
                p += one, n -= one;
            } else if (kind == 1 && n >= one + sizeof(gx::ShapeWords)) {
                gx::ShapeWords w;
                std::memcpy(w.data(), p + one, sizeof w);
                const SpecKey key{k, gx::intern_shape(w), samples};
                if (k.depth_out != gx::kDepthFromShader && requested.insert(key).second) spec.push_back({false, key});
                p += one + sizeof w, n -= one + sizeof w;
            } else {
                return;  // damaged: keep what was read
            }
        }
    }
    static bool keys_header_ok(const uint8_t* p, size_t n) {
        uint32_t key_size, words;
        if (n < kKeysHeader || std::memcmp(p, kKeysMagic, sizeof kKeysMagic) != 0) return false;
        std::memcpy(&key_size, p + 8, 4);
        std::memcpy(&words, p + 12, 4);
        return key_size == sizeof(gx::PipelineKey) && words == gx::kShapeWords;
    }

    // The ubershader's pipelines a draw can't do without, built before the first frame (and again
    // for a new multisample count): each is a separate driver compile, 60-70 ms with the driver's
    // cache empty, and one after another the 18 took 1.1-1.3 s. Built side by side on up to
    // `uber_threads` threads (build_gx is thread-safe; the pipeline cache is internally synchronised).
    // PUNCHOUT_UBER_THREADS=n sets how many (1: one after another, as before).
    unsigned uber_threads(size_t jobs) const {
        const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
        unsigned n = std::clamp(cores > 2 ? cores - 2 : 1u, 1u, 8u);
        if (const auto w = rt::env_integer<int>("PUNCHOUT_UBER_THREADS")) n = static_cast<unsigned>(std::clamp(*w, 1, 16));
        return static_cast<unsigned>(std::min<size_t>(n, std::max<size_t>(jobs, 1)));
    }
    // Runs make(i) for i < n on up to uber_threads(n) threads (the calling thread one of them). A device lost on
    // any of them is said by the calling thread, once the others have ended.
    template <class F>
    void in_parallel(size_t n, const F& make) {
        const unsigned threads = uber_threads(n);
        if (threads <= 1) {
            for (size_t i = 0; i < n; ++i) make(i);
            return;
        }
        std::atomic<size_t> next{0};
        std::atomic<const char*> lost{nullptr};
        const auto work = [&] {
            const bool before = host::throw_lost(true);
            try {
                for (size_t i; !lost && (i = next.fetch_add(1)) < n;) make(i);
            } catch (const host::DeviceLost& l) {
                lost = l.call;
            }
            host::throw_lost(before);
        };
        std::vector<std::thread> helpers;
        try {
            for (unsigned t = 1; t < threads; ++t) helpers.push_back(rt::start_thread(work));
        } catch (const std::system_error&) {  // (no more threads to be had: those there are, and this one)
        }
        work();
        for (std::thread& t : helpers) t.join();
        if (lost) check(VK_ERROR_DEVICE_LOST, lost);
    }
    // The ubershader's pipelines for `keys`, and with them the fixed pipelines a frame can't do
    // without that were made the first time one was needed, on the drawing thread: the clears of
    // colour only or alpha only (each with and without depth) and the copy shader's, at one sample
    // and at `n_samples`. With the driver's cache empty each was a 60-90 ms frame the first time
    // a scene cleared that way.
    std::vector<VkPipeline> build_ubers(const std::vector<gx::PipelineKey>& keys, uint32_t n_samples) {
        std::vector<VkPipeline> out(keys.size(), VK_NULL_HANDLE);
        struct Fixed {
            VkPipeline* to;
            unsigned clear_mask;  // 0: the copy shader's
            uint32_t samples_here;
            VkPipeline made;
        };
        std::vector<Fixed> fixed;
        for (unsigned mask : {7u, 8u})
            for (bool depth : {false, true}) {
                VkPipeline& p = clear_pipelines[mask | (depth ? 16u : 0u) | n_samples << 8];
                if (!p) fixed.push_back({&p, mask, n_samples, VK_NULL_HANDLE});
            }
        for (uint32_t n : {1u, n_samples}) {
            VkPipeline& p = copy_pipelines[n];
            if (!p && (fixed.empty() || fixed.back().to != &p)) fixed.push_back({&p, 0, n, VK_NULL_HANDLE});
        }
        in_parallel(keys.size() + fixed.size(), [&](size_t i) {
            if (i < keys.size()) {
                out[i] = build_gx(keys[i], nullptr, n_samples);
                return;
            }
            Fixed& f = fixed[i - keys.size()];
            f.made = f.clear_mask ? make_clear_pipeline(f.clear_mask, f.samples_here) : make_copy_pipeline(f.samples_here);
        });
        for (Fixed& f : fixed) *f.to = f.made;
        return out;
    }

    // Start-up: the workers, then everything remembered queued for them (the
    // ubershader's pipelines first: draws need them; then the shapes).
    void start_warmup() {
        if (specialize == Specialize::kOff) return;
        keys_path = host::user_folder() / "pipelines.keys";
        std::deque<Job> uber, spec;
        if (keys_header_ok(kPipelineSeed, sizeof kPipelineSeed))
            queue_remembered(kPipelineSeed + kKeysHeader, sizeof kPipelineSeed - kKeysHeader, uber, spec);
        std::vector<uint8_t> file;
        if (FILE* f = rt::open_file(keys_path, "rb")) {
            uint8_t buf[65536];
            for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) file.insert(file.end(), buf, buf + n);
            std::fclose(f);
        }
        if (keys_header_ok(file.data(), file.size())) {
            queue_remembered(file.data() + kKeysHeader, file.size() - kKeysHeader, uber, spec);
        } else {  // none yet, or from another build: start it again
            std::error_code ec;
            std::filesystem::remove(keys_path, ec);
            std::lock_guard lock(spec_lock);
            keys_waiting.store(true, std::memory_order_relaxed);
            keys_new.assign(kKeysMagic, kKeysMagic + sizeof kKeysMagic);
            const uint32_t key_size = sizeof(gx::PipelineKey), words = gx::kShapeWords;
            keys_new.insert(keys_new.end(), reinterpret_cast<const uint8_t*>(&key_size), reinterpret_cast<const uint8_t*>(&key_size) + 4);
            keys_new.insert(keys_new.end(), reinterpret_cast<const uint8_t*>(&words), reinterpret_cast<const uint8_t*>(&words) + 4);
        }
        if (gpu.dynamic_blend) {
            // Blend states are set per draw: the few pipelines left (each
            // topology, each depth kind, either vertex layout) are all
            // built now, so no draw ever waits for one.
            for (uint8_t topology = 0; topology < 3; ++topology)
                for (uint8_t depth_out = 0; depth_out <= gx::kDepthEarly; ++depth_out)
                    for (uint8_t small = 0; small < 2; ++small) {
                        gx::PipelineKey k{};
                        k.topology = topology, k.depth_out = depth_out, k.small_vertices = small;
                        k = base_key(k);
                        if (uber_requested.insert({k, samples}).second) uber.push_back({true, {k, 0, samples}});
                    }
        }
        rt::log("pipelines: %llu of the ubershader's and %llu specialised remembered, compiling as the game starts",
                static_cast<unsigned long long>(uber.size()), static_cast<unsigned long long>(spec.size()));
        if (specialize == Specialize::kSync) {  // PUNCHOUT_SPECIALIZE_SYNC (the tests): each when first drawn, as before
            uber_requested.clear();
            requested.clear();
            return;
        }
        // The ubershader's now, before the first frame (a draw can't do without
        // one): a dozen or so, milliseconds each from the driver's cache after
        // the first run. The specialised ones go to the workers.
        // They used to be built here, in the constructor, so the game's boot (the menu, the guest's
        // start, its first display lists: several hundred ms) only began once they were done. Now a
        // thread builds them while the boot goes on, and the first frame waits for what is left
        // (finish_boot_ubers). PUNCHOUT_UBER_AT_START=1: here, as before.
        std::vector<gx::PipelineKey> uber_keys;
        for (const Job& j : uber) uber_keys.push_back(j.key.k);
        boot_started = std::chrono::steady_clock::now();
        auto build = [this, uber_keys, queued = std::move(spec)]() mutable {
            boot_built = build_ubers(uber_keys, samples);
            boot_keys = std::move(uber_keys);
            boot_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - boot_started).count();
            {
                std::lock_guard lock(spec_lock);
                spec_queue.insert(spec_queue.end(), queued.begin(), queued.end());
            }
            spec_wake.notify_all();
        };
        // (build_ubers' map slots for the fixed pipelines are made here, on this thread: the boot
        // thread then only writes through them, and the maps aren't touched until it is joined.)
        for (unsigned mask : {7u, 8u})
            for (bool depth : {false, true}) clear_pipelines[mask | (depth ? 16u : 0u) | samples << 8];
        (void)copy_pipelines[1];
        (void)copy_pipelines[samples];
        if (rt::env_integer<int>("PUNCHOUT_UBER_AT_START").value_or(0) == 1) {
            build();
            finish_boot_ubers();
        } else {
            try {
                boot_ubers = rt::start_thread([this, build]() mutable {
                    host::throw_lost(true);
                    try {
                        build();
                    } catch (const host::DeviceLost& l) {
                        boot_lost = l.call;  // (said by the drawing thread, finish_boot_ubers)
                    }
                });
            } catch (const std::system_error&) {  // (no thread to be had: here, then)
                build();
                finish_boot_ubers();
            }
        }
    }
    // The boot thread's ubershader pipelines, taken in (waited for if it hasn't finished): before
    // the first frame, an MSAA change or the end. Main thread.
    std::thread boot_ubers;
    std::vector<gx::PipelineKey> boot_keys;
    std::vector<VkPipeline> boot_built;
    std::chrono::steady_clock::time_point boot_started;
    double boot_ms = 0;
    bool boot_taken = false;
    const char* boot_lost = nullptr;  // the call that lost the device there
    void finish_boot_ubers(bool ending = false) {
        if (boot_taken) return;
        const auto w0 = std::chrono::steady_clock::now();
        const bool waited = boot_ubers.joinable();
        if (waited) boot_ubers.join();
        boot_taken = true;
        if (boot_lost && !ending) check(VK_ERROR_DEVICE_LOST, boot_lost);
        if (boot_built.empty()) return;
        for (size_t i = 0; i < boot_built.size(); ++i) pipelines[{boot_keys[i], samples}] = boot_built[i];
        ++pipelines_version;
        const double wait_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
        rt::log("pipelines: the ubershader's %zu built in %.0f ms (%u at once)%s, the first frame waited %.0f ms for them", boot_built.size(),
                boot_ms, uber_threads(boot_built.size()), waited ? " while the game started" : "", wait_ms);
        boot_built.clear(), boot_keys.clear();
    }

    // The pipeline for a draw: specialised if ready, else the ubershader's
    // while a worker compiles it.
    // The last draw's answer, reused while nothing new was made: most draws
    // share their neighbour's pipeline, and the maps compare whole keys.
    struct LastPipeline {
        gx::PipelineKey raw{};
        uint32_t shape = ~0u;
        uint64_t version = ~0ull;
        VkPipeline p = VK_NULL_HANDLE;
        bool specialized = false;
    } last_pipeline;
    uint64_t pipelines_version = 0;  // bumped whenever a pipeline is added to either map

    VkPipeline gx_pipeline(const gx::PipelineKey& raw, uint32_t shape) {
        LastPipeline& lp = last_pipeline;
        if (lp.version == pipelines_version && lp.shape == shape && std::memcmp(&lp.raw, &raw, sizeof raw) == 0 &&
            specialize_on == lp_specialize_on) {
            ++draws_total;
            if (lp.specialized) ++draws_specialized;
            return lp.p;
        }
        const uint64_t specialized_before = draws_specialized;
        VkPipeline p = gx_pipeline_lookup(raw, shape);
        lp = {raw, shape, pipelines_version, p, draws_specialized != specialized_before};
        lp_specialize_on = specialize_on;
        return p;
    }
    bool lp_specialize_on = true;

    VkPipeline gx_pipeline_lookup(const gx::PipelineKey& raw, uint32_t shape) {
        ++draws_total;
        const gx::PipelineKey k = base_key(raw);
        if (specialize != Specialize::kOff && specialize_on && k.depth_out != gx::kDepthFromShader) {  // depth-writing draws (rare) keep the ubershader
            const SpecKey key{k, shape, samples};
            if (auto it = specialized.find(key); it != specialized.end()) {
                ++draws_specialized;
                return it->second;
            }
            if (specialize == Specialize::kSync) {
                const gx::ShapeWords w = gx::shape_words(shape);
                ++draws_specialized;
                if (requested.insert(key).second) remember(false, raw, shape);
                ++pipelines_version;
                return specialized[key] = build_gx(k, &w, samples);
            }
            if (requested.insert(key).second) {
                remember(false, raw, shape);
                std::lock_guard lock(spec_lock);
                spec_urgent.push_back(key);  // new and on screen now: ahead of the queue
                promoted.insert(key);
                spec_wake.notify_one();
            } else if (promoted.insert(key).second) {  // queued (remembered), not ready yet: needed now
                std::lock_guard lock(spec_lock);
                spec_urgent.push_back(key);
                spec_wake.notify_one();
            }
        }
        auto& p = pipelines[{k, samples}];
        if (!p) {
            take_done();  // a worker may have just finished it
            if (!p) {     // new to every run so far (or not reached yet): compile it here
                const auto t0 = std::chrono::steady_clock::now();
                p = build_gx(k, nullptr, samples);
                ++pipelines_version;
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                ++stalls, stall_ms += ms;
                if (stalls <= 64)
                    rt::log("pipelines: the ubershader's pipeline for a new blend state compiled on the drawing thread in %.0f ms", ms);
                if (uber_requested.insert({k, samples}).second) remember(true, raw, 0);
            }
        }
        return p;
    }

    // A worker: compiles queued pipelines, in order. Only the first `warm_workers` take the
    // remembered ones queued at start (spec_queue); every worker takes the shapes a draw is waiting
    // for (spec_urgent). With all eight on the 600 remembered at a first start (no pipelines.bin:
    // a new install, a new driver), each pipeline took 12 ms instead of 5 (the driver's compiles
    // contending) and the first seconds' frames hitched: the worst 112-149 ms, the 1% low 11-13 fps,
    // against 41-45 ms and 24-30 fps with two (two offscreen boots each, the same build).
    // PUNCHOUT_PIPELINE_WARM_WORKERS=n changes the two. Ten seconds after the start the others join
    // in: with the driver's own cache empty too (a new driver; measured with it moved to an empty
    // folder) each pipeline took 630-860 ms, two workers had 62 of the 600 after 20 s (three
    // minutes for all), eight 218, and the first seconds hitched alike either way (worst 98-99 ms).
    void compile_specialized(unsigned index) {
        set_this_thread_priority(Priority::background);  // the ubershaders cover it meanwhile
        host::throw_lost(true);
        try {
            compile_queued(index);
        } catch (const host::DeviceLost&) {  // (the drawing thread says it, at its next call)
        }
    }
    void compile_queued(unsigned index) {
        bool warms = index < warm_workers;
        for (;;) {
            Job job;
            {
                std::unique_lock lock(spec_lock);
                bool found = false;
                while (!found) {
                    const auto ready = [&] { return spec_quit || (warms && !spec_queue.empty()) || !spec_urgent.empty(); };
                    if (warms || all_warm_at == std::chrono::steady_clock::time_point::max()) {
                        spec_wake.wait(lock, ready);
                    } else if (!spec_wake.wait_until(lock, all_warm_at, ready)) {  // (its ten seconds are up)
                        warms = true;
                        continue;
                    }
                    if (spec_quit) return;
                    if (!spec_urgent.empty()) {
                        job = {false, spec_urgent.front()};
                        spec_urgent.pop_front();
                    } else {
                        job = spec_queue.front();
                        spec_queue.pop_front();
                    }
                    found = job.uber || spec_started.insert(job.key).second;  // the other copy of a promoted one: skip
                }
            }
            const auto t0 = std::chrono::steady_clock::now();
            VkPipeline p;
            if (job.uber) {
                p = build_gx(job.key.k, nullptr, job.key.samples);
            } else {
                const gx::ShapeWords w = gx::shape_words(job.key.shape);
                p = build_gx(job.key.k, &w, job.key.samples);
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::lock_guard lock(spec_lock);
            if (job.uber) {
                uber_done.push_back({{job.key.k, job.key.samples}, p});
            } else {
                spec_done.push_back({job.key, p});
                spec_ms += ms;
                ++spec_count;
            }
        }
    }

    // Main thread: take what the workers finished.
    void take_done() {
        std::lock_guard lock(spec_lock);
        if (!spec_done.empty() || !uber_done.empty()) ++pipelines_version;
        for (auto& [k, p] : spec_done) specialized[k] = p;
        spec_done.clear();
        for (auto& [k, p] : uber_done) {
            VkPipeline& mine = pipelines[k];
            if (mine) vkDestroyPipeline(gpu.device, p, nullptr);  // the drawing thread got there first
            else mine = p;
        }
        uber_done.clear();
    }

    // Main thread, each frame: take what the workers finished; now and then
    // have the cache and the new keys written, so the next run starts with
    // them compiled.
    void collect_specialized() {
        take_done();
        const size_t have = specialized.size() + pipelines.size();
        const bool new_keys = keys_waiting.load(std::memory_order_relaxed);
        if (!cache_path.empty() && !saves_off.load(std::memory_order_relaxed) &&
            (have > cache_saved_at || new_keys || save_retry.load(std::memory_order_relaxed))) {
            const auto now = std::chrono::steady_clock::now();
            const bool cache_due = (have > cache_saved_at || save_retry.load(std::memory_order_relaxed)) && now - last_save > save_every;
            if (cache_due || (new_keys && now - last_keys > std::chrono::seconds(20))) {
                last_keys = now;
                if (cache_due) {
                    last_save = now;
                    save_every = std::min(save_every * 2, std::chrono::seconds(320));
                    cache_saved_at = have;
                }
                std::lock_guard lock(spec_lock);
                save_cache_too |= cache_due;
                keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
                keys_new.clear();
                keys_waiting.store(false, std::memory_order_relaxed);
                save_wanted = true;
                save_wake.notify_all();
            }
        }
        if (frames % 600 == 0 && draws_total)
            rt::log("pipelines: %llu specialised (%.0f ms each to compile), %llu compiling; %.0f%% of draws specialised (last 600 frames); "
                    "%llu compiled on the drawing thread (%.0f ms in all)",
                    static_cast<unsigned long long>(specialized.size()), spec_count ? spec_ms / double(spec_count) : 0.0,
                    static_cast<unsigned long long>(requested.size() - specialized.size()),
                    100.0 * double(draws_specialized) / double(draws_total), static_cast<unsigned long long>(stalls), stall_ms);
        if (frames % 600 == 0) draws_specialized = draws_total = 0;
    }

    // The saver thread: the cache (vkGetPipelineCacheData needs no lock
    // against the workers' vkCreateGraphicsPipelines) and the new keys.
    void save_loop() {
        set_this_thread_priority(Priority::background);  // never ahead of a frame
        for (;;) {
            {
                std::unique_lock lock(spec_lock);
                save_wake.wait(lock, [&] { return save_wanted || save_quit; });
            }
            // The keys are taken and written under save_io, as Renderer::save_now does at the end:
            // records taken by one and written after the other's (pipelines.keys is rewritten whole
            // with the records added, so one writer's batch was lost) never happen.
            const std::lock_guard io(save_io);
            std::vector<uint8_t> keys;
            bool quit, cache_too;
            {
                std::lock_guard lock(spec_lock);
                quit = save_quit;
                cache_too = std::exchange(save_cache_too, false) || quit;
                keys.swap(keys_to_write);
                save_wanted = false;
                save_retry.store(false, std::memory_order_relaxed);
            }
            if (!saves_off.load(std::memory_order_relaxed)) {
                const auto [keys_written, cache_written] = save_now(keys, cache_too, quit);
                std::lock_guard lock(spec_lock);
                if (save_failures.record(keys_written && cache_written)) {
                    saves_off.store(true, std::memory_order_relaxed);
                    rt::log("render: the pipelines can't be saved in %s (a read-only or full folder?): not tried again this session",
                            qilin::utf8_path(cache_path.parent_path()).c_str());
                } else if (!keys_written || !cache_written) {
                    if (!keys_written) keys_to_write.insert(keys_to_write.begin(), keys.begin(), keys.end());
                    save_retry.store(true, std::memory_order_relaxed);
                }
            }
            if (quit) return;
        }
    }
    std::pair<bool, bool> save_now(const std::vector<uint8_t>& keys, bool cache_too = true, bool last = true) {  // (under save_io)
        const bool keys_written = keys.empty() || keys_path.empty() ||
            host::cache_file::append(keys_path, {reinterpret_cast<const char*>(keys.data()), keys.size()});
        if (cache_path.empty() || !cache_too) return {keys_written, true};
        size_t size = 0;
        if (vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, nullptr) != VK_SUCCESS || size == 0)
            return {keys_written, false};
        // As large as the file's: nothing is new (a driver never drops what it was given), and the tens of megabytes
        // needn't be fetched, hashed and compared with the file's.
        const size_t whole = size;
        if (whole == cache_file_bytes) return {keys_written, true};
        // The run's last save keeps the program from ending, up to a second. For a few pipelines it isn't worth
        // that: the keys written above have the next start compile them in the background, and the cache is saved
        // with them then.
        if (last && keys_written && !keys_path.empty() && whole > cache_file_bytes &&
            whole - cache_file_bytes <= std::min(kFewPipelines, cache_file_bytes / 16)) {
            rt::log("pipelines: %zu KB of new ones left to the next start", (whole - cache_file_bytes) >> 10);
            return {true, true};
        }
        try {
            std::vector<char> data;
            data.reserve(size + sizeof(uint64_t));  // (the stamp's too: tens of megabytes aren't moved for it)
            data.resize(size);
            const VkResult result = vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, data.data());
            if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || size == 0 || size > data.size())
                return {keys_written, false};
            data.resize(size);
            const uint64_t stamp = shaders_hash();
            data.insert(data.end(), reinterpret_cast<const char*>(&stamp), reinterpret_cast<const char*>(&stamp) + sizeof stamp);
            const bool written = host::cache_file::write_sealed(cache_path, {data.data(), data.size()});
            if (written) cache_file_bytes = whole;
            return {keys_written, written};
        } catch (const std::bad_alloc&) {
            return {keys_written, false};  // (no memory for the copy just now: tried again later, and the game goes on)
        }
    }

    // The shaders this program has, at the end of its saved pipelines: a driver never drops what it was given, so the
    // pipelines of each version before stayed in the file, read at every start and written again at every save.
    static uint64_t shaders_hash() {
        static const uint64_t hash = [] {
            uint64_t h = 1469598103934665603ull;  // FNV-1a over the words
            const auto add = [&h](const uint32_t* code, size_t bytes) {
                for (size_t i = 0; i < bytes / 4; ++i) h = (h ^ code[i]) * 1099511628211ull;
            };
            add(kGxVert, sizeof kGxVert), add(kGxFrag, sizeof kGxFrag), add(kGxFragDepth, sizeof kGxFragDepth);
            add(kGxFragEarlyZ, sizeof kGxFragEarlyZ), add(kGxFragEarlyZCoverage, sizeof kGxFragEarlyZCoverage), add(kGxFragCoverage, sizeof kGxFragCoverage);
            add(kGxFragCoverStages1, sizeof kGxFragCoverStages1), add(kGxFragCoverStages2, sizeof kGxFragCoverStages2), add(kGxFragCoverStages3, sizeof kGxFragCoverStages3);
            add(kGxFragCoverStages4, sizeof kGxFragCoverStages4), add(kGxFragStages1, sizeof kGxFragStages1), add(kGxFragStages2, sizeof kGxFragStages2);
            add(kGxFragStages3, sizeof kGxFragStages3), add(kGxFragStages4, sizeof kGxFragStages4), add(kGxFragStages5, sizeof kGxFragStages5);
            add(kGxFragStages6, sizeof kGxFragStages6), add(kGxFragStages7, sizeof kGxFragStages7), add(kGxFragStages8, sizeof kGxFragStages8);
            add(kGxFragStages9, sizeof kGxFragStages9), add(kGxFragStages10, sizeof kGxFragStages10), add(kGxFragStages11, sizeof kGxFragStages11);
            add(kGxFragStages12, sizeof kGxFragStages12), add(kGxFragStages13, sizeof kGxFragStages13), add(kGxFragStages14, sizeof kGxFragStages14);
            add(kGxFragStages15, sizeof kGxFragStages15), add(kGxFragStages16, sizeof kGxFragStages16), add(kFullscreenVert, sizeof kFullscreenVert);
            add(kClearFrag, sizeof kClearFrag), add(kCopyFrag, sizeof kCopyFrag);
            return h;
        }();
        return hash;
    }

    // The pipeline cache, from disk if there (the driver checks it's its own
    // and ignores it otherwise), the workers and the saver.
    void start_specialization() {
        if (const char* u = std::getenv("PUNCHOUT_UBERSHADER"); u && *u && *u != '0') specialize = Specialize::kOff;
        // PUNCHOUT_REPLAY (os.hpp's replay): nothing compiled meanwhile to change a picture.
        if (const char* r = std::getenv("PUNCHOUT_REPLAY"); r && *r && *r != '0') specialize = Specialize::kOff;
        if (const char* s = std::getenv("PUNCHOUT_SPECIALIZE_SYNC"); s && *s && *s != '0') specialize = Specialize::kSync;
        std::vector<char> data;
        if (specialize != Specialize::kOff) {
            cache_path = host::user_folder() / "pipelines.bin";
            remove_stale_cache_temporaries(host::user_folder());
            const auto read = [&] {
                data.clear();
                if (FILE* f = rt::open_file(cache_path, "rb")) {
                    char buf[65536];
                    // (Up to 1 GB: a longer file is no cache of this game's.)
                    for (size_t n; data.size() < (1u << 30) && (n = std::fread(buf, 1, sizeof buf, f)) > 0;) data.insert(data.end(), buf, buf + n);
                    std::fclose(f);
                }
            };
            read();
            // Another card's: it stays for that one, and this one has a file of its own (a laptop's two,
            // a card chosen in the menu: each change threw the other's away, and the stutter of the first
            // start came back). Another driver's of the same card is written over.
            uint32_t header[4] = {};
            const std::string_view there = host::cache_file::unsealed({data.data(), data.size()}).value_or(std::string_view{});
            if (there.size() >= 32) std::memcpy(header, there.data(), sizeof header);
            if (header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                (header[2] != gpu.properties.vendorID || header[3] != gpu.properties.deviceID)) {
                char own[48];
                std::snprintf(own, sizeof own, "pipelines-%04x-%04x.bin", gpu.properties.vendorID, gpu.properties.deviceID);
                cache_path = host::user_folder() / own;
                read();
            }
        }
        // (Its hash first: a driver looks at the header alone, and one given damaged data may crash, at
        // every start. A file of an earlier version, without one, is taken as it is.)
        std::string_view saved = host::cache_file::unsealed({data.data(), data.size()}).value_or(std::string_view{});
        if (!data.empty() && !gpu.pipeline_cache_fits(saved.data(), saved.size())) {
            rt::log("render: the saved pipelines are another GPU's or driver's, or damaged: starting without them");
            saved = {};
        }
        if (const uint64_t stamp = shaders_hash(); !saved.empty()) {
            if (saved.size() > sizeof stamp && std::memcmp(saved.data() + saved.size() - sizeof stamp, &stamp, sizeof stamp) == 0) {
                saved.remove_suffix(sizeof stamp);
            } else {
                rt::log("render: the saved pipelines (%zu MB) are of another version's shaders: starting without them", saved.size() >> 20);
                saved = {};
            }
        }
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        ci.initialDataSize = saved.size();
        ci.pInitialData = saved.empty() ? nullptr : saved.data();
        if (vkCreatePipelineCache(gpu.device, &ci, nullptr, &pipeline_cache) != VK_SUCCESS) {
            ci.initialDataSize = 0;  // a damaged file: start empty
            ci.pInitialData = nullptr;
            check(vkCreatePipelineCache(gpu.device, &ci, nullptr, &pipeline_cache), "vkCreatePipelineCache");
        }
        cache_file_bytes = ci.initialDataSize;
        if (specialize == Specialize::kAsync) {
            // Leave a core each for the game and the drawing thread; at most 8.
            const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
            unsigned n = std::clamp(cores > 2 ? cores - 2 : 1u, 1u, 8u);
            if (const unsigned slower = qilin::host::background_cpu_count()) n = std::min(n, slower);  // (they share these: more would only take turns)
            // PUNCHOUT_PIPELINE_WORKERS=n: that many instead (1-16), to compare.
            if (const auto w = rt::env_integer<int>("PUNCHOUT_PIPELINE_WORKERS")) n = static_cast<unsigned>(std::clamp(*w, 1, 16));
            warm_workers = std::min(n, 2u);
            all_warm_at = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            if (const auto w = rt::env_integer<int>("PUNCHOUT_PIPELINE_WARM_WORKERS")) {
                warm_workers = static_cast<unsigned>(std::clamp(*w, 1, int(n)));
                all_warm_at = std::chrono::steady_clock::time_point::max();
            }
            // (No thread to be had for one: fewer, or none, and the shared shader draws in their place.)
            try {
                for (unsigned i = 0; i < n; ++i) spec_workers.push_back(rt::start_thread([this, i] { compile_specialized(i); }));
            } catch (const std::system_error&) {
                rt::log("render: only %zu of %u threads for compiling pipelines could be started", spec_workers.size(), n);
            }
        }
        // (Without its thread the pipelines are saved as the game ends: save_now.)
        if (specialize != Specialize::kOff) {
            try {
                saver = rt::start_thread([this] { save_loop(); });
            } catch (const std::system_error&) {
            }
        }
    }
    void stop_specialization() {
        {
            std::lock_guard lock(spec_lock);
            spec_quit = true;
            spec_queue.clear(), spec_urgent.clear();
            keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
            keys_new.clear();
            keys_waiting.store(false, std::memory_order_relaxed);
        }
        spec_wake.notify_all();
        for (std::thread& t : spec_workers) t.join();
        take_done();
        {
            std::lock_guard lock(spec_lock);
            save_quit = true;  // final snapshot follows the compile workers
        }
        save_wake.notify_all();
        if (saver.joinable()) saver.join();  // writes the cache and the keys a last time
        for (auto& [k, p] : specialized) vkDestroyPipeline(gpu.device, p, nullptr);
        vkDestroyPipelineCache(gpu.device, pipeline_cache, nullptr);
    }
    VkPipeline make_clear_pipeline(unsigned mask, uint32_t n) {  // (thread-safe; the depth test and write are dynamic)
        VkPipelineColorBlendAttachmentState b{};
        b.colorWriteMask = mask;
        return make_pipeline(fs_vert, clear_frag, clear_layout, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, true, true, -1, false, nullptr,
                             false, false, n);
    }
    VkPipeline make_copy_pipeline(uint32_t n) {  // (thread-safe)
        VkPipelineColorBlendAttachmentState b{};
        b.colorWriteMask = 0xF;
        return make_pipeline(fs_vert, copy_frag, copy_layout, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, false, false, -1, false, nullptr,
                             false, false, n);
    }
    // A pipeline made on the drawing thread (none should be: build_ubers makes them first), timed and said.
    template <class F>
    VkPipeline made_while_drawing(const char* what, const F& make) {
        const auto t0 = std::chrono::steady_clock::now();
        const VkPipeline p = make();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++stalls, stall_ms += ms;
        if (stalls <= 64) rt::log("pipelines: %s compiled on the drawing thread in %.0f ms", what, ms);
        return p;
    }
    VkPipeline clear_pipeline(unsigned mask, bool depth) {  // (into the EFB: its samples)
        auto& p = clear_pipelines[mask | (depth ? 16u : 0u) | samples << 8];
        if (!p) p = made_while_drawing("a clear's pipeline", [&] { return make_clear_pipeline(mask, samples); });
        return p;
    }

    VkSampler sampler(const gx::Sampler& s) {
        // The same few samplers tend to recur across different textures.
        static_assert(sizeof(gx::Sampler) == 9 && offsetof(gx::Sampler, max_aniso) == 8);
        uint64_t word;
        std::memcpy(&word, &s, sizeof word);
        const size_t bucket = ((word ^ (uint64_t(s.max_aniso) << 48)) * 0x9e3779b97f4a7c15ULL) >> 59;
        auto& recent = recent_samplers[bucket];
        if (recent.value && recent.key == s) return recent.value;

        auto& v = samplers[{s}];
        if (v) {
            recent = {s, v};
            return v;
        }
        static constexpr VkSamplerAddressMode kWrap[3] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                          VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = s.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.minFilter = s.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.mipmapMode = s.mip >= 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = kWrap[std::min<unsigned>(s.wrap_s, 2)];
        sci.addressModeV = kWrap[std::min<unsigned>(s.wrap_t, 2)];
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        // The LOD as the hardware's (and Dolphin's) rules: with mipmaps, the
        // game's bias (1/32 steps) and range, a minimum above the maximum
        // taking the maximum; without, level 0 only.
        sci.maxLod = s.mip ? float(s.max_lod) / 16.0f : 0.0f;
        sci.minLod = s.mip ? float(std::min(s.min_lod, s.max_lod)) / 16.0f : 0.0f;
        // The player's bias (set_lod_bias) on top of the game's, within what the device takes (GX's
        // own reaches -4, past the 2 a device may stop at).
        const float most = gpu.properties.limits.maxSamplerLodBias;
        sci.mipLodBias = s.mip && gpu.sampler_lod_bias ? std::clamp(float(s.lod_bias) / 32.0f + lod_bias, -most, most) : 0.0f;
        // A single level with different filters for magnifying and minifying: Vulkan clamps the
        // LOD before it chooses between them, so a range of exactly 0 always magnified (a texture
        // drawn small kept its linear filter where the game asked for nearest, or the other way).
        // A quarter of a level's range picks the minifying filter and still samples level 0.
        if (sci.maxLod == 0.0f && sci.minLod == 0.0f && sci.magFilter != sci.minFilter) {
            sci.maxLod = 0.25f;
            sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        }
        // Anisotropic filtering: the game's own (GX filters up to 4x, a floor
        // at a grazing angle relies on it), or more as an enhancement. Linear
        // filtering throughout while it's on, as Dolphin has it.
        const float wanted = std::max(float(1u << s.max_aniso), anisotropy);
        if (wanted > 1.0f && gpu.max_anisotropy > 1.0f) {
            sci.anisotropyEnable = VK_TRUE;
            sci.maxAnisotropy = std::min(wanted, gpu.max_anisotropy);
            sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
            if (s.mip) sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        }
        check(vkCreateSampler(gpu.device, &sci, nullptr, &v), "vkCreateSampler");
        recent = {s, v};
        return v;
    }

    void ensure(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
        if (b.size >= size) return;
        b.destroy(gpu);
        b = Buffer::host_visible(gpu, std::max<VkDeviceSize>(size + size / 2, 65536), usage);
    }

    // -1 until asked (mapped_memory_is_local).
    int mapped_is_local = -1;
    // Whether the mapped buffers are the GPU's own memory (phones, integrated GPUs, a resizable BAR), asked once.
    bool mapped_memory_is_local() {
        if (mapped_is_local < 0) {
            Buffer probe = Buffer::host_visible(gpu, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(gpu.device, probe.buffer, &req);
            probe.destroy(gpu);
            const uint32_t type = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            mapped_is_local = (gpu.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? 1 : 0;
        }
        return mapped_is_local != 0;
    }
    // The kept geometry up to what `f` draws of it. (A longer buffer is written anew, and the one before
    // goes when this slot comes round again: every frame that read it has been waited for by then.)
    void upload_kept(VkCommandBuffer cmd, Slot& s, const gx::Frame& f) {
        for (Buffer& b : s.old_buffers) b.destroy(gpu);
        s.old_buffers.clear();
        if (f.kept_small == 0 && f.kept_indices == 0) return;
        const bool local = !mapped_memory_is_local();
        const auto room = [&](Buffer& b, Buffer& own, uint32_t n, unsigned row, VkBufferUsageFlags usage) {
            const VkDeviceSize bytes = VkDeviceSize{n} * gx::KeptGeometry::kBytes[row];
            if (b.size >= bytes) return;
            for (Buffer* old : {&b, &own})
                if (old->size) s.old_buffers.push_back(*old), *old = {};
            b = Buffer::host_visible(gpu, bytes, usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            // (Refused, on a full card: the draws read the mapped buffer, until a longer one is made.)
            if (local && !(own = Buffer::try_local(gpu, bytes, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT)).size && !std::exchange(kept_refused, true))
                rt::log("render: no graphics memory for a copy of the kept geometry: the GPU reads it from the host's");
            kept_held.room[row] = 0;
        };
        room(kept_vertices, kept_local_vertices, f.kept_small, gx::KeptGeometry::kSmall, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        room(kept_indices, kept_local_indices, f.kept_indices, gx::KeptGeometry::kIndices, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        uint8_t* const to[] = {static_cast<uint8_t*>(kept_vertices.mapped), static_cast<uint8_t*>(kept_indices.mapped)};
        for (auto& regions : kept_regions) regions.clear();
        const size_t bytes = gx::kept_geometry().copy(f, kept_held, to, [&](unsigned row, size_t at, size_t n) { kept_regions[row].push_back({at, at, n}); });
        if (!local || bytes == 0) return;
        const Buffer* from[] = {&kept_vertices, &kept_indices};
        const Buffer* own[] = {&kept_local_vertices, &kept_local_indices};
        for (unsigned r = 0; r < 2; ++r)
            if (own[r]->size && !kept_regions[r].empty())
                vkCmdCopyBuffer(cmd, from[r]->buffer, own[r]->buffer, uint32_t(kept_regions[r].size()), kept_regions[r].data());
        barrier(cmd);
    }
    // Which of the two the draws read.
    const VkBuffer& kept_from(const Buffer& mapped, const Buffer& own) const { return own.size ? own.buffer : mapped.buffer; }
    // The buffers a draw's vertices (with the zeros for what they lack) and indices are in.
    void bind_geometry(VkCommandBuffer cmd, const Slot& s, const gx::Draw& d) {
        const VkBuffer buffers[2] = {d.kept ? kept_from(kept_vertices, kept_local_vertices) : s.vertices.buffer, s.vertices.buffer};
        const VkDeviceSize offsets[2] = {d.pipeline.small_vertices && !d.kept ? small_at : 0, zeros_at};
        vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
        vkCmdBindIndexBuffer(cmd, d.kept ? kept_from(kept_indices, kept_local_indices) : s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    }
    // Which of them, to bind them only as it changes.
    static uint8_t geometry_of(const gx::Draw& d) { return uint8_t(d.pipeline.small_vertices | d.kept << 1); }

    // ---- a frame

    static constexpr VkRect2D joined(const VkRect2D& a, const VkRect2D& b) {
        if (!a.extent.width || !a.extent.height) return b;
        if (!b.extent.width || !b.extent.height) return a;
        const int32_t x0 = std::min(a.offset.x, b.offset.x), y0 = std::min(a.offset.y, b.offset.y);
        const int32_t x1 = std::max(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
        const int32_t y1 = std::max(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
        return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }
    static constexpr bool covers(const VkRect2D& outer, const VkRect2D& inner) {
        const VkRect2D both = joined(outer, inner);
        return both.offset.x == outer.offset.x && both.offset.y == outer.offset.y && both.extent.width == outer.extent.width &&
               both.extent.height == outer.extent.height;
    }
    // A rectangle in EFB pixels, in the image's.
    VkRect2D efb_rect(const int32_t (&r)[4]) const {
        VkRect2D v{{r[0] * int(scale), r[1] * int(scale)}, {uint32_t(r[2]) * scale, uint32_t(r[3]) * scale}};
        clamp_rect(v);
        return v;
    }
    static bool clears_color(const gx::Copy& c) { return c.clear_color && c.clear_alpha; }  // (all four channels)

    // What a pass does with the EFB's colour or depth: whether it has it at all, the copy whose clear
    // it starts from (none: what is in memory), and whether it is written back.
    struct PassUse {
        bool used = true;
        const gx::Copy* clear = nullptr;
        bool keep = true;
    };
    static constexpr VkRect2D shared_part(const VkRect2D& a, const VkRect2D& b) {
        const int32_t x0 = std::max(a.offset.x, b.offset.x), y0 = std::max(a.offset.y, b.offset.y);
        const int32_t x1 = std::min(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
        const int32_t y1 = std::min(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
        if (x1 <= x0 || y1 <= y0) return {};
        return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }
    // What a copy may read of the EFB: its rectangle, and without the clamp bits lines above and below it.
    VkRect2D read_by(const gx::Copy& c) const {
        VkRect2D r = efb_rect(c.src);
        const int32_t above = c.clamp_top ? 0 : 4 * int32_t(scale), below = c.clamp_bottom ? 0 : 4 * int32_t(scale);
        r.offset.y -= above, r.extent.height += uint32_t(above + below);
        return shared_part(r, {{0, 0}, {efb.width, efb.height}});
    }
    // The part of the EFB a pass has to cover, besides what it draws, for `reads` (kResolve...) of `where` to
    // be resolved at its end.
    VkRect2D need_resolved(unsigned reads, const VkRect2D& where) const {
        if (samples == 1) return {};
        return joined(reads & kResolveColor ? stale.color.within(where) : VkRect2D{}, reads & kResolveDepth ? stale.depth.within(where) : VkRect2D{});
    }

    // A pass into the EFB over `area`. With multisampling, into the samples, and what efb_resolve
    // says is resolved at the end.
    void begin_pass(VkCommandBuffer cmd, const VkRect2D& area, const PassUse& of_color, const PassUse& of_depth) {
        const bool ms = samples > 1;
        const auto attachment = [](const PassUse& u, VkImageView view) {
            VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            a.imageView = view;
            a.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            a.loadOp = u.clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp = u.keep ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            return a;
        };
        VkRenderingAttachmentInfo color = attachment(of_color, ms ? efb_ms.view : efb.view);
        VkRenderingAttachmentInfo depth = attachment(of_depth, ms ? efb_depth_ms.view : efb_depth.view);
        if (of_color.clear)
            for (int i = 0; i < 4; ++i) color.clearValue.color.float32[i] = clear_channel(*of_color.clear, i);
        if (of_depth.clear) depth.clearValue.depthStencil.depth = float(of_depth.clear->clear_z) / 16777216.0f;
        if (ms && (efb_resolve & kResolveColor)) {
            color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            color.resolveImageView = efb.view;
            color.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        if (ms && (efb_resolve & kResolveDepth)) {  // (sample 0: the mode every device has)
            depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            depth.resolveImageView = efb_depth.view;
            depth.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = area;
        ri.layerCount = 1;
        if (of_color.used) ri.colorAttachmentCount = 1, ri.pColorAttachments = &color;
        if (of_depth.used) ri.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &ri);
        in_pass = true;
        const uint64_t bytes = uint64_t{area.extent.width} * area.extent.height * 4 * samples;  // (colour or depth)
        ++traffic.passes;
        for (const PassUse* u : {&of_color, &of_depth}) {
            if (u->used && !u->clear) traffic.read += bytes;
            if (u->used && u->keep) traffic.written += bytes;
        }
        if (!ms) return;
        // (A pixel is resolved whole: a quarter of 4x's bytes, half of 2x's.)
        const auto resolved = [&](const PassUse& u, unsigned which, Region& old) {
            if (!u.used) return;
            if (efb_resolve & which) old.remove(area), traffic.written += bytes / samples;
            else old.add(area);
        };
        resolved(of_color, kResolveColor, stale.color), resolved(of_depth, kResolveDepth, stale.depth);
    }
    void begin_efb(VkCommandBuffer cmd) { begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, {}, {}); }
    void end_efb(VkCommandBuffer cmd) {
        if (!lazy || in_pass) vkCmdEndRendering(cmd);
        in_pass = false;
    }
    // begin_pass, with what is owed of the colour and depth it has: as the pass begins where the clear
    // covers it all, else in it. (`area` holds the rectangles owed.)
    void begin_owed(VkCommandBuffer cmd, const VkRect2D& area, PassUse color, PassUse depth) {
        const auto now_color = color.used ? std::exchange(owed_color, std::nullopt) : std::nullopt;
        const auto now_depth = depth.used ? std::exchange(owed_depth, std::nullopt) : std::nullopt;
        if (now_color && clears_color(*now_color) && covers(efb_rect(now_color->src), area)) color.clear = &*now_color;
        if (now_depth && covers(efb_rect(now_depth->src), area)) depth.clear = &*now_depth;
        begin_pass(cmd, area, color, depth);
        if (now_color && !color.clear) clear_now(cmd, *now_color);
        if (now_depth && !depth.clear) clear_now(cmd, *now_depth);
    }
    // The pass for the draws from packet `at` of `f` to the next copy or conversion, over their
    // scissors and what is owed. (Its state is all still to be set.)
    void begin_planned(VkCommandBuffer cmd, const gx::Frame& f, size_t at) {
        VkRect2D area = joined(owed_color ? efb_rect(owed_color->src) : VkRect2D{}, owed_depth ? efb_rect(owed_depth->src) : VkRect2D{});
        const gx::Copy* next = nullptr;  // the copy that ends it
        VkRect2D read{{0, 0}, {efb.width, efb.height}};  // (what ends it reads)
        for (size_t i = at; i < f.packets.size(); ++i) {
            const gx::Packet& pk = f.packets[i];
            if (pk.kind == gx::Packet::kDraw) {
                const gx::Draw& d = f.draws[pk.index];
                if (d.scissor[2] > 0 && d.scissor[3] > 0) area = joined(area, efb_rect(d.scissor));
                continue;
            }
            if (pk.kind == gx::Packet::kCopy) next = &f.copies[pk.index], read = read_by(*next);
            break;
        }
        area = joined(area, need_resolved(efb_resolve, read));
        // What the next copy clears before anything else reads it needn't be written back, but
        // for what the copy itself reads (with multisampling, resolved in the pass: never the samples).
        const bool ends = next && next->clear && covers(efb_rect(next->src), area), reads_depth = next && next->from_depth && !next->to_xfb;
        PassUse color, depth;
        color.keep = !(ends && clears_color(*next) && (reads_depth || (efb_resolve & kResolveColor)));
        depth.keep = !(ends && next->clear_depth && (!reads_depth || (efb_resolve & kResolveDepth)));
        begin_owed(cmd, area, color, depth);
    }
    // The clears owed of the colour, the depth, done: before something other than a planned pass reads
    // it. Outside the EFB's rendering; what reads it waits for it with a barrier of its own.
    // With multisampling, `reads` (kResolve...) of `where` is resolved too, if it isn't yet.
    void settle(VkCommandBuffer cmd, bool color, bool depth, unsigned reads = 0, const VkRect2D& where = {}) {
        color = color && owed_color, depth = depth && owed_depth;
        const bool ms = samples > 1;
        const bool stale_color = ms && need_resolved(reads & kResolveColor, where).extent.width, stale_depth = ms && need_resolved(reads & kResolveDepth, where).extent.width;
        if (!color && !depth && !stale_color && !stale_depth) return;
        const bool drawn = color && !clears_color(*owed_color);  // (clear_now's pipeline has both)
        if (drawn) depth = owed_depth.has_value();
        const VkRect2D area = joined(joined(color ? efb_rect(owed_color->src) : VkRect2D{}, depth ? efb_rect(owed_depth->src) : VkRect2D{}), need_resolved(reads, where));
        const unsigned next_resolve = std::exchange(efb_resolve, ms ? reads : 0u);
        begin_owed(cmd, area, {.used = color || stale_color}, {.used = depth || drawn || stale_depth});
        vkCmdEndRendering(cmd);
        in_pass = false, efb_resolve = next_resolve;
    }

    static void barrier(VkCommandBuffer cmd) {  // everything before, before everything after
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &d);
    }

    void upload(VkCommandBuffer cmd, Slot& s, std::vector<gx::Texture>& list) {
        VkDeviceSize total = 0;
        for (auto& t : list) total += t.rgba.size();
        // The staging grows to the frame with the most texture bytes (a pack's large replacements,
        // a scene's loading: hundreds of MB of host memory, per frame slot) and stayed that size for
        // the rest of the run. Given back once ten seconds of frames have needed under a quarter of
        // it (the slot's fence has passed: nothing reads it).
        constexpr VkDeviceSize kKeptStaging = VkDeviceSize(64) << 20;
        if (s.staging.size > kKeptStaging && total * 4 < s.staging.size) {
            if (++s.staging_quiet >= 600) {
                s.staging.destroy(gpu);
                s.staging_quiet = 0;
            }
        } else {
            s.staging_quiet = 0;
        }
        if (!total) return;
        const uint64_t u0 = gx::now_ns();
        ensure(s.staging, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        VkDeviceSize at = 0;
        for (auto& t : list) {
            Image im = take_ahead(t);
            while (!im.image) {
                im = obtain(t.width, t.height, t.levels, kUploaded);
                if (im.image) break;
                // (No memory for it, a texture pack's large replacement most often: half its size, and
                // half again. Its draws read it by its share of the whole, so only sharpness is lost.)
                if (t.width == 1 && t.height == 1) host::die("Vulkan: the graphics card has no memory left for the smallest texture");
                if (!std::exchange(textures_shrunk, true)) went_short("some textures are drawn less sharp (a texture pack or a high internal resolution takes much of it).");
                halve(t);
            }
            std::memcpy(static_cast<uint8_t*>(s.staging.mapped) + at, t.rgba.data(), t.rgba.size());
            host::transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            std::vector<VkBufferImageCopy> regions;
            VkDeviceSize off = at;
            for (uint32_t l = 0, w = t.width, h = t.height; l < t.levels; ++l, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
                VkBufferImageCopy r{};
                r.bufferOffset = off;
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
                r.imageExtent = {w, h, 1};
                regions.push_back(r);
                off += VkDeviceSize(w) * h * 4;
            }
            vkCmdCopyBufferToImage(cmd, s.staging.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()), regions.data());
            host::transition(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            at += t.rgba.size();
            auto old = textures.find(t.id);
            if (old != textures.end()) s.garbage.push_back(old->second);
            textures[t.id] = {im, kUploaded, 0, t.lod_shift};
        }
        frame_cost.upload_bytes += total, frame_cost.upload_ns += gx::now_ns() - u0;  // (with the images it made)
    }

    // The game's copies of the EFB to textures, in the order made. One still there after kLasting frames
    // was made once, to be shown for long (a Mii's face: Wii Sports makes it as the game starts and shows it
    // a minute later): it is read back once, one copy a frame at the most, for the renderer made after a
    // lost device (gx::keep_copy). One made anew every frame is gone by then, and costs nothing here.
    static constexpr uint64_t kLasting = 60;
    // How much of them is kept: a quarter on phones and on graphics cards with under 2 GB of their own.
    size_t kept_most() const {
#if !defined(QILIN_ANDROID) && !defined(QILIN_IOS)
        for (uint32_t i = 0; i < gpu.memory.memoryHeapCount; ++i)
            if ((gpu.memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && gpu.memory.memoryHeaps[i].size >= VkDeviceSize(1920) << 20)
                return gx::kKeptBytes;  // (a 2 GB card's heap is a little under 2 GB)
#endif
        return gx::kKeptBytes / 4;
    }
    std::deque<std::pair<int32_t, uint64_t>> copied;
    void keep_lasting(VkCommandBuffer cmd, Slot& s) {
        for (; !copied.empty() && frames - copied.front().second >= kLasting && s.lasting_id < 0; copied.pop_front()) {
            const auto it = textures.find(copied.front().first);
            if (it == textures.end() || it->second.usage != kCopied || it->second.image.levels != 1) continue;
            const Image& im = it->second.image;
            const VkDeviceSize bytes = VkDeviceSize{im.width} * im.height * 4;
            if (bytes > kept_most() / 4) continue;
            s.lasting = Buffer::host_readable(gpu, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            s.lasting_id = it->first, s.lasting_w = im.width, s.lasting_h = im.height;
            host::transition(cmd, im.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy r{};
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {im.width, im.height, 1};
            vkCmdCopyImageToBuffer(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.lasting.buffer, 1, &r);
            host::transition(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            VkMemoryBarrier2 read{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};  // (for the host, once the fence has passed)
            read.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, read.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            read.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, read.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            di.memoryBarrierCount = 1, di.pMemoryBarriers = &read;
            vkCmdPipelineBarrier2(cmd, &di);
        }
    }
    void hand_lasting(Slot& s) {  // (its fence has passed)
        if (s.lasting_id < 0) return;
        const uint8_t* const at = static_cast<const uint8_t*>(s.lasting.mapped);
        if (textures.contains(s.lasting_id))  // (released meanwhile: of no more use)
            gx::keep_copy(s.lasting_id, s.lasting_w, s.lasting_h, {at, at + size_t{s.lasting_w} * s.lasting_h * 4}, kept_most());
        s.lasting.destroy(gpu);
        s.lasting_id = -1;
    }

    VkDescriptorPool descriptor_pool() const {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4},
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * 4096 + 256}};
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 4096 + 260;
        dpi.poolSizeCount = 2;
        dpi.pPoolSizes = sizes;
        VkDescriptorPool pool;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &pool), "vkCreateDescriptorPool");
        return pool;
    }
    void reset_descriptors(Slot& s) {
        check(vkResetDescriptorPool(gpu.device, s.descriptors, 0), "vkResetDescriptorPool");
        for (size_t i = 0; i < s.more_used; ++i) check(vkResetDescriptorPool(gpu.device, s.more_descriptors[i], 0), "vkResetDescriptorPool");
        s.more_used = 0;
    }

    VkDescriptorSet allocate(Slot& s, VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = s.more_used ? s.more_descriptors[s.more_used - 1] : s.descriptors;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet set;
        // A pool used up (a frame with more than 4096 textures and samplers): the next one. (Another
        // answer isn't the pool's doing: a driver out of memory was asked again with 15 more pools, and
        // "out of descriptor sets" was what the player was told.)
        for (VkResult r; (r = vkAllocateDescriptorSets(gpu.device, &ai, &set)) != VK_SUCCESS;) {
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) check(r, "vkAllocateDescriptorSets");
            if (s.more_used == s.more_descriptors.size()) {
                if (s.more_descriptors.size() == 15) rt::fatal(nullptr, "render: out of descriptor sets in a frame");
                s.more_descriptors.push_back(descriptor_pool());
                rt::log("render: a frame needs more descriptor sets: %zu pools of them", s.more_descriptors.size() + 1);
            }
            ai.descriptorPool = s.more_descriptors[s.more_used++];
        }
        return set;
    }

    bool convert_said = false;
    // The EFB's picture read as the other pixel format (gx::Packet::kConvert): drawn from
    // the EFB into its twin by the copy shader, pixel for pixel, and the twin is the EFB from
    // then on. (In the middle of the EFB's rendering, like a copy.) With multisampling, from
    // the resolved EFB into every sample of efb_ms (each pixel's converted average).
    void convert(VkCommandBuffer cmd, Slot& s, uint32_t kind) {
        end_efb(cmd);
        if (lazy) settle(cmd, true, false, kResolveColor, {{0, 0}, {efb.width, efb.height}});
        barrier(cmd);
        const bool ms = samples > 1;
        if (!ms && !efb_other.image) {
            efb_other = Image::try_create(gpu, efb.width, efb.height, kColor, kEfbUsage);
            if (!efb_other.image) {
                if (!std::exchange(convert_said, true)) rt::log("render: not enough graphics memory to read the EFB as another pixel format: left as it is");
                if (!lazy) begin_efb(cmd);
                return;
            }
            host::transition(cmd, efb_other.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        }
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = ms ? efb_ms.view : efb_other.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {efb.width, efb.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, VkDescriptorImageInfo{efb_sampler, efb.view, VK_IMAGE_LAYOUT_GENERAL}, samples);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        const VkRect2D sc{{0, 0}, {efb.width, efb.height}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        FullscreenPush p{};
        p.src[2] = p.src[3] = 1.0f;
        p.format = kind == 0 ? 0xFFFEu : 0xFFFDu;
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        if (!ms) std::swap(efb, efb_other);  // (with: the next pass that resolves makes efb anew)
        else stale.color.add({{0, 0}, {efb.width, efb.height}});
        ++traffic.passes, traffic.read += uint64_t{efb.width} * efb.height * 4, traffic.written += uint64_t{efb.width} * efb.height * 4 * samples;
        barrier(cmd);
        if (!lazy) begin_efb(cmd);
    }

    // The copy shader bound to read `ii` (inside the copy's rendering, into `n` samples a pixel).
    void bind_copy(VkCommandBuffer cmd, Slot& s, const VkDescriptorImageInfo& ii, uint32_t n = 1) {
        VkPipeline& copy_pipeline = copy_pipelines[n];
        if (!copy_pipeline) copy_pipeline = made_while_drawing("the copy shader's pipeline", [&] { return make_copy_pipeline(n); });
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pipeline);
        VkDescriptorSet set = allocate(s, copy_set_layout);
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr.pImageInfo = &ii;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_layout, 0, 1, &set, 0, nullptr);
    }

    // `picture`: for a picture between frames (render_between): a texture copy only
    // clears, and the copy to the frame buffer goes to that picture.
    // `source` (FSR 3's frame generation): the copy to the frame buffer made from that image, the
    // EFB's size, instead; `clears` false: the copy doesn't clear the EFB after.
    void copy(VkCommandBuffer cmd, Slot& s, const gx::Copy& c, Image* picture = nullptr, VkImageView source = VK_NULL_HANDLE, bool clears = true) {
        if (picture && !c.to_xfb) return clear_after(cmd, c);
        end_efb(cmd);
        if (lazy) {  // what it reads, and what is owed that its own clear won't cover
            const bool reads_depth = c.from_depth && !c.to_xfb;
            const auto left = [&](const std::optional<gx::Copy>& owed) { return owed && !covers(efb_rect(c.src), efb_rect(owed->src)); };
            settle(cmd, !reads_depth || (c.clear && (clears_color(c) ? left(owed_color) : c.clear_color || c.clear_alpha)),
                   reads_depth || (c.clear && c.clear_depth && left(owed_depth)), reads_depth ? kResolveDepth : kResolveColor, read_by(c));
        }
        barrier(cmd);
        uint32_t w = std::max(1u, c.dest_width * scale), h = std::max(1u, c.dest_height * scale);
        Image* target;
        if (c.to_xfb) {
            Image& x = picture ? *picture : xfbs[c.dest & 0x1FFFFFFFu];
            // (One made smaller for want of memory stays: not tried again at every frame.)
            const bool halved = x.image && textures_shrunk && x.width < w && x.height < h && x.width == std::max(1u, w >> std::bit_width(w / x.width - 1));
            if (halved) w = x.width, h = x.height;
            if (x.width != w || x.height != h) {
                if (x.image) s.garbage.push_back({x, kXfb, 0});
                x = obtain_copy(w, h, kXfb);
            }
            target = &x;
        } else {
            auto old = textures.find(c.texture);
            if (old != textures.end()) s.garbage.push_back(old->second);
            textures[c.texture] = {obtain_copy(w, h, kCopied), kCopied, 0};
            if (!picture) copied.push_back({c.texture, frames}), copied_to[c.dest] = c.texture;
            target = &textures[c.texture].image;
        }
        host::transition(cmd, target->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = target->view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {w, h}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, c.from_depth && !c.to_xfb ? VkDescriptorImageInfo{efb_depth_sampler, efb_depth.view, VK_IMAGE_LAYOUT_GENERAL}
                                                    : VkDescriptorImageInfo{efb_sampler, source ? source : efb.view, VK_IMAGE_LAYOUT_GENERAL});
        const VkViewport vp{0, 0, float(w), float(h), 0, 1};
        const VkRect2D sc{{0, 0}, {w, h}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        FullscreenPush p{};
        p.src[0] = float(c.src[0]) / kEfbWidth;
        p.src[1] = float(c.src[1]) / kEfbHeight;
        p.src[2] = float(c.src[2]) / kEfbWidth;
        p.src[3] = float(c.src[3]) / kEfbHeight;
        p.format = c.to_xfb ? 0xFFFFu : c.format;
        p.flags = (c.half_scale ? 1u : 0u) | (c.from_depth && !c.to_xfb ? 2u : 0u) | (c.efb_alpha ? 4u : 0u) | (true_color ? 8u : 0u);
        p.gamma = c.gamma;
        for (int i = 0; i < 3; ++i) p.filter[i] = c.filter[i];
        // The TV deflicker filter blurs across native Wii rows even at higher resolutions
        // (from Wii Play's renderer). Unusual copy weights used for effects, and texture and
        // depth copies, keep theirs.
        if (c.to_xfb && scale > 1 && c.filter[0] + c.filter[1] + c.filter[2] == 64) {
            p.filter[0] = p.filter[2] = 0;
            p.filter[1] = 64;
        }
        // Without the clamp bits the hardware reads past the rectangle, into the EFB around it.
        p.line = 1.0f / float(kEfbHeight);
        p.clamp_top = (float(c.clamp_top ? c.src[1] : 0) + 0.5f) / float(kEfbHeight);
        p.clamp_bottom = (float(c.clamp_bottom ? c.src[1] + c.src[3] : int(kEfbHeight)) - 0.5f) / float(kEfbHeight);
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        host::transition(cmd, target->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         c.to_xfb ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (copy_dumps && !c.to_xfb) {  // PUNCHOUT_PROBE: this copy's texture, as the draws after it sample it
            CopyDump dmp{Buffer::host_readable(gpu, VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT), w, h, c.format};
            host::transition(cmd, target->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy r{};
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {w, h, 1};
            vkCmdCopyImageToBuffer(cmd, target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dmp.buf.buffer, 1, &r);
            host::transition(cmd, target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            copy_dumps->push_back(std::move(dmp));
        }
        barrier(cmd);
        if (!lazy) begin_efb(cmd);
        if (clears) clear_after(cmd, c);
    }
    // A copy's clear colour channel i as the EFB holds it: an RGBA6 EFB keeps the top six bits of each
    // channel, which gx.frag writes as n/63 (and copy.frag reads back so); with true colour, or an
    // RGB8 EFB, all eight. The clear was written as v/255, so what was drawn over it blended against
    // a colour (and a destination alpha) the console's EFB can't hold.
    float clear_channel(const gx::Copy& c, int i) const {
        const unsigned v = c.clear_rgba[i];
        return true_color || !c.efb_alpha ? float(v) / 255.0f : float(v >> 2) / 63.0f;
    }
    // What a copy clears of the EFB once it is made: now, inside the EFB's rendering, or, planned, owed
    // to the next pass (copy() settled what this doesn't cover).
    void clear_after(VkCommandBuffer cmd, const gx::Copy& c) {
        if (!lazy) return clear_now(cmd, c);
        const VkRect2D r = efb_rect(c.src);
        if (!c.clear || !r.extent.width || !r.extent.height) return;
        if (c.clear_color || c.clear_alpha) owed_color = c, owed_color->clear_depth = false;
        if (c.clear_depth) owed_depth = c, owed_depth->clear_color = owed_depth->clear_alpha = false;
    }
    void clear_now(VkCommandBuffer cmd, const gx::Copy& c) {
        if (c.clear && (c.clear_color || c.clear_alpha || c.clear_depth)) {
            const unsigned mask = (c.clear_color ? 7u : 0u) | (c.clear_alpha ? 8u : 0u);
            if (mask == 15u || mask == 0u) {
                // All of the colour, or none, and the depth: the GPU's own clear (no
                // pixel shader; a GPU can clear a whole surface without writing it
                // pixel by pixel). Exactly the values the clear pipeline writes.
                const VkRect2D cs = efb_rect(c.src);
                if (cs.extent.width && cs.extent.height) {
                    VkClearAttachment a[2];
                    uint32_t n = 0;
                    if (mask == 15u) {
                        a[n] = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
                        for (int i = 0; i < 4; ++i) a[n].clearValue.color.float32[i] = clear_channel(c, i);
                        ++n;
                    }
                    if (c.clear_depth) {
                        a[n] = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}};
                        a[n].clearValue.depthStencil = {float(c.clear_z) / 16777216.0f, 0};
                        ++n;
                    }
                    const VkClearRect r{cs, 0, 1};
                    if (n) vkCmdClearAttachments(cmd, n, a, 1, &r);
                }
                return;
            }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, clear_pipeline(mask, c.clear_depth));
            vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
            vkCmdSetDepthTestEnable(cmd, c.clear_depth);
            vkCmdSetDepthWriteEnable(cmd, c.clear_depth);
            vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_ALWAYS);
            // (The topology is dynamic in the clear pipeline too: left alone it was the last draw's,
            // lines or points, or never set in a frame that starts with a clear: VUID-vkCmdDraw-None-07842.)
            vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
            const VkViewport cv{float(c.src[0] * int(scale)), float(c.src[1] * int(scale)), float(c.src[2] * int(scale)),
                                float(c.src[3] * int(scale)), 0, 1};
            const VkRect2D cs = efb_rect(c.src);
            vkCmdSetViewport(cmd, 0, 1, &cv);
            vkCmdSetScissor(cmd, 0, 1, &cs);
            FullscreenPush q{};
            for (int i = 0; i < 4; ++i) q.color[i] = clear_channel(c, i);
            q.depth = float(c.clear_z) / 16777216.0f;
            vkCmdPushConstants(cmd, clear_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof q, &q);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
    }

    // A draw's viewport at the internal scale (sx across, sy down); false where it's empty or one the
    // device can't take (VUIDs 01771-01777: wider or taller than maxViewportDimensions, past
    // viewportBoundsRange, or not a number, from XF registers left wild): that draw is skipped.
    bool draw_viewport(const gx::Draw& d, float sx, float sy, VkViewport& vp) const {
        vp = {d.viewport[0] * sx, d.viewport[1] * sy, d.viewport[2] * sx, d.viewport[3] * sy,
              std::clamp(d.viewport[4], 0.0f, 1.0f), std::clamp(d.viewport[5], 0.0f, 1.0f)};
        const VkPhysicalDeviceLimits& l = gpu.properties.limits;
        const float lo = l.viewportBoundsRange[0], hi = l.viewportBoundsRange[1];
        return vp.width > 0.0f && vp.height > 0.0f && vp.width <= float(l.maxViewportDimensions[0]) &&
               vp.height <= float(l.maxViewportDimensions[1]) && vp.x >= lo && vp.y >= lo && vp.x + vp.width <= hi &&
               vp.y + vp.height <= hi && vp.minDepth == vp.minDepth && vp.maxDepth == vp.maxDepth;  // (NaN fails each)
    }

    void clamp_rect(VkRect2D& r) const {
        const int32_t W = int32_t(efb.width), H = int32_t(efb.height);
        int32_t x0 = std::clamp(r.offset.x, 0, W), y0 = std::clamp(r.offset.y, 0, H);
        int32_t x1 = std::clamp(r.offset.x + int32_t(r.extent.width), 0, W), y1 = std::clamp(r.offset.y + int32_t(r.extent.height), 0, H);
        r = {{x0, y0}, {uint32_t(std::max(0, x1 - x0)), uint32_t(std::max(0, y1 - y0))}};
    }

    // PUNCHOUT_PROBE's log: every packet that changed the pixel (slot i+1 is
    // after packet i), with the draw's blend, depth, TEV and texture state.
    void report_probe(const gx::Frame& f, const uint8_t* data, size_t count) {
        const auto at = [&](size_t i) { return data + i * 8; };
        for (size_t i = 0; i < f.copies.size(); ++i) {
            const gx::Copy& c = f.copies[i];
            rt::log("copy %llu: %s src %d,%d %dx%d -> %ux%u format %X%s gamma %.1f filter %u/%u/%u%s%s%s%s texture %d at %08X", static_cast<unsigned long long>(i),
                    c.to_xfb ? "XFB" : "texture", c.src[0], c.src[1], c.src[2], c.src[3], c.dest_width, c.dest_height, c.format,
                    c.half_scale ? " half" : "", c.gamma, c.filter[0], c.filter[1], c.filter[2], c.from_depth ? " depth" : "",
                    c.efb_alpha ? " alpha" : "", c.clamp_top ? " clamp-top" : "", c.clamp_bottom ? " clamp-bottom" : "", c.texture, c.dest);
        }
        for (size_t i = 0; i + 1 <= count && i < f.packets.size(); ++i) {
            const uint8_t *a = at(i), *b = at(i + 1);
            if (std::memcmp(a, b, 8) == 0) continue;
            float za, zb;
            std::memcpy(&za, a + 4, 4), std::memcpy(&zb, b + 4, 4);
            const gx::Packet& pk = f.packets[i];
            if (pk.kind == gx::Packet::kConvert) {
                rt::log("probe #%llu the pixel format, %s: rgba %u,%u,%u,%u -> %u,%u,%u,%u", static_cast<unsigned long long>(i),
                        pk.index == 0 ? "RGB8 to RGBA6" : "RGBA6 to RGB8", a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
                continue;
            }
            if (pk.kind == gx::Packet::kCopy) {
                const gx::Copy& c = f.copies[pk.index];
                rt::log("probe #%llu copy%s: rgba %u,%u,%u,%u -> %u,%u,%u,%u  z %.7f -> %.7f", static_cast<unsigned long long>(i), c.clear ? " (clears)" : "",
                        a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], za, zb);
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            const gx::State st = f.states[d.state];  // (a copy: the frame keeps its states as blocks)
            const auto& bp = st.bp;
            const auto reg = [&](unsigned r) { return bp[r / 4][r % 4]; };
            const unsigned stages = ((reg(0x00) >> 10) & 15) + 1;
            rt::log("probe #%llu draw %u (primitive %u): rgba %u,%u,%u,%u -> %u,%u,%u,%u  z %.7f -> %.7f", static_cast<unsigned long long>(i), pk.index, d.primitive, a[0], a[1], a[2], a[3], b[0], b[1],
                    b[2], b[3], za, zb);
            rt::log("    blend %u src %u dst %u op %u mask %X logic %u | z test %u write %u func %u | %u vertices, cull %u, has %X",
                    d.pipeline.blend, d.pipeline.src, d.pipeline.dst, d.pipeline.op, d.pipeline.write_mask, d.pipeline.logic,
                    d.depth_test, d.depth_write, d.depth_func, d.index_count, d.cull, d.has);
            rt::log("    genmode %06X zmode(40) %06X blend(41) %06X dstalpha(42) %06X pe(43) %06X alphacmp(F3) %06X fog(EE-F2) %06X %06X",
                    reg(0x00), reg(0x40), reg(0x41), reg(0x42), reg(0x43), reg(0xF3), reg(0xEE), reg(0xF2));
            for (int k = 0; k < 4; ++k)
                rt::log("    konst %d: %d,%d,%d,%d  reg %d: %d,%d,%d,%d", k, st.konst[k][0], st.konst[k][1], st.konst[k][2],
                        st.konst[k][3], k, st.tev_regs[k][0], st.tev_regs[k][1], st.tev_regs[k][2], st.tev_regs[k][3]);
            rt::log("    channels %u: color0 %06X alpha0 %06X color1 %06X alpha1 %06X  amb0 %d,%d,%d,%d mat0 %d,%d,%d,%d",
                    st.xf[0][0], st.xf[0][1], st.xf[0][3], st.xf[0][2], st.xf[1][0], st.materials[0][0], st.materials[0][1],
                    st.materials[0][2], st.materials[0][3], st.materials[2][0], st.materials[2][1], st.materials[2][2], st.materials[2][3]);
            for (int l = 0; l < 8; ++l) {
                const auto& L = st.lights[l];
                rt::log("    light %d: color %g,%g,%g,%g cosatt %g,%g,%g distatt %g,%g,%g pos %g,%g,%g dir %g,%g,%g", l, L.color[0],
                        L.color[1], L.color[2], L.color[3], L.cosatt[0], L.cosatt[1], L.cosatt[2], L.distatt[0], L.distatt[1],
                        L.distatt[2], L.pos[0], L.pos[1], L.pos[2], L.dir[0], L.dir[1], L.dir[2]);
            }
            for (unsigned t = 0; t < stages; ++t)
                rt::log("    stage %u: order %06X color %06X alpha %06X ind %06X ksel %06X", t,
                        (reg(0x28 + t / 2) >> (t % 2 ? 12 : 0)) & 0xFFF, reg(0xC0 + 2 * t), reg(0xC1 + 2 * t), reg(0x10 + t),
                        reg(0xF6 + t / 2));
            for (int m = 0; m < 8; ++m)
                if (d.textures[m] >= 0)
                    rt::log("    texmap %d: id %d, image0 %06X mode0 %06X mode1 %06X at %08X", m, d.textures[m], reg((m < 4 ? 0x88 : 0xA8) + m % 4),
                            reg((m < 4 ? 0x80 : 0xA0) + m % 4), reg((m < 4 ? 0x84 : 0xA4) + m % 4), (reg((m < 4 ? 0x94 : 0xB4) + m % 4) & 0xFFFFFF) << 5);
        }
    }

    // Renderer::set_msaa, at a frame's start: nothing of ours is on the GPU once it is idle, so
    // the EFB's twins can be replaced. The picture is carried over (resolved from the old samples,
    // drawn into every new one); the depth too where it goes to no samples, else it starts at the
    // far plane (as Billy Hatcher's change of scale has it).
    void apply_msaa() {
        // (None while FSR 3 runs: it's the anti-aliasing then.)
        const uint32_t want = fsr3_div > 0.0f && fsr3_ready != 0 ? 1u : wanted_samples;
        if (want == samples) return;
        discard_held();  // (the pictures between draw with the old samples' pipelines)
        vkDeviceWaitIdle(gpu.device);
        rt::log("render: multisampling %ux (was %ux)", want, samples);
        if (owed_color || owed_depth) one_time([&](VkCommandBuffer cmd) { barrier(cmd), settle(cmd, true, true); });  // (the picture goes on into the new samples)
        if (samples > 1) one_time([&](VkCommandBuffer cmd) { resolve_now(cmd); });
        if (start_color.image) start_color.destroy(gpu), start_depth.destroy(gpu);  // (kept as the old samples: made again when next kept)
        start_color = start_depth = {};
        destroy_samples(efb_ms_between, efb_depth_ms_between);
        if (efb_between.image) efb_between.destroy(gpu), efb_depth_between.destroy(gpu);
        efb_between = efb_depth_between = {};
        Image old_ms = efb_ms, old_depth_ms = efb_depth_ms;
        samples = want;
        efb_ms = efb_depth_ms = {};
        if (!make_samples(efb_ms, efb_depth_ms)) refuse_samples();
        one_time([&](VkCommandBuffer cmd) {
            barrier(cmd);
            clear_samples(cmd, efb_ms, efb_depth_ms, nullptr);
            fill_samples(cmd, slots[0]);
        });
        stale = {};  // (the picture is the same in both; the depth starts anew in the samples)
        stale.depth.add({{0, 0}, {efb.width, efb.height}});
        vkDeviceWaitIdle(gpu.device);  // the old images were read by that
        destroy_samples(old_ms, old_depth_ms);
        requeue_pipelines();
    }
    // The pipelines for a new number of samples (apply_msaa, the GPU idle): every one asked for so
    // far made again as at start-up, the ubershader's now and the specialised ones by the workers.
    // Those for the old number stay (a change back costs nothing).
    void requeue_pipelines() {
        ++pipelines_version;
        if (specialize != Specialize::kAsync) return;  // (made as draws need them)
        take_done();
        std::vector<gx::PipelineKey> uber;
        for (const PipelineKey& k : uber_requested)
            if (k.samples != samples) uber.push_back(k.k);
        std::vector<SpecKey> spec;
        for (const SpecKey& k : requested)
            if (k.samples != samples) spec.push_back({k.k, k.shape, samples});
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<gx::PipelineKey> to_build;
        for (const gx::PipelineKey& k : uber)
            if (uber_requested.insert({k, samples}).second && !pipelines[{k, samples}]) to_build.push_back(k);
        const std::vector<VkPipeline> made = build_ubers(to_build, samples);
        for (size_t i = 0; i < made.size(); ++i) pipelines[{to_build[i], samples}] = made[i];
        const unsigned built = static_cast<unsigned>(made.size());
        std::erase_if(spec, [this](const SpecKey& k) { return !requested.insert(k).second; });
        rt::log("pipelines: %u of the ubershader's built again for %ux multisampling in %.0f ms, %zu specialised queued", built, samples,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), spec.size());
        {
            std::lock_guard lock(spec_lock);
            for (const SpecKey& k : spec) spec_queue.push_back({false, k});
        }
        spec_wake.notify_all();
    }

    // With multisampling, what each EFB pass of `f` resolves at its end: what reads the EFB next.
    // A pass ends at each copy (its colour, or its depth for a depth copy to a texture) and
    // conversion (colour), and at the frame's end (nothing). need[i]: the pass that ends at packet
    // i or after; need[n]: after the last packet (nothing). `between`: a picture between frames,
    // where a copy to a texture only clears (it ends no pass and reads nothing).
    static void plan_resolves(const gx::Frame& f, bool between, std::vector<uint8_t>& need) {
        const size_t n = f.packets.size();
        need.resize(n + 1);
        uint8_t next = 0;
        need[n] = next;
        for (size_t i = n; i-- > 0;) {
            const gx::Packet& pk = f.packets[i];
            if (pk.kind == gx::Packet::kCopy) {
                const gx::Copy& c = f.copies[pk.index];
                if (!between || c.to_xfb) next = c.from_depth && !c.to_xfb ? kResolveDepth : kResolveColor;
            } else if (pk.kind == gx::Packet::kConvert) {
                next = kResolveColor;
            }
            need[i] = next;
        }
    }

    // A frame that took the drawing thread 50 ms or more (three retraces) is said, with where the
    // time went: images made, textures copied in, the GPU waited for, pipelines compiled here.
    void render(gx::Frame& f) {
        finish_boot_ubers();  // (its wait said on its own, not as a slow frame)
        frame_cost = {};
        const uint64_t t0 = gx::now_ns();
        const double stall_before = stall_ms;
        render_frame(f);
        const double ms = double(gx::now_ns() - t0) / 1e6;
        static const bool every = rt::env_integer<unsigned>("PUNCHOUT_STALL_LOG").value_or(0) != 0;  // (and the shorter ones, to measure)
        if (ms >= (every ? 10.0 : 50.0) && slow_frames_said < (every ? 400u : 32u)) {
            ++slow_frames_said;
            const FrameCost& c = frame_cost;
            rt::log("render: a frame took %.0f ms to draw: %llu images made (%.1f ms), %llu KB of textures copied in (%.1f ms, with those "
                    "images), %.1f ms waiting for the GPU, %.1f ms compiling pipelines here; %zu draws, %zu copies",
                    ms, static_cast<unsigned long long>(c.images), double(c.image_ns) / 1e6, static_cast<unsigned long long>(c.upload_bytes >> 10),
                    double(c.upload_ns) / 1e6, double(c.wait_ns) / 1e6, stall_ms - stall_before, f.draws.size(), f.copies.size());
        }
    }
    // ---- pictures left out (Renderer::leave_out; Billy Hatcher's)
    std::vector<gx::Texture> late_textures;           // made by frames that weren't drawn: uploaded before the next that is
    std::unordered_set<int32_t> never_made;           // copies whose texture went on under another name: their release is no fault
    std::unordered_map<uint32_t, int32_t> copied_to;  // the texture of the last copy to each address

    bool leave_out(gx::Frame& f) {
        if (held || keep_replay || f.captured || in_pass || fsr3_div > 0 || !frames || f.packets.empty() || wanted_samples != samples) return false;
        const gx::Packet& end = f.packets.back();
        if (end.kind != gx::Packet::kCopy || !f.copies[end.index].to_xfb) return false;
        const gx::Copy& last = f.copies[end.index];
        // (The next frame starts from what this one's end cleared: nothing of this one may show in it.)
        // (Its depth a fight leaves as it is: the next frame begins with depth of its own, whichever was there.)
        if (!last.clear || !last.clear_color) return false;
        const VkRect2D cleared = efb_rect(last.src);
        if ((owed_color && !covers(cleared, efb_rect(owed_color->src))) || (last.clear_depth && owed_depth && !covers(cleared, efb_rect(owed_depth->src)))) return false;
        // What later frames may sample of it: each copy to an address copied to before at the same size is that one
        // again, under its new name.
        for (const gx::Packet& pk : f.packets) {
            if (pk.kind != gx::Packet::kCopy || pk.index == end.index) continue;
            const gx::Copy& c = f.copies[pk.index];
            if (c.to_xfb) return false;
            const auto before = copied_to.find(c.dest);
            const auto it = before == copied_to.end() ? textures.end() : textures.find(before->second);
            if (it == textures.end() || it->second.usage != kCopied || it->second.image.width != std::max(1u, c.dest_width * scale) ||
                it->second.image.height != std::max(1u, c.dest_height * scale))
                return false;
        }
        for (const gx::Packet& pk : f.packets) {
            if (pk.kind != gx::Packet::kCopy || pk.index == end.index) continue;
            const gx::Copy& c = f.copies[pk.index];
            int32_t& id = copied_to[c.dest];
            if (id == c.texture) continue;
            const auto it = textures.find(id);
            auto image = it->second;
            textures.erase(it);
            never_made.insert(id);
            if (const auto old = textures.find(c.texture); old != textures.end()) slots[slot].garbage.push_back(old->second), textures.erase(old);
            textures.emplace(c.texture, image);
            copied.push_back({c.texture, frames});
            id = c.texture;
        }
        for (gx::Texture& t : f.textures) late_textures.push_back(std::move(t));
        f.textures.clear();
        for (const int32_t id : f.released) {
            gx::copy_gone(id);
            if (never_made.erase(id)) continue;
            if (std::erase_if(late_textures, [id](const gx::Texture& t) { return t.id == id; })) continue;
            const auto it = textures.find(id);
            if (it == textures.end()) rt::fatal(nullptr, "render: texture %d released but never made", id);
            slots[slot].garbage.push_back(it->second);
            textures.erase(it);
        }
        f.released.clear();
        if (lazy) {
            owed_color = last, owed_color->clear_depth = false;
            if (last.clear_depth) owed_depth = last, owed_depth->clear_color = owed_depth->clear_alpha = false;
        } else {
            one_time([&](VkCommandBuffer cmd) {
                barrier(cmd);
                begin_efb(cmd);
                clear_now(cmd, last);
                end_efb(cmd);
            });
        }
        return true;
    }
    // The textures of frames left out, before the next one drawn.
    void upload_late() {
        if (late_textures.empty()) return;
        std::vector<gx::Texture> late = std::exchange(late_textures, {});
        one_time([&](VkCommandBuffer cmd) { upload(cmd, slots[0], late); });
    }

    void render_frame(gx::Frame& f) {
        finish_boot_ubers();
        apply_msaa();
        upload_late();
        if (!keep_replay) discard_held();  // returning to frames as they come ends the history
        collect_specialized();
        // Pictures between frames read the slots' buffers, sets and images: none may be left drawing.
        if (held) {
            const VkFence fences[2] = {between[0].fence, between[1].fence};
            for (VkFence fence : fences) host::wait_fence(gpu.device, fence, "a picture between frames");
        }
        if (keep_replay) replay.assign(f.draws.size(), Replay{});
        slot = (slot + 1) % slot_count();
        Slot& s = slots[slot];
        const uint64_t w0 = gx::now_ns();  // the GPU finishing the frame slot_count() frames back
        host::wait_fence(gpu.device, s.fence, "a frame");
        gx::recorder_stats().gpu_wait_ns.fetch_add(gx::now_ns() - w0, std::memory_order_relaxed);
        frame_cost.wait_ns += gx::now_ns() - w0;
        if (timed[slot]) {  // the frame this slot drew last: done (its fence passed)
            uint64_t t[2];
            if (vkGetQueryPoolResults(gpu.device, timestamps, slot * 2, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) ==
                VK_SUCCESS) {
                gx::recorder_stats().gpu_ns.fetch_add(static_cast<uint64_t>(double((t[1] - t[0]) & tick_mask) * ns_per_tick),
                                                      std::memory_order_relaxed);
                gx::recorder_stats().gpu_timed.fetch_add(1, std::memory_order_relaxed);
            }
            timed[slot] = false;
        }
        hand_lasting(s);
        recycle(s);
        reset_descriptors(s);
        // One buffer: the full vertices, the compact ones, then zeros for the
        // attributes the compact layout lacks.
        const size_t full_bytes = f.vertices.size() * sizeof(gx::Vertex), small_bytes = f.small.size() * sizeof(gx::SmallVertex);
        small_at = full_bytes;
        zeros_at = full_bytes + small_bytes;
        ensure(s.vertices, zeros_at + 64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        ensure(s.indices, std::max<size_t>(1, f.indices.size()) * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        ensure(s.states, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        // (An empty vector's data() may be null, which memcpy mustn't be given even for no bytes.)
        const auto put = [](void* to, const void* from, size_t bytes) { if (bytes) std::memcpy(to, from, bytes); };
        put(s.vertices.mapped, f.vertices.data(), full_bytes);
        put(static_cast<uint8_t*>(s.vertices.mapped) + small_at, f.small.data(), small_bytes);
        std::memset(static_cast<uint8_t*>(s.vertices.mapped) + zeros_at, 0, 64);
        put(s.indices.mapped, f.indices.data(), f.indices.size() * 4);
        f.states.resolve_all(static_cast<gx::State*>(s.states.mapped));  // (in order, from the frame's shared blocks)

        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBuffer cmd = s.cmd;
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, slot * 2, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps, slot * 2);
        }
        if (keep_replay && start_wanted) {
            settle(cmd, true, true);
            start_wanted = keep_start(cmd);  // (before anything of this frame is drawn)
        }
        upload(cmd, s, f.textures);
        keep_lasting(cmd, s);
        upload_kept(cmd, s, f);

        VkDescriptorSet states_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = states_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);

        // PUNCHOUT_PROBE=x,y (EFB pixels, at 1x): for the frame PUNCHOUT_DFF
        // captured, read that pixel's colour and depth after every packet and
        // log the packets that change it, with their state. For finding which
        // draw makes a pixel differ from a reference render. (With multisampling every pass
        // resolves, for the probe to read.)
        static const int probe_x = [] { const char* e = std::getenv("PUNCHOUT_PROBE"); return e ? std::atoi(e) : -1; }();
        static const int probe_y = [] { const char* e = std::getenv("PUNCHOUT_PROBE"); const char* c = e ? std::strchr(e, ',') : nullptr; return c ? std::atoi(c + 1) : -1; }();
        const bool probing = f.captured && probe_x >= 0 && probe_y >= 0;
        // PUNCHOUT_MSAA_RESOLVE_ALL=1: every pass resolves both (to check plan_resolves against).
        static const bool resolve_all = [] { const char* e = std::getenv("PUNCHOUT_MSAA_RESOLVE_ALL"); return e && *e && *e != '0'; }();
        if (samples > 1) plan_resolves(f, false, resolve_need);
        const auto resolve_from = [&](size_t i) {  // the pass begun before packet i
            if (samples > 1) efb_resolve = probing || resolve_all ? kResolveAll : resolve_need[std::min(i, f.packets.size())];
        };
        resolve_from(0);
        find_scene(f, probing);
        // Frame generation: before the frame's last copy to the frame buffer (render_held's frames).
        size_t last_xfb = SIZE_MAX;
        if (scene.on && keep_replay && fsr3_fg_wanted)
            for (size_t i = 0; i < f.packets.size(); ++i)
                if (f.packets[i].kind == gx::Packet::kCopy && f.copies[f.packets[i].index].to_xfb) last_xfb = i;
        // PUNCHOUT_EFB_PASSES=whole: every pass loads and stores the whole EFB (to check begin_planned against).
        static const bool whole_passes = [] { const char* e = std::getenv("PUNCHOUT_EFB_PASSES"); return e && std::strcmp(e, "whole") == 0; }();
        lazy = !scene.on && !probing && !whole_passes;
        in_pass = false;
        if (!lazy) settle(cmd, true, true);
        barrier(cmd);
        if (!lazy) begin_efb(cmd);
        VkPipeline bound = VK_NULL_HANDLE;
        gx::PipelineKey blend_key{};  // the blend state last set (dynamic blend)
        bool blend_set = false;
        unused_sampler = sampler(gx::Sampler{});  // (samplers are remade when the anisotropy changes)
        std::unordered_map<TextureSetKey, VkDescriptorSet, TextureSetHash> texture_sets;
        VkDescriptorSet bound_textures = VK_NULL_HANDLE;
        // What the last draw set, so a draw that changes nothing records
        // nothing (most draws share their neighbours' textures and state).
        // Copies bind pipelines of their own: everything is set again after one.
        bool same_valid = false;
        int32_t last_textures[8];
        gx::Sampler last_samplers[8];
        VkViewport last_viewport{};
        VkRect2D last_scissor{};
        uint8_t last_cull = 0, last_depth_test = 0, last_depth_write = 0, last_depth_func = 0;
        // The topology, dynamic within its class: strips and lists share pipelines.
        VkPrimitiveTopology last_topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        bool topology_valid = false;
        bool need_bind = true;
        uint8_t bound_geometry = 0;
        // PUNCHOUT_PROBE_SOLO=<draw>: that draw of the captured frame unblended,
        // writing RGBA, so the probe shows what its pixel shader gives.
        static const int solo = [] { const char* e = std::getenv("PUNCHOUT_PROBE_SOLO"); return e ? std::atoi(e) : -1; }();
        if (probing && solo >= 0 && size_t(solo) < f.draws.size()) {
            f.draws[size_t(solo)].pipeline.blend = 0;
            f.draws[size_t(solo)].pipeline.write_mask = 0xF;
            f.draws[size_t(solo)].pipeline.logic = 0;
            // PUNCHOUT_PROBE_SOLO_MODE: z = depth test ALWAYS (the last triangle on the pixel wins);
            // c adds culling off.
            if (const char* m = std::getenv("PUNCHOUT_PROBE_SOLO_MODE")) {
                if (std::strchr(m, 'z')) f.draws[size_t(solo)].depth_func = VK_COMPARE_OP_ALWAYS;
                if (std::strchr(m, 'c')) f.draws[size_t(solo)].cull = VK_CULL_MODE_NONE;
            }
        }
        Buffer probe_buf;
        if (probing) probe_buf = Buffer::host_readable(gpu, VkDeviceSize(f.packets.size() + 1) * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        size_t probe_i = 0;
        const auto probe = [&](size_t at_slot) {
            vkCmdEndRendering(cmd);
            barrier(cmd);
            VkBufferImageCopy r{};
            r.bufferOffset = VkDeviceSize(at_slot) * 8;
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageOffset = {probe_x * int32_t(scale), probe_y * int32_t(scale), 0};
            r.imageExtent = {1, 1, 1};
            vkCmdCopyImageToBuffer(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, probe_buf.buffer, 1, &r);
            r.bufferOffset += 4;
            r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImageToBuffer(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, probe_buf.buffer, 1, &r);
            barrier(cmd);
            begin_efb(cmd);
        };
        std::vector<CopyDump> dumps;
        if (probing) probe(probe_i), copy_dumps = &dumps;
        // After FSR 3's passes (or a copy's), everything is set again.
        const auto forget = [&] {
            bound = VK_NULL_HANDLE;
            blend_set = false;
            same_valid = false;
            topology_valid = false;
            bound_textures = VK_NULL_HANDLE;
            need_bind = true;
        };
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pi == f.packets.size() / 2 && lose_at.load(std::memory_order_relaxed) == LoseAt::middle) [[unlikely]]
                lose_at = LoseAt::never, check(VK_ERROR_DEVICE_LOST, "a frame's draws");
            if (probing && probe_i > 0) probe(probe_i);
            if (probing) ++probe_i;
            if (scene.on && pi == scene.begin) start_scene(cmd, s);
            if (scene.on && pi == scene.end) finish_scene(cmd, s, f, states_set), forget();
            if (pk.kind != gx::Packet::kDraw) {
                resolve_from(pi + 1);  // (for the pass the copy or conversion begins; this one's was set as it began)
                if (pi == last_xfb && fsr3_did) make_between(cmd, s, f.copies[pk.index], f.serial);
                if (pk.kind == gx::Packet::kCopy) copy(cmd, s, f.copies[pk.index]);
                else convert(cmd, s, pk.index);
                bound = VK_NULL_HANDLE;
                blend_set = false;
                same_valid = false;
                topology_valid = false;
                bound_textures = VK_NULL_HANDLE;
                need_bind = true;
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            // The scene's draws: at the render size and jittered (FSR 3).
            const bool in_scene = scene.on && pi >= scene.begin && pi < scene.end;
            VkViewport vp;
            VkRect2D r;
            if (d.scissor[2] <= 0 || d.scissor[3] <= 0) continue;
            if (in_scene) {
                if (!scene_viewport(d, vp, r)) continue;
            } else {
                if (!draw_viewport(d, float(scale), float(scale), vp)) continue;
                r = {{d.scissor[0] * int(scale), d.scissor[1] * int(scale)}, {uint32_t(d.scissor[2]) * scale, uint32_t(d.scissor[3]) * scale}};
                clamp_rect(r);
            }
            if (lazy && !in_pass && r.extent.width && r.extent.height) begin_planned(cmd, f, pi), forget();  // (the first draw since a copy, or of the frame)
            VkPipeline p = gx_pipeline(d.pipeline, d.shape);
            if (p != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                bound = p;
            }
            if (gpu.dynamic_blend && (!blend_set || std::memcmp(&d.pipeline, &blend_key, sizeof blend_key) != 0)) {
                set_dynamic_blend(cmd, d.pipeline);  // kept across GX pipelines; copies and clears reset it below
                blend_key = d.pipeline, blend_set = true;
            }
            if (need_bind || geometry_of(d) != bound_geometry) bind_geometry(cmd, s, d), bound_geometry = geometry_of(d);
            if (need_bind) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, 0, nullptr);
                need_bind = false;
            }
            // The draw's textures, as a descriptor set (shared by draws with the
            // same ones). Unused slots get the white texture and one sampler, so
            // they don't split sets.
            if (!same_valid || std::memcmp(d.textures, last_textures, sizeof last_textures) != 0 ||
                std::memcmp(d.samplers, last_samplers, sizeof last_samplers) != 0) {
                TextureSetKey key;
                VkDescriptorImageInfo infos[8];
                for (int m = 0; m < 8; ++m) {
                    VkImageView view = white.view;
                    VkSampler smp = unused_sampler;
                    if (d.textures[m] >= 0) {
                        int shift = 0;
                        if (auto it = textures.find(d.textures[m]); it != textures.end()) view = it->second.image.view, shift = it->second.lod_shift;
                        gx::Sampler sm = d.samplers[m];
                        if (shift && sm.mip) [[unlikely]]  // (a replacement larger or smaller by 2^shift: the same distances, the same detail)
                            sm.min_lod = uint8_t(std::clamp(sm.min_lod + 16 * shift, 0, 255)), sm.max_lod = uint8_t(std::clamp(sm.max_lod + 16 * shift, 0, 255));
                        smp = sampler(sm);
                    }
                    infos[m] = {smp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    key.v[2 * m] = reinterpret_cast<uint64_t>(view);
                    key.v[2 * m + 1] = reinterpret_cast<uint64_t>(smp);
                }
                VkDescriptorSet& ts = texture_sets[key];
                if (!ts) {
                    ts = allocate(s, textures_layout);
                    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    w.dstSet = ts;
                    w.descriptorCount = 8;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    w.pImageInfo = infos;
                    vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
                }
                if (ts != bound_textures) {
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &ts, 0, nullptr);
                    bound_textures = ts;
                }
                std::memcpy(last_textures, d.textures, sizeof last_textures);
                std::memcpy(last_samplers, d.samplers, sizeof last_samplers);
            }
            if (keep_replay) replay[pk.index] = {p, bound_textures};
            const float sc = in_scene ? scene.sx : float(scale);
            if (r.extent.width == 0 || r.extent.height == 0) continue;
            if (!same_valid || std::memcmp(&vp, &last_viewport, sizeof vp) != 0) vkCmdSetViewport(cmd, 0, 1, &vp), last_viewport = vp;
            if (!same_valid || std::memcmp(&r, &last_scissor, sizeof r) != 0) vkCmdSetScissor(cmd, 0, 1, &r), last_scissor = r;
            if (!same_valid || d.cull != last_cull) vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull)), last_cull = d.cull;
            if (!same_valid || d.depth_test != last_depth_test) vkCmdSetDepthTestEnable(cmd, d.depth_test), last_depth_test = d.depth_test;
            if (!same_valid || d.depth_write != last_depth_write) vkCmdSetDepthWriteEnable(cmd, d.depth_write), last_depth_write = d.depth_write;
            if (!same_valid || d.depth_func != last_depth_func)
                vkCmdSetDepthCompareOp(cmd, VkCompareOp(d.depth_func)), last_depth_func = d.depth_func;
            // Lines and points: GX's widths are in sixths of an EFB pixel.
            float point = 1.0f;
            if (d.pipeline.topology == 1) {
                const float width = float(d.line_width) / 6.0f * sc;
                if (gpu.wide_lines) {
                    // Always: only line pipelines have it dynamic, so another
                    // pipeline in between forgets it (lines are rare).
                    vkCmdSetLineWidth(cmd, std::clamp(width, 1.0f, gpu.max_line_width));
                } else if (d.line_width != 6) {
                    static bool said = false;
                    approximated(said, "lines are one pixel wide: this GPU has no wide lines");
                }
            } else if (d.pipeline.topology == 2) {
                point = std::clamp(float(d.point_size) / 6.0f * sc, 1.0f, gpu.max_point_size);
                if (!gpu.large_points && d.point_size != 6) {
                    static bool said = false;
                    approximated(said, "points are one pixel: this GPU has no large points");
                }
            }
            Push push{d.state, d.has, 0u, sc, point};
            if (blends_by_first(d.pipeline)) push.flags |= 1u;
            if (d.pipeline.logic && !gpu.logic_op) push.flags |= kLogicBlend[d.pipeline.logic - 1u].help << 4;
            if (true_color) push.flags |= 0x100u;
            if (!gpu.sampler_lod_bias) push.flags |= shader_lod_bias();
            vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            if (d.direct) {
                // Lists and strips need no indices: the topology says which.
                static constexpr VkPrimitiveTopology kList[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                                 VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
                static constexpr VkPrimitiveTopology kStrip[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                                  VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
                const VkPrimitiveTopology t = (d.direct == 2 ? kStrip : kList)[d.pipeline.topology];
                if (!topology_valid || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t, topology_valid = true;
                vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            } else {
                const VkPrimitiveTopology t = kTopologyLists[d.pipeline.topology];
                if (!topology_valid || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t, topology_valid = true;
                vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            }
            same_valid = true;
        }
        if (scene.on && scene.end == f.packets.size()) finish_scene(cmd, s, f, states_set);
        if (probing) probe(probe_i);
        end_efb(cmd);
        ++traffic.frames;
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, slot * 2 + 1);
            timed[slot] = true;
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        submit(s);
        if (probing) {
            vkDeviceWaitIdle(gpu.device);
            report_probe(f, static_cast<const uint8_t*>(probe_buf.mapped), probe_i);
            probe_buf.destroy(gpu);
            copy_dumps = nullptr;
            // The texture copies as PAM files (RGBA), numbered in order as Dolphin's DumpEFBTarget numbers its.
            const char* dir = std::getenv("PUNCHOUT_PROBE_DIR");
            for (size_t i = 0; i < dumps.size(); ++i) {
                CopyDump& dmp = dumps[i];
                if (dir) {
                    char name[512];
                    std::snprintf(name, sizeof name, "%s/copy_n%06u_%ux%u_%u.pam", dir, unsigned(i), dmp.w, dmp.h, dmp.format & 0xFF);
                    if (FILE* fp = std::fopen(name, "wb")) {
                        std::fprintf(fp, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", dmp.w, dmp.h);
                        std::fwrite(dmp.buf.mapped, 1, size_t(dmp.w) * dmp.h * 4, fp);
                        std::fclose(fp);
                    }
                }
                dmp.buf.destroy(gpu);
            }
            rt::log("probe: %llu texture copies in the frame%s", static_cast<unsigned long long>(dumps.size()), dir ? " (saved)" : "");
        }
        // What the frame released, after drawing it: a texture can be made and
        // released in the same frame (two copies to one address), and draws
        // before the release still use it. Spare once this frame's fence passes.
        for (int32_t id : f.released) {
            gx::copy_gone(id);
            auto it = textures.find(id);
            if (it == textures.end() && never_made.erase(id)) continue;
            if (it == textures.end()) rt::fatal(nullptr, "render: texture %d released but never made", id);
            s.garbage.push_back(it->second);
            textures.erase(it);
        }
        gx::recorder_stats().gpu_textures.store(textures.size(), std::memory_order_relaxed);
        {
            std::lock_guard lock(image_lock);
            gx::recorder_stats().gpu_spares.store(spares.size(), std::memory_order_relaxed);
        }
        ++frames;
    }

    // ---- AMD FSR 3 (docs/enhancements.md, C)

    // Whether FSR 3 is to run (set, and the device has it: made on the first call).
    // FSR 3 turned off in the menu kept its images (the upscaler's history and work images at the
    // display size, frame generation's, the scene copies: hundreds of MB of GPU memory at 4K) for the
    // rest of the run. Given back once it has stayed off for five seconds of frames (not at once:
    // a player trying it on and off doesn't wait for them made again each time); made again when
    // it's turned on, as at the first time.
    void fsr3_join() {
        if (!fsr3_warm.joinable()) return;
        fsr3_warm.join();
        if (const int made = std::exchange(fg_warm, -1); made >= 0 && fg_ready < 0) {
            fg_ready = made;
            if (!fg_ready) rt::log("render: FSR 3 frame generation is off: %s", fg_warm_why.c_str());
        }
    }
    void release_fsr3() {
        fsr3_join();
        vkDeviceWaitIdle(gpu.device);
        host::fsr3_upscale_release();
        if (fg_ready == 1) host::fsr3_fg_release();
        for (Image* x : {&fg_made[0], &fg_made[1], &fg_made[2]}) destroy_image(*x);  // (copies: in a block, or with memory of their own)
        for (Image* x : {&fg_with_hud, &fg_out, &fsr3_color_small, &fsr3_depth_small})
            if (x->image) x->destroy(gpu);
        // (Its motion image and the upscaler's output at the EFB's size, about 86 MB at 8x, were kept.)
        fsr3_inputs.release_images();
        fg_picture = nullptr;
        fsr3_reset = true;  // (its history is gone)
        fsr3_released = true;
        rt::log("render: FSR 3 is off: its GPU memory is given back");
    }
    bool fsr3_on() {
        if (fsr3_div <= 0.0f) {
            if (fsr3_ready == 1 && !fsr3_released && ++fsr3_off_frames >= 300) release_fsr3();
            return false;
        }
        fsr3_off_frames = 0;
        fsr3_released = false;
        if (fsr3_ready == 0) return false;
        if (fsr3_ready < 0) {
            std::string why;
            host::Fsr3UpscaleDevice dev;
            dev.gpu = gpu.physical, dev.device = gpu.device, dev.cache = pipeline_cache;
            dev.storage_without_format = gpu.storage_without_format;
            host::fsr3_upscale_init(dev);
            (void)host::fsr3_upscale_available(&why);
            if (why.empty() && !fsr3_inputs.init(gpu.physical, gpu.device, pipeline_cache, slot_count(), &why)) fsr3_inputs.destroy();
            if (why.empty() && !make_motion()) why = "no motion pipelines";
            fsr3_ready = why.empty() ? 1 : 0;
            if (!fsr3_ready) rt::log("render: FSR 3 is off (%s)", why.c_str());  // (why is a reason or a failed call, not always a lack)
            else rt::log("render: FSR 3 %s", fsr3_div > 1.0f ? "upscaling" : "at the internal resolution");
            VkFormatProperties fp;
            vkGetPhysicalDeviceFormatProperties(gpu.physical, depth_format, &fp);
            const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
            depth_blits = (fp.optimalTilingFeatures & blit) == blit;
            if (fsr3_ready == 1) {
                // (The pipeline cache is safe to share with the threads compiling the game's pipelines.
                // No thread to be had: made as the first scene needs them.)
                const bool fg = fsr3_fg_wanted && fg_ready < 0;
                const uint32_t n_slots = slot_count();
                try {
                    fsr3_warm = rt::start_thread([this, fg, n_slots] {
                        host::throw_lost(true);
                        try {
                            host::fsr3_upscale_prepare();
                            if (fg) fg_warm = host::fsr3_fg_init(gpu.physical, gpu.device, pipeline_cache, n_slots, &fg_warm_why) ? 1 : 0;
                        } catch (const host::DeviceLost&) {  // (the drawing thread says it, at its next call)
                        }
                    });
                } catch (const std::system_error&) {
                }
            }
        }
        return fsr3_ready == 1;
    }

    // The motion pass's pipelines (draw_motion): its vertex shader (punchout/shaders/fsr3/motion.vert)
    // reads both frames' states, the fragment shader writes the difference into the RG16F motion
    // image; depth tested against the scene's own, nothing written to it.
    bool make_motion() {
        static_assert(sizeof(gx::State) == 312 * 16 && offsetof(gx::State, projection) == 200 * 16 &&
                          offsetof(gx::State, pixel_center) == 204 * 16,
                      "motion.vert's numbers for gx::State");
        motion_vs = module(gpu.device, kFsr3MotionVert, sizeof kFsr3MotionVert);
        size_t bytes = 0;
        const uint32_t* fs = host::fsr3::object_motion_shader(&bytes);
        motion_fs = module(gpu.device, fs, bytes);
        const VkDescriptorSetLayout sets[2] = {states_layout, states_layout};
        const VkPushConstantRange push[2] = {{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8}, {VK_SHADER_STAGE_VERTEX_BIT, 16, 4}};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = sets;
        pli.pushConstantRangeCount = 2;
        pli.pPushConstantRanges = push;
        if (vkCreatePipelineLayout(gpu.device, &pli, nullptr, &motion_layout) != VK_SUCCESS) return false;
        for (int small = 0; small < 2; ++small) {
            const VkPipelineShaderStageCreateInfo stages[2] = {
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, motion_vs, "main", nullptr},
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, motion_fs, "main", nullptr}};
            const VkVertexInputBindingDescription bind{0, small ? uint32_t(sizeof(gx::SmallVertex)) : uint32_t(sizeof(gx::Vertex)),
                                                       VK_VERTEX_INPUT_RATE_VERTEX};
            const VkVertexInputAttributeDescription attrs[2] = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, small ? uint32_t(offsetof(gx::SmallVertex, pos)) : uint32_t(offsetof(gx::Vertex, pos))},
                {14, 0, VK_FORMAT_R32G32B32_UINT, small ? uint32_t(offsetof(gx::SmallVertex, matrices)) : uint32_t(offsetof(gx::Vertex, matrices))}};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &bind;
            vi.vertexAttributeDescriptionCount = 2;
            vi.pVertexAttributeDescriptions = attrs;
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;  // (strips too: dynamic within the class)
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.frontFace = VK_FRONT_FACE_CLOCKWISE;  // (as the GX pipelines)
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = VK_TRUE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            VkPipelineColorBlendAttachmentState att{};
            att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 1;
            cb.pAttachments = &att;
            const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
                                          VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY};
            VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dy.dynamicStateCount = uint32_t(std::size(dyn));
            dy.pDynamicStates = dyn;
            const VkFormat motion_format = VK_FORMAT_R16G16_SFLOAT;
            VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            ri.colorAttachmentCount = 1;
            ri.pColorAttachmentFormats = &motion_format;
            ri.depthAttachmentFormat = depth_format;
            VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
            pci.stageCount = 2;
            pci.pStages = stages;
            pci.pVertexInputState = &vi;
            pci.pInputAssemblyState = &ia;
            pci.pViewportState = &vp;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pDepthStencilState = &ds;
            pci.pColorBlendState = &cb;
            pci.pDynamicState = &dy;
            pci.layout = motion_layout;
            if (vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &motion_pipelines[small]) != VK_SUCCESS) return false;
        }
        return true;
    }

    // Whether a state's projection is a perspective one (interp.cpp's test: its last row 0 0 -1 0).
    bool perspective(const gx::Frame& f, uint32_t state) {
        if (state >= persp.size()) return false;
        if (persp[state] < 0) {
            float row[4];
            f.states.read(state, offsetof(gx::State, projection) + 3 * sizeof row, row, sizeof row);
            persp[state] = row[2] == -1.0f && row[3] == 0.0f;
        }
        return persp[state] == 1;
    }

    // The frame's 3D scene: of the runs of draws between EFB copies and conversions, the one with
    // the most perspective draws, from its first to its last such draw (what's after it, the HUD
    // and the copies that read the EFB, is drawn whole afterwards). Its size, jitter and lens
    // into `scene`; off when the frame has none (menus) or FSR 3 isn't on.
    void find_scene(const gx::Frame& f, bool probing) {
        const bool had = scene.on;
        scene.on = false;
        fsr3_did = false;
        if (probing || !fsr3_on()) {
            fsr3_reset = true;
            return;
        }
        persp.assign(f.states.size(), int8_t(-1));
        size_t best = 0, run = 0, begin = 0, end = 0, run_begin = 0, run_end = 0;
        uint32_t state = 0, run_state = 0;
        for (size_t i = 0; i <= f.packets.size(); ++i) {
            if (i == f.packets.size() || f.packets[i].kind != gx::Packet::kDraw) {
                if (run > best) best = run, begin = run_begin, end = run_end, state = run_state;
                run = 0;
                continue;
            }
            const gx::Draw& d = f.draws[f.packets[i].index];
            if (!perspective(f, d.state)) continue;
            if (run++ == 0) run_begin = i, run_state = d.state;
            run_end = i + 1;
        }
        if (!best) {
            fsr3_reset = true;
            return;
        }
        scene.on = true;
        scene.begin = begin, scene.end = end;
        const float ratio = std::clamp(fsr3_div, 1.0f, 3.0f);
        const uint32_t w = std::max(uint32_t(float(efb.width) / ratio), 1u), h = std::max(uint32_t(float(efb.height) / ratio), 1u);
        if (!had || w != scene.w || h != scene.h) fsr3_reset = true;
        scene.w = w, scene.h = h;
        scene.sx = float(w) / float(kEfbWidth), scene.sy = float(h) / float(kEfbHeight);
        host::fsr3_upscale_jitter(int32_t(fsr3_index++), std::max(host::fsr3_upscale_phase_count(w, efb.width), 1), &scene.jx, &scene.jy);
        // The lens, from the first perspective draw's projection (XF 0x1020-0x1025): GX's
        // perspective rows give z' = a z + b, w' = -z, so far = b / a and near = b / (a - 1).
        float p[4][4];
        f.states.read(state, offsetof(gx::State, projection), p, sizeof p);
        const float a = p[2][2], b = p[2][3];
        const float n = b / (a - 1.0f), fa = b / a, fov = 2.0f * std::atan(1.0f / p[1][1]);
        const bool lens = std::isfinite(n) && std::isfinite(fa) && std::isfinite(fov) && n > 0.0f && fa > n && fov > 0.0f && fov < 3.1f;
        scene.near_z = lens ? n : 0.1f, scene.far_z = lens ? fa : 1000.0f, scene.fov_y = lens ? fov : 1.0f;
        // The motion: this frame's matrices paired with the frame before's (interp.hpp).
        const gx::Frame* prev = keep_replay ? held.get() : motion_prev.get();
        scene.motion = prev && prev->serial + 1 == f.serial && motion_blender.pair(*prev, f);
        scene.reset = fsr3_reset || !scene.motion || motion_blender.counts().cuts > 0;
        fsr3_reset = false;
    }

    // A draw of the scene: its viewport and scissor at the render size, the viewport moved by the jitter.
    bool scene_viewport(const gx::Draw& d, VkViewport& vp, VkRect2D& r) const {
        if (!draw_viewport(d, scene.sx, scene.sy, vp)) return false;
        vp.x += scene.jx, vp.y += scene.jy;
        const int32_t x0 = int32_t(std::floor(float(d.scissor[0]) * scene.sx)), y0 = int32_t(std::floor(float(d.scissor[1]) * scene.sy));
        const int32_t x1 = int32_t(std::ceil(float(d.scissor[0] + d.scissor[2]) * scene.sx)), y1 = int32_t(std::ceil(float(d.scissor[1] + d.scissor[3]) * scene.sy));
        r = {{x0, y0}, {uint32_t(std::max(0, x1 - x0)), uint32_t(std::max(0, y1 - y0))}};
        clamp_rect(r);
        return r.extent.width && r.extent.height;
    }

    // FSR 3 given up for this run, for want of memory for one of its images.
    void refuse_fsr3() {
        went_short("FSR 3 is off for now (a lower internal resolution needs less).");
        fsr3_ready = 0;
    }
    // A render-size image in GENERAL, made (again) where it isn't that size; true if it was.
    // (False too where there is no memory for it: `im` has no image then.)
    bool small_image(VkCommandBuffer cmd, Slot& s, Image& im, VkFormat format, VkImageUsageFlags usage) {
        if (im.image && im.width == scene.w && im.height == scene.h) return false;
        if (im.image) s.garbage.push_back({im, 0, 0});
        im = Image::try_create(gpu, scene.w, scene.h, format, usage);
        if (!im.image) return false;
        host::transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         host::is_depth(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
        return true;
    }

    // As the scene starts, upscaling: the EFB as it is, shrunk into its top left at the render size
    // (where the scene is drawn). Inside the EFB's rendering, which goes on after.
    void start_scene(VkCommandBuffer cmd, Slot& s) {
        if (scene.w == efb.width && scene.h == efb.height) return;
        vkCmdEndRendering(cmd);
        small_image(cmd, s, fsr3_color_small, kColor, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        small_image(cmd, s, fsr3_depth_small, depth_format, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        if (!fsr3_color_small.image || !fsr3_depth_small.image) {  // (this frame is drawn whole, as without FSR 3)
            refuse_fsr3();
            scene.on = false;
            begin_efb(cmd);
            return;
        }
        barrier(cmd);
        VkImageBlit b{};
        b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = {int32_t(efb.width), int32_t(efb.height), 1};
        b.dstOffsets[1] = {int32_t(scene.w), int32_t(scene.h), 1};
        vkCmdBlitImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, fsr3_color_small.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
        if (depth_blits) {
            b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdBlitImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
        }
        barrier(cmd);
        VkImageCopy c{};
        c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.extent = {scene.w, scene.h, 1};
        vkCmdCopyImage(cmd, fsr3_color_small.image, VK_IMAGE_LAYOUT_GENERAL, efb.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        if (depth_blits) {
            c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImage(cmd, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        }
        barrier(cmd);
        begin_efb(cmd);
    }

    // The scene's motion: every draw of it that tests and writes depth drawn again into the motion
    // image (zeros first) with its position from this frame's state and from the last frame's,
    // depth tested against the scene's depth as it was drawn (the same viewport, jitter and
    // scissor), nothing written to that. Draws with nothing of the frame before to pair with
    // (interp.hpp) move with nothing, as the newer frame has them.
    void draw_motion(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, VkDescriptorSet now_set) {
        fsr3_inputs.motion(cmd, slot, efb_depth.view, VK_IMAGE_LAYOUT_GENERAL, nullptr, scene.jx, scene.jy);
        if (!scene.motion) return;
        ensure(s.motion_states, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        motion_blender.states(f, 0.0f, static_cast<gx::State*>(s.motion_states.mapped));
        VkDescriptorSet before_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.motion_states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = before_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        // (The depth attachment is stored as well: the camera's motion pass and finish_scene's copy of
        // it read the depth, and must be done before the depth tests' stores, or a write follows a read
        // unordered.)
        mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
        mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                           VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = fsr3_inputs.motion_view();
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.imageView = efb_depth.view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {scene.w, scene.h}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &ri);
        const VkDescriptorSet sets[2] = {now_set, before_set};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_layout, 0, 2, sets, 0, nullptr);
        int bound = -1, bound_geometry = -1;
        for (size_t pi = scene.begin; pi < scene.end; ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pk.kind != gx::Packet::kDraw) continue;
            const gx::Draw& d = f.draws[pk.index];
            if (d.pipeline.topology != 0 || !d.depth_test || !d.depth_write) continue;
            // The draw's own test, made to pass where it is what's seen (equal).
            VkCompareOp op;
            switch (VkCompareOp(d.depth_func)) {
                case VK_COMPARE_OP_LESS: case VK_COMPARE_OP_LESS_OR_EQUAL: case VK_COMPARE_OP_EQUAL: op = VK_COMPARE_OP_LESS_OR_EQUAL; break;
                case VK_COMPARE_OP_GREATER: case VK_COMPARE_OP_GREATER_OR_EQUAL: op = VK_COMPARE_OP_GREATER_OR_EQUAL; break;
                default: continue;
            }
            VkViewport vp;
            VkRect2D r;
            if (!scene_viewport(d, vp, r) || d.scissor[2] <= 0 || d.scissor[3] <= 0) continue;
            const int small = d.pipeline.small_vertices ? 1 : 0;
            if (small != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_pipelines[small]);
                bound = small;
            }
            if (geometry_of(d) != bound_geometry) {
                const VkDeviceSize at = small && !d.kept ? small_at : 0;
                vkCmdBindVertexBuffers(cmd, 0, 1, d.kept ? &kept_from(kept_vertices, kept_local_vertices) : &s.vertices.buffer, &at);
                vkCmdBindIndexBuffer(cmd, d.kept ? kept_from(kept_indices, kept_local_indices) : s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                bound_geometry = geometry_of(d);
            }
            const float half[2] = {vp.width * 0.5f, vp.height * 0.5f};
            vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof half, half);
            vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_VERTEX_BIT, 16, 4, &d.state);
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &r);
            vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull));
            vkCmdSetDepthCompareOp(cmd, op);
            if (d.direct) {
                vkCmdSetPrimitiveTopology(cmd, d.direct == 2 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            } else {
                vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            }
            ++fsr3_motion_draws;
        }
        vkCmdEndRendering(cmd);
    }

    // At the scene's end (inside the EFB's rendering, which goes on after): its motion, then FSR 3
    // from the scene's colour, depth and motion into its output, which is copied over the whole EFB;
    // upscaling, the scene's depth is scaled up over the EFB's too, for what's drawn after.
    void finish_scene(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, VkDescriptorSet now_set) {
        fsr3_join();
        vkCmdEndRendering(cmd);
        if (fsr3_inputs.needs_images(scene.w, scene.h, efb.width, efb.height)) {
            vkDeviceWaitIdle(gpu.device);  // (the old images may be read by a frame still drawing)
            if (!fsr3_inputs.make_images(cmd, scene.w, scene.h, efb.width, efb.height)) {
                refuse_fsr3();
                begin_efb(cmd);
                return;
            }
            scene.reset = true;
        }
        small_image(cmd, s, fsr3_depth_small, depth_format, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        if (!fsr3_depth_small.image) {
            refuse_fsr3();
            begin_efb(cmd);
            return;
        }
        barrier(cmd);
        VkImageCopy c{};
        c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        c.extent = {scene.w, scene.h, 1};
        vkCmdCopyImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        draw_motion(cmd, s, f, now_set);
        barrier(cmd);
        host::Fsr3UpscaleInput in{};
        in.color = efb.view, in.depth = efb_depth.view, in.motion = fsr3_inputs.motion_view(), in.output = fsr3_inputs.output_view();
        in.render_w = scene.w, in.render_h = scene.h, in.out_w = efb.width, in.out_h = efb.height;
        in.jitter_x = scene.jx, in.jitter_y = scene.jy;
        const uint64_t now = gx::now_ns();
        in.dt_ms = fsr3_last_ns ? std::clamp(float(double(now - fsr3_last_ns) / 1e6), 1.0f, 100.0f) : 16.7f;
        fsr3_last_ns = now;
        in.near_z = scene.near_z, in.far_z = scene.far_z, in.fov_y = scene.fov_y;
        in.reset = scene.reset;
        in.hdr = false;
        in.sharpness = fsr3_sharpness;
        if (!host::fsr3_upscale_record(cmd, in)) {
            rt::log("render: FSR 3 is off: the upscaler failed");  // (from the next frame; this one's scene stays as drawn)
            fsr3_ready = 0;
            begin_efb(cmd);
            return;
        }
        fsr3_last = in;
        fsr3_did = true;
        barrier(cmd);
        c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.extent = {efb.width, efb.height, 1};
        vkCmdCopyImage(cmd, fsr3_inputs.output_image(), VK_IMAGE_LAYOUT_GENERAL, efb.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        if (depth_blits && (scene.w != efb.width || scene.h != efb.height)) {
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            b.srcOffsets[1] = {int32_t(scene.w), int32_t(scene.h), 1};
            b.dstOffsets[1] = {int32_t(efb.width), int32_t(efb.height), 1};
            vkCmdBlitImage(cmd, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
        }
        barrier(cmd);
        begin_efb(cmd);
        static const bool trace = [] { const char* e = std::getenv("PUNCHOUT_FSR3_TRACE"); return e && *e && *e != '0'; }();
        if (trace && ++fsr3_frames % 60 == 0) {
            rt::log("fsr3: scene packets %llu-%llu of %llu, %ux%u, jitter %.3f %.3f, near %.3f far %.1f fov %.3f, motion %d (%llu draws a frame), reset %d, pairs %u/%u, cuts %u",
                    static_cast<unsigned long long>(scene.begin), static_cast<unsigned long long>(scene.end), static_cast<unsigned long long>(f.packets.size()),
                    scene.w, scene.h, scene.jx, scene.jy, scene.near_z, scene.far_z, scene.fov_y, int(scene.motion),
                    static_cast<unsigned long long>(fsr3_motion_draws / 60), int(in.reset), motion_blender.counts().paired, motion_blender.counts().loads,
                    motion_blender.counts().cuts);
            fsr3_motion_draws = 0;
        }
    }

    // Frame generation, before the frame's (last) copy to the frame buffer `c`, after a scene FSR 3
    // upscaled: the whole EFB (the HUD and all) beside the scene's output (without), and from those,
    // the depth and the motion, the frame halfway between the one before and this one, into fg_out;
    // then that copied to a picture as `c` copies the EFB (fg_picture). Inside the EFB's rendering.
    void make_between(VkCommandBuffer cmd, Slot& s, const gx::Copy& c, uint64_t serial) {
        fg_picture = nullptr;
        fsr3_join();
        if (fg_ready < 0) {
            std::string why;
            fg_ready = host::fsr3_fg_init(gpu.physical, gpu.device, pipeline_cache, slot_count(), &why) ? 1 : 0;
            if (!fg_ready) rt::log("render: FSR 3 frame generation is off: %s", why.c_str());
        }
        if (fg_ready != 1) return;
        vkCmdEndRendering(cmd);
        if (!fg_out.image || fg_out.width != efb.width || fg_out.height != efb.height) {
            vkDeviceWaitIdle(gpu.device);
            if (fg_out.image) fg_out.destroy(gpu), fg_with_hud.destroy(gpu);
            fg_with_hud = Image::try_create(gpu, efb.width, efb.height, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            fg_out = Image::try_create(gpu, efb.width, efb.height, kColor, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
            if (!fg_with_hud.image || !fg_out.image) {
                if (fg_with_hud.image) fg_with_hud.destroy(gpu);
                if (fg_out.image) fg_out.destroy(gpu);
                went_short("FSR 3's frame generation is off for now (a lower internal resolution needs less).");
                fg_ready = 0;
                begin_efb(cmd);
                return;
            }
            host::transition(cmd, fg_with_hud.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, fg_out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        }
        barrier(cmd);
        VkImageCopy r{};
        r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.extent = {efb.width, efb.height, 1};
        vkCmdCopyImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, fg_with_hud.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        barrier(cmd);
        host::Fsr3FgInput in{};
        in.hudless = fsr3_inputs.output_image(), in.with_hud = fg_with_hud.image, in.out = fg_out.image;
        in.hudless_v = fsr3_inputs.output_view(), in.with_hud_v = fg_with_hud.view, in.out_v = fg_out.view;
        in.fmt = kColor;
        in.w = efb.width, in.h = efb.height;
        in.depth = fsr3_depth_small.view, in.motion = fsr3_inputs.motion_view();
        in.render_w = fsr3_last.render_w, in.render_h = fsr3_last.render_h;
        in.jitter_x = fsr3_last.jitter_x, in.jitter_y = fsr3_last.jitter_y;
        in.near_z = fsr3_last.near_z, in.far_z = fsr3_last.far_z, in.fov_y = fsr3_last.fov_y, in.dt_ms = fsr3_last.dt_ms;
        in.reset = fsr3_last.reset;
        // The game's frame (not a count of calls): frames skipped (frame generation off a while, the
        // frame rate set back to the game's) are seen as a gap, and the history isn't blended over it.
        in.frame_id = serial;
        in.slot = slot;
        if (host::fsr3_fg_needs_images(in)) vkDeviceWaitIdle(gpu.device);
        if (!host::fsr3_fg_record(cmd, in)) {
            rt::log("render: FSR 3 frame generation is off: it failed");
            fg_ready = 0;
            begin_efb(cmd);
            return;
        }
        barrier(cmd);
        begin_efb(cmd);
        fg_next = (fg_next + 1) % 3;
        copy(cmd, s, c, &fg_made[fg_next], fg_out.view, false);
        // Not after a reset: nothing to go from (the made frame is this one).
        if (!in.reset) fg_picture = &fg_made[fg_next];
    }

    // Frames done with (Renderer::finished): kept while FSR 3 runs, for the next one's motion.
    void finished(std::unique_ptr<gx::Frame> f) {
        if (fsr3_div > 0.0f && fsr3_ready != 0) std::swap(f, motion_prev);
        else if (motion_prev) gx::recycle_frame(std::move(motion_prev));
        if (f) gx::recycle_frame(std::move(f));
    }

    // ---- pictures between frames (interp.hpp; Mario Kart's)

    // The EFB as this frame starts (colour and depth), into start_color and start_depth.
    // With multisampling, the samples (a frame's last pass resolves nothing): start_color and
    // start_depth are multisampled too, and a picture between copies them into its own samples.
    // False: no memory for them.
    bool keep_start(VkCommandBuffer cmd) {
        if (between_refused) return false;
        const bool fresh = !start_color.image;
        if (fresh) {
            if (!(samples > 1 ? make_samples(start_color, start_depth)
                              : make_pair(start_color, start_depth, efb.width, efb.height, kEfbUsage, kDepthUsage))) {
                refuse_between();
                return false;
            }
            host::transition(cmd, start_color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, start_depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
        }
        if (samples > 1) copy_whole(cmd, efb_ms, efb_depth_ms, start_color, start_depth);
        else copy_whole(cmd, efb, efb_depth, start_color, start_depth);
        return true;
    }
    void refuse_between() {
        if (std::exchange(between_refused, true)) return;
        went_short("the frame rate is the game's own for now, with no pictures between its frames (a lower internal resolution needs less).");
    }
    // Colour and depth images of the EFB's size, all in GENERAL layout, from one pair to the other.
    void copy_whole(VkCommandBuffer cmd, const Image& from_color, const Image& from_depth, const Image& to_color, const Image& to_depth) {
        barrier(cmd);
        VkImageCopy r{};
        r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.extent = {efb.width, efb.height, 1};
        vkCmdCopyImage(cmd, from_color.image, VK_IMAGE_LAYOUT_GENERAL, to_color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        r.srcSubresource.aspectMask = r.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        vkCmdCopyImage(cmd, from_depth.image, VK_IMAGE_LAYOUT_GENERAL, to_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        barrier(cmd);
    }

    void discard_held() {
        // Replay commands read the held frame's slot buffers and descriptors.
        // Finish them before an ordinary frame can reuse either slot.
        if (held) {
            const VkFence fences[2] = {between[0].fence, between[1].fence};
            for (VkFence fence : fences) host::wait_fence(gpu.device, fence, "a picture between frames");
        }
        if (held_prev) gx::recycle_frame(std::move(held_prev));
        if (held) gx::recycle_frame(std::move(held));
        replay.clear();
        fg_picture = nullptr;
        can_blend = start_kept = false;
        blender = {};
        why_not = -1;
    }

    // The frame just drawn is kept, with the one before it, for render_between.
    void render_held(std::unique_ptr<gx::Frame> f) {
        // PUNCHOUT_INTERP_LOG: what the pictures between cost, every 600 frames (with interp.cpp's lines in its file).
        static const bool costs = [] { const char* e = std::getenv("PUNCHOUT_INTERP_LOG"); return e && *e; }();
        if (costs && ++cost_frames >= 600) {
            rt::log("render: pictures between frames, the last 600 frames: %llu pictures, %.3f ms each on this thread, %.3f ms on the GPU (%u views, %llu draws in the newest frame)",
                    static_cast<unsigned long long>(cost_pictures), cost_pictures ? double(cost_cpu_ns) / 1e6 / double(cost_pictures) : 0.0,
                    cost_gpu_timed ? double(cost_gpu_ns) / 1e6 / double(cost_gpu_timed) : 0.0, blender.counts().views,
                    static_cast<unsigned long long>(held ? held->draws.size() : 0));
            cost_frames = cost_pictures = cost_cpu_ns = cost_gpu_ns = cost_gpu_timed = 0;
        }
        // The frame before didn't clear the whole EFB as it ended: this one's start is kept.
        const auto clears = [](const gx::Frame& fr) {
            if (fr.copies.empty()) return false;
            const gx::Copy& c = fr.copies.back();
            return c.to_xfb && c.clear && c.clear_color && c.clear_depth;
        };
        start_wanted = held && !held->copies.empty() && held->copies.back().to_xfb && !clears(*held);
        // The frame generation's picture belongs to the held frame: this one makes its own or has
        // none (no 3D scene, frame generation switched off, a failed upscale). Kept, the last one
        // made was shown again between every later frame, a frozen fight picture flashing.
        fg_picture = nullptr;
        keep_replay = true;
        render(*f);
        keep_replay = false;
        start_kept = start_wanted;
        start_wanted = false;
        if (held_prev) gx::recycle_frame(std::move(held_prev));
        held_prev = std::move(held);
        held = std::move(f);
        can_blend = false;
        // Why a frame has no pictures between, said when the reason changes.
        const auto because = [this](int why, const char* text) {
            if (why != why_not) rt::log("render: pictures between frames: %s", text);
            why_not = why;
        };
        if (!held_prev || held_prev->copies.empty() || held->copies.empty()) return;
        // A picture between starts from what the frame started from. That is known
        // without keeping a copy of the EFB when the frame before ended by clearing
        // it; otherwise it was kept as the frame started (keep_start).
        const gx::Copy& last = held_prev->copies.back();
        if (!last.to_xfb || !held->copies.back().to_xfb || (!start_kept && !clears(*held_prev))) {
            char text[160];
            std::snprintf(text, sizeof text, "none, the frame before didn't end by clearing the EFB (to the frame buffer %d, clear %d, colour %d, depth %d)",
                          last.to_xfb, last.clear, last.clear_color, last.clear_depth);
            return because(1 + last.to_xfb + 2 * last.clear + 4 * last.clear_color + 8 * last.clear_depth, text);
        }
        between_clear = last;
        can_blend = blender.pair(*held_prev, *held);
        // (Nothing moved since the frame before: the frame is shown again, not drawn again. Not said:
        // a scene can stand still every other frame.)
        if (!can_blend && blender.counts().still) return;
        const interp::Blender::Counts& n = blender.counts();
        char text[200];
        std::snprintf(text, sizeof text, "none, nothing pairs with the frame before (a change of scene: %zu cameras, %zu before, %u of them cut; %u matrices, %u paired)",
                      held->views.size(), held_prev->views.size(), n.cuts, n.loads, n.paired);
        because(can_blend ? 0 : 21, can_blend ? "drawn" : text);
    }

    // The held frame's picture at `phase` between the frame before (0) and itself
    // (1): its draws again, into an EFB of their own, with the blended states.
    // Texture copies aren't made again (the frame's own, made when it was drawn,
    // are what its draws sample, and what the next frame finds): only what they
    // clear is cleared. Null when this frame can't be blended; the caller then
    // shows the frame's own picture.
    const Image* render_between(float phase) {
        // With FSR 3 the frame drawn again would be without it: its frame generation's made frame
        // (the one half way between the frame before and the held one) up to three quarters, then
        // the held frame's own. Not only from a quarter: below it the caller showed the held frame
        // itself, so where a tick's first picture came early (144 and 165 Hz, 300 Hz) the pictures
        // went newest, half way, newest, everything jumping back and forth.
        if (fsr3_div > 0.0f && fsr3_ready != 0) return held && phase < 0.75f ? fg_picture : nullptr;
        if (!held || !can_blend || between_refused) return nullptr;
        between_next = (between_next + 1) % 3;
        return draw_picture(phase, between_xfb[between_next]);
    }
    const Image* draw_picture(float phase, Image& picture) {
        const uint64_t cost0 = gx::now_ns();
        ++cost_pictures;
        const gx::Frame& f = *held;
        between_slot ^= 1u;
        Slot& s = between[between_slot];
        host::wait_fence(gpu.device, s.fence, "a frame");
        recycle(s);  // (a picture made again at a new size left its old image here)
        const unsigned q = 2 * kMaxSlots + 2 * between_slot;
        if (between_timed[between_slot]) {
            uint64_t t[2];
            if (vkGetQueryPoolResults(gpu.device, timestamps, q, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                const uint64_t ns = uint64_t(double((t[1] - t[0]) & tick_mask) * ns_per_tick);
                between_gpu_ns += ns, ++between_gpu_timed, cost_gpu_ns += ns, ++cost_gpu_timed;
            }
            between_timed[between_slot] = false;
        }
        reset_descriptors(s);
        ensure(s.states, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        blender.states(f, phase, static_cast<gx::State*>(s.states.mapped));
        if (!efb_between.image) {
            const bool made = make_pair(efb_between, efb_depth_between, efb.width, efb.height, kEfbUsage, kDepthUsage);
            if (!made || !make_samples(efb_ms_between, efb_depth_ms_between)) {
                if (made) efb_between.destroy(gpu), efb_depth_between.destroy(gpu);
                refuse_between();
                return nullptr;
            }
            one_time([&](VkCommandBuffer c) {
                host::transition(c, efb_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                host::transition(c, efb_depth_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
                clear_samples(c, efb_ms_between, efb_depth_ms_between, nullptr);
            });
        }
        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBuffer cmd = s.cmd;
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, q, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps, q);
        }
        VkDescriptorSet states_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = states_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
        // The frame's vertices and indices are where its own drawing left them.
        const Slot& drawn = slots[slot];
        swap_between();  // (copies and clears go by these)
        barrier(cmd);
        lazy = false;  // (one pass but for its copies and conversions; what is owed stays the frame's own EFB's)
        // With multisampling, what each pass resolves: only copies to the frame buffer and conversions read the EFB.
        if (samples > 1) plan_resolves(f, true, resolve_need), efb_resolve = resolve_need[0];
        if (start_kept) {  // the EFB as the frame started, kept as it was drawn
            if (samples > 1) copy_whole(cmd, start_color, start_depth, efb_ms, efb_depth_ms);
            else copy_whole(cmd, start_color, start_depth, efb, efb_depth);
            begin_efb(cmd);
        } else {  // the frame before's clear
            begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, {.clear = &between_clear}, {.clear = &between_clear});
        }
        VkPipeline bound = VK_NULL_HANDLE;
        VkDescriptorSet bound_textures = VK_NULL_HANDLE;
        bool fresh = true;  // nothing set since the pass began or a copy
        gx::PipelineKey blend_key{};
        uint8_t bound_geometry = 0;
        const float sc = float(scale);
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pk.kind != gx::Packet::kDraw && samples > 1) efb_resolve = resolve_need[pi + 1];  // (for the pass it begins, if it ends one)
            if (pk.kind == gx::Packet::kCopy) {
                copy(cmd, s, f.copies[pk.index], &picture);
                bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
                continue;
            }
            if (pk.kind == gx::Packet::kConvert) {
                // A change of the EFB's pixel format (Punch-Out's frames make one part way: Mario
                // Kart's renderer gave those no pictures between): converted again, as drawn.
                convert(cmd, s, pk.index);
                bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
                continue;
            }
            const Replay& rp = replay[pk.index];
            if (!rp.pipeline) continue;  // not drawn in the frame either (an empty viewport or scissor)
            const gx::Draw& d = f.draws[pk.index];
            VkRect2D r{{d.scissor[0] * int(scale), d.scissor[1] * int(scale)}, {uint32_t(d.scissor[2]) * scale, uint32_t(d.scissor[3]) * scale}};
            clamp_rect(r);
            if (r.extent.width == 0 || r.extent.height == 0) continue;
            if (rp.pipeline != bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, rp.pipeline), bound = rp.pipeline;
            if (gpu.dynamic_blend && (fresh || std::memcmp(&d.pipeline, &blend_key, sizeof blend_key) != 0))
                set_dynamic_blend(cmd, d.pipeline), blend_key = d.pipeline;
            if (fresh || geometry_of(d) != bound_geometry) bind_geometry(cmd, drawn, d), bound_geometry = geometry_of(d);
            if (fresh) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, 0, nullptr);
            }
            if (rp.textures != bound_textures)
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &rp.textures, 0, nullptr), bound_textures = rp.textures;
            // (The dynamic state is set for every draw here.)
            const VkViewport vp{d.viewport[0] * sc, d.viewport[1] * sc, d.viewport[2] * sc, d.viewport[3] * sc,
                                std::clamp(d.viewport[4], 0.0f, 1.0f), std::clamp(d.viewport[5], 0.0f, 1.0f)};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &r);
            vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull));
            vkCmdSetDepthTestEnable(cmd, d.depth_test);
            vkCmdSetDepthWriteEnable(cmd, d.depth_write);
            vkCmdSetDepthCompareOp(cmd, VkCompareOp(d.depth_func));
            float point = 1.0f;
            if (d.pipeline.topology == 1 && gpu.wide_lines) vkCmdSetLineWidth(cmd, std::clamp(float(d.line_width) / 6.0f * sc, 1.0f, gpu.max_line_width));
            else if (d.pipeline.topology == 2) point = std::clamp(float(d.point_size) / 6.0f * sc, 1.0f, gpu.max_point_size);
            Push push{d.state, d.has, 0u, sc, point};
            if (blends_by_first(d.pipeline)) push.flags |= 1u;
            if (d.pipeline.logic && !gpu.logic_op) push.flags |= kLogicBlend[d.pipeline.logic - 1u].help << 4;
            if (true_color) push.flags |= 0x100u;
            if (!gpu.sampler_lod_bias) push.flags |= shader_lod_bias();
            vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            static constexpr VkPrimitiveTopology kStrip[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
            vkCmdSetPrimitiveTopology(cmd, d.direct == 2 ? kStrip[d.pipeline.topology] : kTopologyLists[d.pipeline.topology]);
            if (d.direct) vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            else vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            fresh = false;
        }
        vkCmdEndRendering(cmd);
        swap_between();
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, q + 1);
            between_timed[between_slot] = true;
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        submit(s);
        cost_cpu_ns += gx::now_ns() - cost0;
        return picture.image ? &picture : nullptr;
    }

    void swap_between() {  // the EFB's images and those for pictures between frames
        std::swap(efb, efb_between), std::swap(efb_depth, efb_depth_between);
        std::swap(efb_ms, efb_ms_between), std::swap(efb_depth_ms, efb_depth_ms_between);
        std::swap(stale, stale_between);
    }

    void destroy() {
        if (images_hooked) gx::set_texture_images(nullptr);  // (waits for a make_ahead under way)
        finish_boot_ubers(true);
        vkDeviceWaitIdle(gpu.device);
        destroy_samples(efb_ms, efb_depth_ms);
        destroy_samples(efb_ms_between, efb_depth_ms_between);
        if (efb_between.image) efb_between.destroy(gpu), efb_depth_between.destroy(gpu);
        if (start_color.image) start_color.destroy(gpu), start_depth.destroy(gpu);
        for (Image& x : between_xfb) destroy_image(x);  // (copies: in a block, or with memory of their own)
        for (Image* x : {&fg_made[0], &fg_made[1], &fg_made[2]}) destroy_image(*x);
        for (Image* x : {&fg_with_hud, &fg_out, &fsr3_color_small, &fsr3_depth_small})
            if (x->image) x->destroy(gpu);
        fsr3_join();
        host::fsr3_fg_shutdown();
        host::fsr3_upscale_shutdown();
        fsr3_inputs.destroy();
        for (VkPipeline p : motion_pipelines)
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
        if (motion_layout) vkDestroyPipelineLayout(gpu.device, motion_layout, nullptr);
        for (VkShaderModule m : {motion_vs, motion_fs})
            if (m) vkDestroyShaderModule(gpu.device, m, nullptr);
        if (motion_prev) gx::recycle_frame(std::move(motion_prev));
        for (Slot* each : {&slots[0], &slots[1], &slots[2], &between[0], &between[1]}) {
            Slot& s = *each;
            for (Spare& g : s.garbage) destroy_image(g.image);
            for (Buffer& b : s.old_buffers) b.destroy(gpu);
            s.vertices.destroy(gpu);
            s.indices.destroy(gpu);
            s.states.destroy(gpu);
            s.staging.destroy(gpu);
            s.lasting.destroy(gpu);
            s.motion_states.destroy(gpu);
            vkDestroyDescriptorPool(gpu.device, s.descriptors, nullptr);
            for (VkDescriptorPool more : s.more_descriptors) vkDestroyDescriptorPool(gpu.device, more, nullptr);
            vkDestroyFence(gpu.device, s.fence, nullptr);
            vkDestroyCommandPool(gpu.device, s.pool, nullptr);
        }
        for (Buffer* b : {&kept_vertices, &kept_indices, &kept_local_vertices, &kept_local_indices}) b->destroy(gpu);
        for (auto& [k, t] : textures) destroy_image(t.image);
        if (efb_depth_sampler) vkDestroySampler(gpu.device, efb_depth_sampler, nullptr);
        for (Spare& sp : spares) destroy_image(sp.image);
        for (auto& [k, x] : xfbs) destroy_image(x);
        for (auto& [k, im] : made_ahead) destroy_image(im);
        made_ahead.clear();
        for (Block& k : blocks)
            if (k.memory) vkFreeMemory(gpu.device, k.memory, nullptr);
        blocks.clear(), placed.clear();
        stop_specialization();
        for (auto& [k, p] : pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, p] : clear_pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, p] : copy_pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        vkDestroySampler(gpu.device, efb_sampler, nullptr);
        for (VkPipelineLayout l : {gx_layout, clear_layout, copy_layout}) vkDestroyPipelineLayout(gpu.device, l, nullptr);
        for (VkDescriptorSetLayout l : {states_layout, textures_layout, copy_set_layout}) vkDestroyDescriptorSetLayout(gpu.device, l, nullptr);
        for (VkShaderModule m : {gx_vert, gx_frag, gx_frag_depth, fs_vert, clear_frag, copy_frag}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : {gx_frag_cover, gx_frag_early, gx_frag_early_ms, gx_frag_early_cover}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_cover_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : {gx_frag_ms, gx_frag_depth_ms}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages_ms) vkDestroyShaderModule(gpu.device, m, nullptr);
        if (timestamps) vkDestroyQueryPool(gpu.device, timestamps, nullptr);
        efb.destroy(gpu);
        if (efb_other.image) efb_other.destroy(gpu);
        efb_depth.destroy(gpu);
        white.destroy(gpu);
    }
};

void Renderer::set_specialization(bool on) { impl_->specialize_on = on; }
Renderer::Renderer(host::Gpu& gpu, unsigned scale, unsigned anisotropy, unsigned msaa) : impl_(std::make_unique<Impl>(gpu, scale)) {
    impl_->wanted_samples = msaa;  // (create keeps what the device has of it)
    impl_->create();
    impl_->set_anisotropy(anisotropy);
    if (Impl::ahead_on()) {
        const gx::TextureImages hooks{&Impl::make_ahead_hook, &Impl::drop_ahead_hook, impl_.get()};
        gx::set_texture_images(&hooks);
        impl_->images_hooked = true;
    }
}
void Renderer::set_anisotropy(unsigned level) { impl_->set_anisotropy(level); }
void Renderer::give_back_memory() {
    host::check(vkDeviceWaitIdle(impl_->gpu.device), "vkDeviceWaitIdle before memory is given back");
    rt::log("render: the system is short of memory: %zu spare images given back", impl_->give_back_spares());
}
void Renderer::set_lod_bias(float bias) { impl_->set_lod_bias(bias); }
void Renderer::set_true_color(bool on) { impl_->true_color = on; }
void Renderer::set_msaa(unsigned samples) { impl_->wanted_samples = impl_->supported_samples(samples); }
void Renderer::set_fsr3(Fsr3 mode, bool frame_generation, float sharpness) {
    Impl& m = *impl_;
    const float div = fsr3_allowed(mode, m.scale) ? fsr3_ratio(mode) : 0.0f;
    if (div != m.fsr3_div) m.fsr3_reset = true, m.fg_picture = nullptr;
    m.fsr3_div = div;
    m.fsr3_fg_wanted = frame_generation;
    m.fsr3_sharpness = std::clamp(sharpness, 0.0f, 1.0f);
}
void Renderer::finished(std::unique_ptr<gx::Frame> frame) { impl_->finished(std::move(frame)); }
unsigned Renderer::scale() const { return impl_->scale; }
std::string Renderer::take_notice() {
    const std::lock_guard lock(impl_->notice_lock);
    return std::exchange(impl_->notice, {});
}
EfbTraffic Renderer::efb_traffic() const { return impl_->traffic; }
bool Renderer::early_cover() {
#if defined(__APPLE__)
    return false;
#else
    static const bool on = [] { const char* e = std::getenv("PUNCHOUT_EARLY_COVER"); return !e || std::strcmp(e, "0") != 0; }();
    return on;
#endif
}
unsigned Renderer::msaa() const { return impl_->wanted_samples; }
unsigned Renderer::max_msaa() const { return impl_->max_samples; }
bool Renderer::fsr3_holding() const { return impl_->fsr3_ready == 1 && !impl_->fsr3_released; }
VkPipelineCache Renderer::pipeline_cache() const { return impl_->pipeline_cache; }
void Renderer::save_now() {
    if (impl_->saves_off.load(std::memory_order_relaxed)) return;
    // The records the saver hasn't taken, and those the drawing thread hasn't handed it yet (the
    // pipelines first met in the last 20 s: they were lost when the game ended itself, and were
    // compiled again at the next start). Under save_io: a periodic save under way finishes first.
    const std::lock_guard io(impl_->save_io);
    std::vector<uint8_t> keys;
    {
        std::lock_guard lock(impl_->spec_lock);
        keys.swap(impl_->keys_to_write);
        keys.insert(keys.end(), impl_->keys_new.begin(), impl_->keys_new.end());
        impl_->keys_new.clear();
        impl_->keys_waiting.store(false, std::memory_order_relaxed);
    }
    impl_->save_now(keys);
}
bool Renderer::kept_copied() const { return impl_->kept_local_vertices.size && impl_->kept_local_indices.size; }
Renderer::~Renderer() { impl_->destroy(); }
void Renderer::lose_device(LoseAt at) { impl_->lose_at = at; }
bool Renderer::leave_out(gx::Frame& frame) {
    if (!impl_->leave_out(frame)) return false;
    gx::recorder_stats().left_out.fetch_add(1, std::memory_order_relaxed);
    return true;
}
void Renderer::render(gx::Frame& frame) {
    const uint64_t t0 = gx::now_ns();
    impl_->render(frame);
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
void Renderer::render_held(std::unique_ptr<gx::Frame> frame) {
    const uint64_t t0 = gx::now_ns();
    impl_->render_held(std::move(frame));
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
const host::Image* Renderer::render_between(float phase) { return impl_->render_between(phase); }
const gx::Frame* Renderer::held() const { return impl_->held.get(); }
void Renderer::discard_held() { impl_->discard_held(); }
const interp::Blender::Counts& Renderer::pairing() const { return impl_->blender.counts(); }
uint64_t Renderer::between_gpu_ns() const { return impl_->between_gpu_ns; }
uint64_t Renderer::between_timed() const { return impl_->between_gpu_timed; }
double Renderer::between_gpu_ms() const {
    return impl_->between_gpu_timed ? double(impl_->between_gpu_ns) / 1e6 / double(impl_->between_gpu_timed) : 0.0;
}
void Renderer::set_shown(const host::Image* image) { impl_->shown = image ? image->image : VK_NULL_HANDLE; }
const host::Image* Renderer::xfb(uint32_t address) const {
    const auto it = impl_->xfbs.find(address & 0x1FFFFFFFu);
    return it == impl_->xfbs.end() ? nullptr : &it->second;
}

}  // namespace punchout
