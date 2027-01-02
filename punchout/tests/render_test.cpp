// The renderer end to end, without the game: GX register writes as a game
// makes them go through the real recorder (punchout/src/recorder.cpp) and
// renderer (renderer.cpp) on a Vulkan device, and the frame copied to the
// external frame buffer is read back and checked pixel by pixel.
//
// Covers what the game's boot screens don't reach: logic ops (with the GPU's
// own and with the blending approximation), line widths and point sizes (and
// their one-pixel fallbacks), Z textures (late and early Z), EFB copies of
// depth, and the RG8/GB8 copy formats; and pictures between two frames
// (Renderer::render_between, Mario Kart's cases); and, case by case, the arithmetic
// of the GX shaders (lights, texture coordinates, the TEV, fog, copies). Exit 77 (skipped) without a
// Vulkan 1.3 device.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "gx.hpp"
#include "kept_geometry.hpp"
#include "recorder.hpp"
#include "renderer.hpp"
#include "texture.hpp"
#include "shaders.inc"
#include "fsr3_shaders.inc"
#include "fsr3_inputs.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/vulkan.hpp"
#include "../../host/tests/strange_memory.hpp"
#include "qilin/rt/system.hpp"

// The renderer's pictures between frames ask whether the tagged matrix loader is in the build
// (interp::supported): here it isn't, and the tests tag their loads themselves.
namespace punchout::mtxtag {
bool installed() { return false; }
}  // namespace punchout::mtxtag

namespace rt = qilin::rt;
namespace host = qilin::host;
namespace gx = punchout::gx;
namespace interp = punchout::interp;

namespace {

int g_failures = 0;
// PUNCHOUT_MSAA=n: the renderers here multisample (Renderer::set_msaa), as the setting would.
unsigned env_msaa() {
    const char* e = std::getenv("PUNCHOUT_MSAA");
    return e ? unsigned(std::clamp(std::atoi(e), 1, 8)) : 1u;
}

std::function<void()> g_read_again;  // (Target's: says whether the picture of the first failed check is the same read again)
void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok && ++g_failures == 1 && g_read_again) g_read_again();
}

uint32_t f2u(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

constexpr uint32_t kXfb = 0x00500000u, kTexI8 = 0x00300000u, kCopyTex = 0x00400000u, kScratch = 0x00600000u;

// GX's registers, as gpu.cpp keeps them, and the writes it makes.
struct Gx {
    uint32_t cp[256] = {}, xf[0x1058] = {}, bp[256] = {};
    // Where clears copy to. The recorder's copies are global, so a second
    // renderer in the same run uses its own address (a texture one renderer
    // made, the other never did).
    uint32_t scratch = kScratch;
    // What GXInit leaves: the copy filter's default weights, 21/22/21 on the
    // line itself (64: unchanged), none on the lines above and below.
    Gx() { bp[0x53] = 0x595000, bp[0x54] = 0x15; }
    gx::Registers regs() const { return {cp, xf, bp}; }
    void BP(uint32_t reg, uint32_t v) {
        bp[reg] = v;
        gx::bp_written(reg, v, true);
    }
    void XF(uint32_t a, uint32_t v) {
        xf[a] = v;
        gx::state_changed();
    }
    void XFf(uint32_t a, float v) { XF(a, f2u(v)); }
    void CP(uint32_t reg, uint32_t v) {
        cp[reg] = v;
        gx::state_changed();
    }

    // What a 2D game sets up: a 640x528 viewport and scissor, an orthographic
    // projection with z in [-1, 0], one colour channel from the vertices, one
    // TEV stage passing the rasterised colour, depth test LEQUAL with updates.
    void setup() {
        BP(0x00, (1u << 4));                                    // genmode: 1 colour channel, 1 TEV stage, no culling
        BP(0x20, 342u | (342u << 12));                           // scissor top-left (+342)
        BP(0x21, (342u + 527u) | ((342u + 639u) << 12));         // scissor bottom-right
        BP(0x59, (342u >> 1) | ((342u >> 1) << 10));             // scissor offset
        XFf(0x101A, 320.0f), XFf(0x101B, -264.0f), XFf(0x101C, 16777215.0f);  // viewport: half sizes, z range
        XFf(0x101D, 342.0f + 320.0f), XFf(0x101E, 342.0f + 264.0f), XFf(0x101F, 16777215.0f);  // origin, far
        // Ortho over (0,0)-(640,528), near 0 and far 1 (GX's C_MTXOrtho).
        XFf(0x1020, 2.0f / 640.0f), XFf(0x1021, -1.0f), XFf(0x1022, 2.0f / -528.0f), XFf(0x1023, 1.0f);
        XFf(0x1024, -1.0f), XFf(0x1025, -1.0f), XF(0x1026, 1);
        for (uint32_t row = 0; row < 3; ++row) XFf(row * 4 + row, 1.0f);  // position matrix 0: identity
        for (uint32_t row = 0; row < 3; ++row) XFf((30 + row) * 4 + row, 1.0f);  // texture matrix 30: identity
        CP(0x30, 30u << 6);                                      // matrix indices: position 0, texture 0 -> 30
        XF(0x1009, 1), XF(0x100E, 1), XF(0x1010, 1);             // 1 colour channel, material from the vertex
        XF(0x103F, 0);                                           // no texgens
        BP(0x28, 0);                                             // stage 0: no texture, colour channel 0
        color_from(10, 5);                                       // rasterised colour and alpha
        for (uint32_t s = 0; s < 4; ++s) BP(0xF6 + 2 * s, 0 | (1u << 2)), BP(0xF7 + 2 * s, 2 | (3u << 2));  // identity swaps
        BP(0xF3, (7u << 16) | (7u << 19));                       // alpha test: always
        BP(0x40, 1u | (3u << 1) | (1u << 4));                    // Z: on, LEQUAL, updates
        BP(0x41, 1u << 3);                                       // colour updates, no blending
        BP(0x43, 0);                                             // RGB8_Z24, Z after texturing
        // Vertex format 0: position xyz f32, colour RGBA8, both direct.
        CP(0x50, (1u << 9) | (1u << 13));
        CP(0x60, 0);
        CP(0x70, 1u | (4u << 1) | (5u << 14));
        clear();
    }
    // TEV stage 0's colour and alpha outputs: input d (colour 10 rasc, 8 texc; alpha 5 rasa, 4 texa).
    void color_from(uint32_t c, uint32_t a) {
        BP(0xC0, c | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
        BP(0xC1, (a << 4) | (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19));
    }
    // Texture map 0 sampled by stage 0 from texgen 0 (texture coordinate 0).
    void texture(uint32_t address, uint32_t w, uint32_t h, uint32_t format) {
        BP(0x80, 0), BP(0x84, 0);                                // clamp, nearest, no mips
        BP(0x88, (w - 1) | ((h - 1) << 10) | (format << 20));
        BP(0x94, address >> 5);
        BP(0x30, w - 1), BP(0x31, h - 1);                        // texture coordinate scale
        XF(0x103F, 1);
        XF(0x1040, 5u << 7);                                     // texgen 0: from texture coordinate 0, ST
        BP(0x28, 1u << 6);                                       // stage 0: texture map 0, coordinate 0, colour 0
        CP(0x50, (1u << 9) | (1u << 13));
        CP(0x60, 1u);                                            // texture coordinate 0 direct
        CP(0x70, 1u | (4u << 1) | (5u << 14) | (1u << 21) | (4u << 22));  // + tc0: s,t f32
    }
    void no_texture() {
        XF(0x103F, 0);
        BP(0x28, 0);
        CP(0x60, 0);
        CP(0x70, 1u | (4u << 1) | (5u << 14));
    }
    // A clear of the whole EFB (black, far), by a copy as games make them.
    void clear() {
        BP(0x4F, 0), BP(0x50, 0), BP(0x51, 0xFFFFFF);
        BP(0x49, 0), BP(0x4A, 639u | (527u << 10));
        BP(0x4B, scratch >> 5);
        const uint32_t cmd = (1u << 11) | (3u << 3);             // clear, RGBA8 texture copy
        BP(0x52, cmd);
        gx::record_copy(regs(), cmd);
    }
};

struct V {
    float x, y, z;
    uint8_t r, g, b, a;
    float s = 0, t = 0;
};
void put_be32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 3; i >= 0; --i) out.push_back(uint8_t(v >> (8 * i)));
}
void draw(Gx& g, uint8_t opcode, std::initializer_list<V> vs, bool tex = false) {
    std::vector<uint8_t> data;
    for (const V& v : vs) {
        put_be32(data, f2u(v.x)), put_be32(data, f2u(v.y)), put_be32(data, f2u(v.z));
        data.insert(data.end(), {v.r, v.g, v.b, v.a});
        if (tex) put_be32(data, f2u(v.s)), put_be32(data, f2u(v.t));
    }
    gx::record_primitive(g.regs(), opcode, data.data(), uint32_t(vs.size()));
}
void quad(Gx& g, float x0, float y0, float x1, float y1, float z, uint8_t r, uint8_t gr, uint8_t b, bool tex = false) {
    draw(g, 0x80, {{x0, y0, z, r, gr, b, 255, 0, 0}, {x1, y0, z, r, gr, b, 255, 1, 0}, {x1, y1, z, r, gr, b, 255, 1, 1},
                   {x0, y1, z, r, gr, b, 255, 0, 1}},
         tex);
}

// What a test gives the GPU and waits for, as the renderer gives its frames (host::queue_submit): Windows refuses a
// submission while other programs fill the card, nothing of it has run then, and a test that didn't look found
// whatever the memory it read held before: "wrong" pixels that came and went with the PC's other work.
void run_commands(const host::Gpu& gpu, VkCommandBuffer cmd) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};  // (what it wrote, for the CPU)
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1, di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &di);
    host::check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer (the test's)");
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1, si.pCommandBufferInfos = &cbi;
    host::queue_submit(gpu, si, VK_NULL_HANDLE);
    host::check(vkQueueWaitIdle(gpu.queue), "vkQueueWaitIdle (the test's)");
}
// The buffer a picture is read into, full of a colour nothing draws, so that one never written shows.
constexpr uint8_t kUnread = 0xA5;
bool unread(const host::Buffer& b, size_t bytes) {
    const auto* const p = static_cast<const uint8_t*>(b.mapped);
    return std::all_of(p, p + bytes, [](uint8_t v) { return v == kUnread; });
}
// Said after the first failed check: the same picture read once more. The same pixels again: they are in the image, so
// the drawing (or the driver's image) was at fault. Others: the reading was, or the GPU hadn't finished. And how
// full the card was, other programs' share too.
void say_memory(const host::Gpu& gpu) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 mp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
    vkGetPhysicalDeviceMemoryProperties2(gpu.physical, &mp);
    for (uint32_t i = 0; i < mp.memoryProperties.memoryHeapCount; ++i)
        if (mp.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            std::printf("     graphics memory: %llu MB used here, %llu MB to be had with what other programs hold, %llu MB in all\n",
                        static_cast<unsigned long long>(budget.heapUsage[i] >> 20), static_cast<unsigned long long>(budget.heapBudget[i] >> 20),
                        static_cast<unsigned long long>(mp.memoryProperties.memoryHeaps[i].size >> 20));
}

// The Vulkan side: render each frame the recorder hands over, read the XFB back.
struct Target {
    host::Gpu& gpu;
    punchout::Renderer renderer;
    Target(host::Gpu& g, unsigned scale = 1) : gpu(g), renderer(g, scale, 1, env_msaa()) {}
    ~Target() { g_read_again = nullptr; }
    Target(const Target&) = delete;
    Target& operator=(const Target&) = delete;

    std::vector<uint8_t> finish(Gx& g, bool clear_after = true) {
        g.BP(0x49, 0), g.BP(0x4A, 639u | (527u << 10));
        g.BP(0x4B, kXfb >> 5), g.BP(0x4D, 640 / 16), g.BP(0x4E, 256);
        const uint32_t cmd = 1u << 14;
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);  // ends the frame
        auto px = shown();
        if (clear_after) g.clear();  // the next scenario starts black and far
        return px;
    }
    // A frame ended by its copy to the XFB, which also clears the EFB (black, and far where
    // `clearing`; else its depth is left, as Punch-Out's fights leave it). `hold`: the renderer
    // keeps it, for pictures between.
    std::vector<uint8_t> end_frame(Gx& g, bool hold, bool clearing = true) {
        g.BP(0x4F, 0), g.BP(0x50, 0), g.BP(0x51, 0xFFFFFF);
        g.BP(0x49, 0), g.BP(0x4A, 639u | (527u << 10));
        g.BP(0x4B, kXfb >> 5), g.BP(0x4D, 640 / 16), g.BP(0x4E, 256);
        const uint32_t z = g.bp[0x40];
        if (!clearing) g.BP(0x40, z & ~(1u << 4));  // (a clear writes depth where Z updates are on)
        const uint32_t cmd = (1u << 14) | (1u << 11);
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        if (!clearing) g.BP(0x40, z);
        return shown(hold);
    }
    // The frames recorded are drawn, and the frame buffer read back.
    std::vector<uint8_t> shown(bool hold = false) {
        g_read_again = nullptr;  // (the image may go as the next frame is drawn)
        while (auto f = gx::next_frame(0)) {
            if (hold) {
                renderer.render_held(std::move(f));
            } else {
                renderer.render(*f);
                gx::recycle_frame(std::move(f));
            }
        }
        return read(renderer.xfb(kXfb));
    }
    // The picture between the two frames held, at `phase`; empty if the renderer gives none.
    std::vector<uint8_t> between(float phase) {
        g_read_again = nullptr;
        const host::Image* x = renderer.render_between(phase);
        return x ? read(x) : std::vector<uint8_t>{};
    }
    std::vector<uint8_t> read(const host::Image* x) {
        auto px = read_image(gpu, x);
        g_read_again = [&g = gpu, x, was = px] {
            const auto now = read_image(g, x);
            size_t others = 0;
            for (size_t i = 0; i + 4 <= was.size() && now.size() == was.size(); i += 4) others += std::memcmp(&was[i], &now[i], 4) != 0;
            if (others) std::printf("     read again, %zu of the picture's pixels are others: the reading was at fault, or the GPU wasn't done\n", others);
            else std::puts("     read again, the picture last read is the same: it is in the image, so the drawing was at fault");
            say_memory(g);
            std::fflush(stdout);
        };
        return px;
    }
    static std::vector<uint8_t> read_image(host::Gpu& gpu, const host::Image* x) {
        host::check(vkDeviceWaitIdle(gpu.device), "vkDeviceWaitIdle (the test's)");
        if (!x) rt::fatal(nullptr, "render_test: no XFB image");
        const VkImage image = x->image;
        const uint32_t w = x->width, h = x->height;
        host::Buffer buf = host::Buffer::host_visible(gpu, VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        std::memset(buf.mapped, kUnread, size_t(w) * h * 4);
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = gpu.family;
        VkCommandPool pool;
        host::check(vkCreateCommandPool(gpu.device, &pci, nullptr, &pool), "vkCreateCommandPool (the test's)");
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cmdbuf;
        host::check(vkAllocateCommandBuffers(gpu.device, &cai, &cmdbuf), "vkAllocateCommandBuffers (the test's)");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        host::check(vkBeginCommandBuffer(cmdbuf, &bi), "vkBeginCommandBuffer (the test's)");
        VkBufferImageCopy r{};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {w, h, 1};
        vkCmdCopyImageToBuffer(cmdbuf, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf.buffer, 1, &r);
        run_commands(gpu, cmdbuf);
        if (unread(buf, size_t(w) * h * 4)) rt::fatal(nullptr, "render_test: the picture was never copied out of the GPU's memory");
        std::vector<uint8_t> px(static_cast<const uint8_t*>(buf.mapped), static_cast<const uint8_t*>(buf.mapped) + size_t(w) * h * 4);
        vkDestroyCommandPool(gpu.device, pool, nullptr);
        buf.destroy(gpu);
        return px;
    }
};

const uint8_t* at(const std::vector<uint8_t>& px, int x, int y) { return &px[size_t(y * 640 + x) * 4]; }
std::string rgb(const uint8_t* p) {
    char s[32];
    std::snprintf(s, sizeof s, "%u,%u,%u", p[0], p[1], p[2]);
    return s;
}
bool near(const uint8_t* p, int r, int g, int b, int tolerance = 2) {
    return std::abs(p[0] - r) <= tolerance && std::abs(p[1] - g) <= tolerance && std::abs(p[2] - b) <= tolerance;
}
// How many pixels in a window are lit.
int lit(const std::vector<uint8_t>& px, int x0, int y0, int x1, int y1) {
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) n += at(px, x, y)[0] > 128;
    return n;
}
// The light in a window, in whole pixels' worth of white (the red channel).
double light(const std::vector<uint8_t>& px, int x0, int y0, int x1, int y1) {
    double sum = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) sum += at(px, x, y)[0] / 255.0;
    return sum;
}

bool vulkan_13_device() {
    if (volkInitialize() != VK_SUCCESS || volkGetInstanceVersion() < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
    volkLoadInstance(inst);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst, &n, devs.data());
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}

// ---- the scenarios

// Multisampling (Renderer::set_msaa; Billy Hatcher's case): 4x mixes the pixels along a diagonal
// edge, which 1x never does, and along an alpha test's edge; a quad on pixel edges is the same
// either way. A change carries the EFB's picture over, both ways (from the samples, into the samples).
void multisampling(Target& t, Gx& g) {
    const unsigned before = t.renderer.msaa();
    t.renderer.set_msaa(4);
    const unsigned four = t.renderer.msaa();
    check(four == std::min(4u, t.renderer.max_msaa()) && four <= 4, "multisampling: 4x, or the device's most below it (" + std::to_string(four) + ")");
    const auto drawn = [&](unsigned n, int& mixed) {
        t.renderer.set_msaa(n);
        quad(g, 100, 100, 300, 300, -0.5f, 255, 255, 255);  // (on pixel edges)
        draw(g, 0x90, {{400, 100, -0.5f, 255, 255, 255, 255}, {600, 300, -0.5f, 255, 255, 255, 255}, {400, 300, -0.5f, 255, 255, 255, 255}});
        const auto px = t.finish(g);
        mixed = 0;
        for (int y = 90; y < 310; ++y)
            for (int x = 390; x < 610; ++x) mixed += at(px, x, y)[0] > 0 && at(px, x, y)[0] < 255;
        return px;
    };
    int mixed1 = 0, mixed4 = 0;
    const auto one = drawn(1, mixed1), more = drawn(4, mixed4);
    bool same = true;
    for (int y = 90; y < 310; ++y)
        for (int x = 90; x < 310; ++x) same = same && std::memcmp(at(one, x, y), at(more, x, y), 3) == 0;
    check(mixed1 == 0, "multisampling off: no pixel between the colours on a diagonal edge (" + std::to_string(mixed1) + ")");
    if (four > 1) {
        check(mixed4 >= 150 && mixed4 <= 260, "multisampling: a 200-pixel diagonal edge's pixels mixed (" + std::to_string(mixed4) + ")");
        // The middle of a mixed pixel: about half (at 4x a pixel the edge crosses through its centre has 2 of 4, or 1 or 3).
        check(at(more, 500, 200)[0] > 40 && at(more, 500, 200)[0] < 215, "multisampling: a pixel on the edge is between the colours (" + rgb(at(more, 500, 200)) + ")");
    }
    check(same, "multisampling: a quad on pixel edges is the same as without");
    // A cut-out's edge (the alpha test, gx.frag's COVERAGE): a band whose alpha rises 10.75 a line down
    // and 40 across its 500 columns (from 0 at its top left), drawn where it passes "greater than 128":
    // a shallow slope. Without multisampling the edge is hard; with it, the pixels it crosses between
    // their samples are mixed (the test made for each sample), and nothing else is.
    const auto cut = [&](unsigned n, int& mixed) {
        t.renderer.set_msaa(n);
        g.BP(0xF3, 128u | (4u << 16) | (7u << 19));
        draw(g, 0x80, {{100, 200, -0.5f, 255, 255, 255, 0}, {600, 200, -0.5f, 255, 255, 255, 40}, {600, 220, -0.5f, 255, 255, 255, 255},
                       {100, 220, -0.5f, 255, 255, 255, 215}});
        g.BP(0xF3, (7u << 16) | (7u << 19));
        const auto px = t.finish(g);
        mixed = 0;
        for (int y = 190; y < 230; ++y)
            for (int x = 90; x < 610; ++x) mixed += at(px, x, y)[0] > 0 && at(px, x, y)[0] < 255;
        return px;
    };
    int cut1 = 0, cut4 = 0;
    const auto hard = cut(1, cut1), soft = cut(4, cut4);
    check(cut1 == 0 && near(at(hard, 300, 203), 0, 0, 0) && near(at(hard, 300, 217), 255, 255, 255),
          "multisampling off: the alpha test's edge is hard (" + std::to_string(cut1) + " pixels mixed)");
    if (four > 1)
        check(cut4 >= 200 && cut4 <= 1000 && near(at(soft, 300, 203), 0, 0, 0) && near(at(soft, 300, 217), 255, 255, 255),
              "multisampling: the alpha test's edge is smoothed, one pixel deep (" + std::to_string(cut4) + " pixels mixed)");
    // Centroid inputs (renderer.cpp's with_centroid): two triangles sharing a diagonal edge, both white,
    // the first from a texture whose texture coordinate reaches the black half's border at the edge, steeply,
    // and would cross it a little way past. A pixel whose centre is past the edge but some of whose
    // samples are inside is shaded from inside: no grey along the edge, at 1x or at 4x.
    const auto seam = [&](unsigned n) {
        t.renderer.set_msaa(n);
        constexpr uint32_t kSeamTex = 0x009B0000u;
        uint8_t* tile = rt::guest_ptr(0x80000000u | kSeamTex);  // I8, one 8x4 tile: white left of u 0.5, black right
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 8; ++x) tile[y * 8 + x] = x < 4 ? 255 : 0;
        g.texture(kSeamTex, 8, 4, 1);
        g.color_from(8, 4);  // texture colour
        draw(g, 0x90, {{100, 100, -0.5f, 255, 255, 255, 255, -60.0f, 0.5f}, {300, 100, -0.5f, 255, 255, 255, 255, 0.49f, 0.5f},
                       {100, 300, -0.5f, 255, 255, 255, 255, 0.49f, 0.5f}}, true);
        draw(g, 0x90, {{300, 100, -0.5f, 255, 255, 255, 255, 0.25f, 0.5f}, {300, 300, -0.5f, 255, 255, 255, 255, 0.25f, 0.5f},
                       {100, 300, -0.5f, 255, 255, 255, 255, 0.25f, 0.5f}}, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        int grey = 0;
        for (int y = 102; y < 298; ++y)
            for (int x = 102; x < 298; ++x) grey += at(px, x, y)[0] < 250;
        return grey;
    };
    const int seam1 = seam(1), seam4 = four > 1 ? seam(4) : 0;
    check(seam1 == 0 && seam4 == 0, "multisampling: no colour from past a triangle's edge along a shared edge (" + std::to_string(seam1) + " at 1x, " +
                                         std::to_string(seam4) + " at 4x)");
    // Carried over: a frame left in the EFB (not cleared), the samples changed, half of it drawn over.
    const auto carried = [&](unsigned to, const char* how) {
        quad(g, 0, 0, 640, 528, -0.5f, 200, 40, 90);
        t.finish(g, false);
        t.renderer.set_msaa(to);
        quad(g, 0, 0, 320, 528, -0.5f, 10, 220, 30);
        const auto px = t.finish(g);
        check(near(at(px, 160, 264), 10, 220, 30) && near(at(px, 480, 264), 200, 40, 90) && near(at(px, 639, 527), 200, 40, 90),
              std::string("multisampling: the EFB's picture is carried over ") + how + " (" + rgb(at(px, 480, 264)) + ")");
    };
    t.renderer.set_msaa(1);
    carried(4, "into the samples");
    carried(1, "from the samples");
    t.renderer.set_msaa(before);
}

void sanity(Target& t, Gx& g) {
    quad(g, 0, 0, 640, 528, -0.5f, 200, 40, 90);
    const auto px = t.finish(g);
    check(near(at(px, 320, 264), 200, 40, 90), "a quad's colour reaches the frame buffer (" + rgb(at(px, 320, 264)) + ")");
}

// Range fog (GXSetFogRangeAdj, GXInitFogAdjTable): the eye's depth is multiplied by the table's
// factor for the pixel's distance from the centre column; entry i (4.8 fixed point, 256 = 1, the
// SDK's 256 * sqrt(1 + (x / z)^2)) is the factor 32 * (i + 1) pixels out. A black quad under white
// linear fog, orthographic (ze = A * z), drawn without and then with the adjustment.
void range_fog(Target& t, Gx& g) {
    const auto fog_bits = [](float v) { return f2u(v) >> 12; };
    const float c = 0.25f;
    g.BP(0xEE, fog_bits(1.0f));                         // A = 1
    g.BP(0xF1, fog_bits(c) | (1u << 20) | (2u << 21));  // C, orthographic, linear
    g.BP(0xF2, 0xFFFFFF);                               // white
    uint32_t entry[10];
    for (uint32_t i = 0; i < 10; ++i) entry[i] = 256 + 13 * (i + 1);  // 1.05 at 32 pixels ... 1.51 at 320
    for (uint32_t k = 0; k < 5; ++k) g.BP(0xE9 + k, entry[2 * k] | (entry[2 * k + 1] << 12));
    g.BP(0xE8, 320u + 342u);  // centre 320, off
    quad(g, 0, 0, 640, 528, -0.5f, 0, 0, 0);
    const auto off = t.finish(g);
    g.BP(0xE8, (320u + 342u) | (1u << 10));  // on
    quad(g, 0, 0, 640, 528, -0.5f, 0, 0, 0);
    const auto on = t.finish(g);
    g.BP(0xE8, 0), g.BP(0xF1, 0);
    const int base = at(off, 320, 264)[0];
    check(base > 20 && base < 200 && near(at(off, 0, 264), base, base, base, 1),
          "fog without range adjustment is the same across the screen (" + rgb(at(off, 320, 264)) + " and " + rgb(at(off, 0, 264)) + ")");
    const float ze = float(base) / 256.0f + c;
    const auto want = [&](float factor) { return int(std::lround(std::clamp(ze * factor - c, 0.0f, 1.0f) * 256.0f)); };
    const float edge = (float(entry[8]) + (float(entry[9]) - float(entry[8])) * (319.5f / 32.0f - 9.0f)) / 256.0f;
    struct Where {
        int x, want;
        const char* name;
    } wheres[] = {
        {320, want(1.0f), "at the centre column: unchanged"},
        {480, want(float(entry[4]) / 256.0f), "160 pixels right: entry 4's factor"},
        {159, want(float(entry[4]) / 256.0f), "160 pixels left: the same"},
        {0, want(edge), "at the left edge: the last entries' factor"},
    };
    for (const Where& w : wheres) {
        const uint8_t* p = at(on, w.x, 264);
        check(std::abs(p[0] - w.want) <= 3, std::string("range fog ") + w.name + " (" + rgb(p) + ", want " + std::to_string(w.want) + ")");
    }
}

// Indirect textures (GXSetIndTexOrder, GXSetIndTexMtx, GXSetTevIndirect), field by field as the
// hardware lays them out: IND_CMD (BP 0x10+stage) bt 0-1, format 2-3, bias 4-6, bump alpha 7-8,
// matrix 9-12 (index 1-3 in the low two bits, 0 static, 1 S, 2 T in the high two), wrap S 13-15,
// wrap T 16-18, LOD from the unmodified coordinate 19, add previous 20; IND_MTX A/B/C (BP 0x06-0x0E)
// two S0.10 entries each (row 0 low, row 1 at bit 11) and two of the scale's 6 bits at 22;
// RAS1_IREF (BP 0x27) map and coordinate per indirect stage. Map 0 is an I8 ramp 32 texels wide,
// texel x = 8x, one texel 20 pixels across the screen; map 1 a 4x4 IA8 of one value (S from its
// alpha, T and U from its intensity). Each case reads the ramp's value at a pixel, so the offset
// the indirect stage added (in texels) shows as value / 8.
void indirect(Target& t, Gx& g, const char* how) {
    constexpr uint32_t kRamp = 0x00A00000u, kInd = 0x00A10000u;
    uint8_t* ramp = rt::guest_ptr(0x80000000u | kRamp);
    for (int x = 0; x < 32; ++x)
        for (int y = 0; y < 4; ++y) ramp[(x / 8) * 32 + y * 8 + x % 8] = uint8_t(x * 8);  // 4 I8 tiles of 8x4
    const auto ind_texture = [&](uint8_t a, uint8_t i) {
        uint8_t* p = rt::guest_ptr(0x80000000u | kInd);
        for (int k = 0; k < 16; ++k) p[2 * k] = a, p[2 * k + 1] = i;  // IA8: alpha, then intensity
        g.BP(0x81, 0), g.BP(0x85, 0);
        g.BP(0x89, 3u | (3u << 10) | (3u << 20));  // map 1: 4x4 IA8
        g.BP(0x95, kInd >> 5);
    };
    // IND_MTX 0: rows (r0) and (r1) of (S, T, U), the 6-bit scale (2^(scale - 17)).
    const auto matrix = [&](const int (&r0)[3], const int (&r1)[3], uint32_t scale) {
        for (uint32_t c = 0; c < 3; ++c)
            g.BP(0x06 + c, (uint32_t(r0[c]) & 0x7FF) | ((uint32_t(r1[c]) & 0x7FF) << 11) | (((scale >> (2 * c)) & 3) << 22));
    };
    struct Ind {
        uint32_t fmt = 0, bias = 0, bs = 0, mid = 0, sw = 0, tw = 0, addprev = 0;
        uint32_t word() const { return (fmt << 2) | (bias << 4) | (bs << 7) | (mid << 9) | (sw << 13) | (tw << 16) | (addprev << 20); }
    };
    g.texture(kRamp, 32, 4, 1);  // map 0, coordinate 0, stage 0
    g.color_from(8, 4);
    g.BP(0x00, 1u | (1u << 4) | (1u << 16));  // 1 texgen, 1 colour channel, 1 TEV stage, 1 indirect stage
    g.BP(0x25, 0);                            // indirect stage 0's coordinate unscaled
    g.BP(0x27, 1u | (0u << 3));               // indirect stage 0: map 1, coordinate 0
    const auto read = [&](int x) {
        quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 255, true);
        return int(at(t.finish(g), x, 264)[0]);
    };
    struct Case {
        const char* name;
        uint8_t a, i;  // the indirect texel
        int r0[3], r1[3];
        uint32_t scale;
        Ind ind;
        int x, want;  // pixels 100 and 110 are texel 5 (40), 410 texel 20 (160)
    };
    const Case cases[] = {
        {"no indirect: the ramp itself", 128, 128, {0, 0, 0}, {0, 0, 0}, 17, {}, 110, 40},
        // S = 144 - 128 = 16; 0.5 * 16 = 8 texels.
        {"ITF_8, bias S, matrix 0 row 0 (0.5, 0, 0): 8 texels", 144, 128, {512, 0, 0}, {0, 0, 0}, 17, {0, 1, 0, 1}, 110, 104},
        {"row 1 is the offset along T: the ramp (along S) unchanged", 144, 128, {0, 0, 0}, {512, 0, 0}, 17, {0, 3, 0, 1}, 110, 40},
        {"ITF_8 without bias: S = 144, 72 texels (clamped at the edge)", 144, 128, {512, 0, 0}, {0, 0, 0}, 17, {0, 0, 0, 1}, 110, 248},
        {"matrix column 1 multiplies T: (0, 0.5, 0), T = 144 - 128", 128, 144, {0, 512, 0}, {0, 0, 0}, 17, {0, 3, 0, 1}, 110, 104},
        {"a negative entry: (-0.5, 0, 0) moves 8 texels left", 144, 128, {-512, 0, 0}, {0, 0, 0}, 17, {0, 1, 0, 1}, 410, 96},
        {"scale 16 halves: 4 texels", 144, 128, {512, 0, 0}, {0, 0, 0}, 16, {0, 1, 0, 1}, 110, 72},
        {"scale 18 (A 2, B 0, C 1) doubles: 16 texels", 144, 128, {512, 0, 0}, {0, 0, 0}, 18, {0, 1, 0, 1}, 110, 168},
        // 1/1024 * 8 >> 3 = 1/128 texel, times 2^15 = 256 texels: past the edge. Read as 5 bits, scale 0: nothing.
        {"scale 32 (C's second bit, the 6th): 2^15", 136, 128, {1, 0, 0}, {0, 0, 0}, 32, {0, 1, 0, 1}, 110, 248},
        {"scale 49 and up: shifted out of the 24-bit coordinate, nothing added", 144, 128, {512, 0, 0}, {0, 0, 0}, 49, {0, 1, 0, 1}, 110, 40},
        // ITF_5: the offset from the high 5 bits (libogc), bias +1: (0x3F >> 3) + 1 = 8, times 0.5 = 4 texels.
        {"ITF_5, bias +1, the bits below ignored", 0x3F, 128, {512, 0, 0}, {0, 0, 0}, 17, {1, 1, 0, 1}, 110, 72},
        {"ITF_3: the high 3 bits, (0xC1 >> 5) + 1 = 7, 3.5 texels", 0xC1, 128, {512, 0, 0}, {0, 0, 0}, 17, {3, 1, 0, 1}, 100, 64},
        // S matrix (mid 5): the coordinate times S / 256 (S 128: half, so 1.5 times in all); T matrix (mid 9) by T.
        {"the S matrix: the coordinate times S / 256", 128, 64, {0, 0, 0}, {0, 0, 0}, 17, {0, 0, 0, 5}, 110, 64},
        {"the T matrix: the coordinate times T / 256", 128, 64, {0, 0, 0}, {0, 0, 0}, 17, {0, 0, 0, 9}, 110, 48},
        // Wrap S: 16 texels (5) takes texel 20 to 4; 0 (6) to 0.
        {"wrap S at 16 texels", 128, 128, {0, 0, 0}, {0, 0, 0}, 17, {0, 0, 0, 0, 5}, 410, 32},
        {"wrap S at 0", 128, 128, {0, 0, 0}, {0, 0, 0}, 17, {0, 0, 0, 0, 6}, 410, 0},
        {"wrap T only: S unchanged", 128, 128, {0, 0, 0}, {0, 0, 0}, 17, {0, 0, 0, 0, 0, 6}, 410, 160},
        {"wrap S at 16 then the matrix's 8 texels", 144, 128, {512, 0, 0}, {0, 0, 0}, 17, {0, 1, 0, 1, 5}, 410, 96},
    };
    for (const Case& c : cases) {
        ind_texture(c.a, c.i);
        matrix(c.r0, c.r1, c.scale);
        g.BP(0x10, c.ind.word());
        const int got = read(c.x);
        check(std::abs(got - c.want) <= 2, std::string("indirect (") + how + "): " + c.name + " (" + std::to_string(got) + ", want " +
                                               std::to_string(c.want) + ")");
    }
    // Add previous: stage 1 (same map and coordinate) adds stage 0's coordinate, with its 8 texels,
    // to its own: 5.5 + 8 + 5.5 = 19 texels at pixel 110.
    ind_texture(144, 128);
    matrix({512, 0, 0}, {0, 0, 0}, 17);
    g.BP(0x00, 1u | (1u << 4) | (1u << 10) | (1u << 16));  // two TEV stages
    g.BP(0x10, Ind{0, 1, 0, 1}.word());
    g.BP(0x11, 1u << 20);
    g.BP(0x28, (1u << 6) | ((1u << 6) << 12));  // both stages: map 0, coordinate 0
    g.BP(0xC2, 8u | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
    g.BP(0xC3, (4u << 4) | (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19));
    const int added = read(110);
    g.BP(0x11, 0);
    const int replaced = read(110);  // (stage 1 without IND_CMD: its own coordinate)
    check(std::abs(added - 152) <= 2 && std::abs(replaced - 40) <= 2, std::string("indirect (") + how +
                                                                          "): add previous takes stage 0's coordinate and offset (" +
                                                                          std::to_string(added) + ", want 152; without " +
                                                                          std::to_string(replaced) + ", want 40)");
    // Bump alpha: the raster colour 5 (GX_ALPHA_BUMP) is the selected channel's bits that aren't the
    // offset's, at the top of a byte: ITF_8 has the top 5 (0xAB: 0xA8), ITF_5 the low 3 (0xAB: 0x60).
    g.BP(0x00, 1u | (1u << 4) | (1u << 16));
    g.BP(0x28, (1u << 6) | (5u << 7));  // stage 0: map 0, coordinate 0, the bump alpha
    g.color_from(10, 5);
    int bump[2];
    for (uint32_t fmt = 0; fmt < 2; ++fmt) {
        ind_texture(0xAB, 128);
        g.BP(0x10, Ind{fmt, 0, 1}.word());
        bump[fmt] = read(110);
    }
    check(std::abs(bump[0] - 0xA8) <= 2 && std::abs(bump[1] - 0x60) <= 2, std::string("indirect (") + how +
                                                                             "): the bump alpha from S, by the format (" +
                                                                             std::to_string(bump[0]) + " and " + std::to_string(bump[1]) +
                                                                             ", want 168 and 96)");
    // LOD from the unmodified coordinate (bit 19): a 16x16 texture of mips (white, then black)
    // drawn one texel a pixel, the S matrix with S = 255 nearly doubling the coordinate. The
    // warped coordinate's slope picks level 1 (black); with bit 19 the surface's own, level 0.
    constexpr uint32_t kMip = 0x00A20000u;
    uint8_t* levels = rt::guest_ptr(0x80000000u | kMip);
    std::memset(levels, 0xFF, 256), std::memset(levels + 256, 0x00, 64), std::memset(levels + 320, 0x80, 32);
    g.color_from(8, 4);
    g.texture(kMip, 16, 16, 1);
    g.BP(0x00, 1u | (1u << 4) | (1u << 16));
    g.BP(0x27, 1u);
    g.BP(0x80, 1u | (1u << 2) | (1u << 5));  // repeat; the nearest level, nearest texel
    g.BP(0x84, 32u << 8);                    // levels 0 to 2
    ind_texture(255, 128);
    matrix({0, 0, 0}, {0, 0, 0}, 17);
    int lod[2];
    for (uint32_t unmodified = 0; unmodified < 2; ++unmodified) {
        g.BP(0x10, Ind{0, 0, 0, 5}.word() | (unmodified << 19));
        quad(g, 0, 0, 16, 16, -0.5f, 255, 255, 255, true);
        lod[unmodified] = at(t.finish(g), 4, 8)[0];
    }
    check(lod[0] < 20 && lod[1] > 235, std::string("indirect (") + how + "): the LOD from the warped coordinate (" + std::to_string(lod[0]) +
                                           ", want black), with bit 19 from the unmodified one (" + std::to_string(lod[1]) + ", want white)");
    g.BP(0x80, 0), g.BP(0x84, 0);
    g.BP(0x10, 0), g.BP(0x27, 0), g.BP(0x00, 1u << 4);
    matrix({0, 0, 0}, {0, 0, 0}, 0);
    g.no_texture();
    g.color_from(10, 5);
}

// The copy filter: deflicker weights 16/32/16 (above, the line, below)
// blend the line where white meets black, as the hardware's integer maths:
// the last white line (16*255 + 32*255) / 64 = 191, the first black one
// 16*255 / 64 = 63; lines further away are unchanged.
void copy_filter(Target& t, Gx& g) {
    quad(g, 0, 0, 640, 264, -0.5f, 255, 255, 255);
    g.BP(0x53, 8u | (8u << 6) | (10u << 12) | (12u << 18));
    g.BP(0x54, 10u | (8u << 6) | (8u << 12));
    const auto px = t.finish(g);
    g.BP(0x53, 0x595000), g.BP(0x54, 0x15);  // GXInit's again
    const int a = at(px, 320, 262)[1], b = at(px, 320, 263)[1], c = at(px, 320, 264)[1], d = at(px, 320, 265)[1];
    check(a == 255 && std::abs(b - 191) <= 1 && std::abs(c - 63) <= 1 && d == 0,
          "the copy filter blends the lines around an edge: " + std::to_string(a) + " " + std::to_string(b) + " " +
              std::to_string(c) + " " + std::to_string(d) + " (255 191 63 0)");
}

// --fsr3-test: FSR 3 turned off gives its GPU memory back once it has stayed off for 300 frames (it
// kept it for the rest of the run), and turned on again draws as before. (A process of its own: the
// texture cache is the process's, and a renderer made after another meets its textures.)
void fsr3_release(host::Gpu& gpu) {
    Target t(gpu, 2);  // (native FSR 3 needs twice the console's resolution)
    Gx g;
    g.setup();
    auto frame = [&](uint8_t r) {
        quad(g, 0, 0, 640, 528, -0.5f, r, 40, 90);
        return t.finish(g);
    };
    t.renderer.set_fsr3(punchout::Fsr3::native, false, 0.8f);
    auto px = frame(200);
    if (!t.renderer.fsr3_holding()) {
        std::puts("render_test: FSR 3 isn't on this device: its release isn't checked");
        return;
    }
    check(near(at(px, 320, 264), 200, 40, 90), "FSR 3 on: the quad drawn (" + rgb(at(px, 320, 264)) + ")");
    t.renderer.set_fsr3(punchout::Fsr3::off, false, 0.8f);
    for (int i = 0; i < 299; ++i) frame(100);
    check(t.renderer.fsr3_holding(), "FSR 3 just turned off keeps its memory (turned on again soon, nothing to make again)");
    px = frame(120);
    check(!t.renderer.fsr3_holding(), "FSR 3 off for 300 frames: its GPU memory given back");
    check(near(at(px, 320, 264), 120, 40, 90), "the frame it was given back in drawn (" + rgb(at(px, 320, 264)) + ")");
    t.renderer.set_fsr3(punchout::Fsr3::native, false, 0.8f);
    px = frame(60);
    check(t.renderer.fsr3_holding() && near(at(px, 320, 264), 60, 40, 90),
          "FSR 3 on again: made again, the quad drawn (" + rgb(at(px, 320, 264)) + ")");
    t.renderer.set_fsr3(punchout::Fsr3::off, false, 0.8f);
    frame(0);
}

// --short-of-memory: images the graphics card refuses memory for (host::set_refused_images) end nothing:
// a lower internal resolution, multisampling off, a smaller picture, each said once.
// (`copies`: the frame buffer's picture alone, in a process of its own: the recorder's textures belong to one renderer.)
void short_of_memory(host::Gpu& gpu, bool copies) {
    const auto drawn = [](Target& t, Gx& g, uint8_t r) {
        quad(g, 0, 0, 640, 528, -0.5f, r, 40, 90);
        const auto px = t.finish(g);
        const auto* image = t.renderer.xfb(kXfb);
        const uint8_t* middle = &px[(size_t(image->height / 2) * image->width + image->width / 2) * 4];
        return std::pair(near(middle, r, 40, 90), image->width);
    };
    if (!copies) {
        host::set_refused_images(1, 2);  // (the colour image at 3x, then the one at 2x)
        Target t(gpu, 3);
        host::set_refused_images(0, 0);
        Gx g;
        g.setup();
        const auto [ok, width] = drawn(t, g, 200);
        check(t.renderer.scale() == 1 && ok && width == 640, "no memory for 3x or 2x: 1x, and drawn");
        check(t.renderer.take_notice().find("1x this time, not 3x") != std::string::npos && t.renderer.take_notice().empty(), "and said, once");
        host::set_refused_images(1, 1);
        t.renderer.set_msaa(4);
        const bool still = drawn(t, g, 90).first;
        host::set_refused_images(0, 0);
        check(still && t.renderer.msaa() < 4, "no memory for 4x multisampling: fewer samples (2x where the device has it) or off, and drawn");
    } else {
        Target t(gpu, 2);
        Gx g;
        g.setup();
        host::set_refused_images(2, 3);  // (after setup's clearing copy: the frame buffer's picture, and again once the spares are gone)
        const auto [ok, width] = drawn(t, g, 150);
        host::set_refused_images(0, 0);
        check(ok && width == 640, "no memory for the frame buffer's picture at 2x: half as large, and drawn (" + std::to_string(width) + ")");
        check(drawn(t, g, 60).first, "the next frame drawn");
        check(!t.renderer.take_notice().empty(), "and said");
    }
}

// At 2x the copy to the screen keeps a sharp edge across the console's rows: the deflicker
// filter's blur is for the console's own lines (from Wii Play's render test).
void scaled_copy_filter(host::Gpu& gpu) {
    Target t(gpu, 2);
    Gx g;
    g.setup();
    quad(g, 0, 0, 640, 264, -0.5f, 255, 255, 255);
    g.BP(0x53, 8u | (8u << 6) | (10u << 12) | (12u << 18));
    g.BP(0x54, 10u | (8u << 6) | (8u << 12));
    const auto px = t.finish(g, false);
    const auto* image = t.renderer.xfb(kXfb);
    check(image && image->width == 1280 && image->height == 1056, "2x copies retain their full resolution");
    const auto green = [&](unsigned y) { return px[(size_t(y) * 1280 + 640) * 4 + 1]; };
    check(green(527) == 255 && green(528) == 0, "2x presentation keeps a sharp edge across native Wii rows");
}

// dst (255,0,255) op src (255,255,0), per channel on 0/255.
uint8_t logic(unsigned op, uint8_t s, uint8_t d) {
    const unsigned S = s ? 1 : 0, D = d ? 1 : 0;
    const unsigned nS = 1 - S, nD = 1 - D;
    const unsigned table[16] = {0, S & D, S & nD, S, nS & D, D, S ^ D, S | D, 1 - (S | D), 1 - (S ^ D), nD, S | nD, nS, nS | D, 1 - (S & D), 1};
    return table[op] ? 255 : 0;
}
void logic_ops(Target& t, Gx& g, bool exact_only, const char* how) {
    static const char* names[16] = {"clear", "and", "and-reverse", "copy", "and-inverted", "no-op", "xor", "or", "nor",
                                    "equivalent", "invert", "or-reverse", "copy-inverted", "or-inverted", "nand", "set"};
    for (unsigned op = 0; op < 16; ++op) {
        // By blending, all are exact on black and white but or-reverse and nand (renderer.cpp's kLogicBlend).
        if (exact_only && (op == 11 || op == 14)) continue;
        quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 255);
        quad(g, 0, 0, 100, 100, -0.5f, 0, 0, 0);
        g.BP(0x41, (1u << 1) | (1u << 3) | (op << 12));  // logic op on, colour updates
        quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 0);
        g.BP(0x41, 1u << 3);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        const int r = logic(op, 255, 255), gg = logic(op, 255, 0), b = logic(op, 0, 255);
        check(near(p, r, gg, b), std::string("logic op ") + names[op] + " (" + how + "): " + rgb(p));
        const uint8_t* const black = at(px, 50, 50);  // the same source over black
        check(near(black, gg, gg, logic(op, 0, 0)), std::string("logic op ") + names[op] + " (" + how + ") over black: " + rgb(black));
    }
}

void lines_and_points(Target& t, Gx& g, bool wide, bool large, const char* how) {
    g.BP(0x22, 36u | (60u << 8));                        // lines 6 pixels wide, points 10 pixels
    draw(g, 0xA8, {{100.0f, 200.0f, -0.5f, 255, 255, 255, 255}, {540.0f, 200.0f, -0.5f, 255, 255, 255, 255}});
    draw(g, 0xB8, {{320.0f, 400.0f, -0.5f, 255, 255, 255, 255}});
    g.BP(0x22, 6u | (6u << 8));
    const auto px = t.finish(g);
    const int line = lit(px, 320, 180, 321, 220);   // the line's thickness, down one column
    const int point = lit(px, 300, 380, 340, 420);  // the point's area
    // Each by itself: Metal has large points without wide lines.
    if (wide) check(std::abs(line - 6) <= 1, "a line 6 pixels wide is " + std::to_string(line) + " (" + how + ")");
    if (large) check(std::abs(point - 100) <= 21, "a point 10 pixels across covers " + std::to_string(point) + " pixels (" + how + ")");
    // Multisampled, a pixel-wide line or point on the pixels' boundary is shared out between the
    // pixels each side (half to each, or a quarter to four): a pixel's worth of light all the same.
    const auto one = [&](int pixels, double light) { return t.renderer.msaa() > 1 ? std::abs(light - 1.0) <= 0.2 : pixels == 1; };
    if (!wide)
        check(one(line, light(px, 320, 180, 321, 220)), std::string("without wide lines: a pixel's line (") + how + "), got " + std::to_string(line));
    if (!large)
        check(one(point, light(px, 300, 380, 340, 420)), std::string("without large points: a pixel's point (") + how + "), got " + std::to_string(point));
}

// The EFB's passes (renderer.cpp's begin_planned): one covers only what is drawn, starts from the
// clear before it, and leaves unwritten what the next clear wipes. What is outside, or not
// cleared, must be there afterwards all the same, from one frame to the next.
void planned_passes(Target& t, Gx& g) {
    const char* const how = std::getenv("PUNCHOUT_EFB_PASSES");
    const bool whole = how && std::strcmp(how, "whole") == 0;  // (nothing is planned: the pictures alone are checked)
    if (whole) std::printf("skip the passes' counts and bytes: PUNCHOUT_EFB_PASSES=whole\n");
    const auto copy = [&](uint32_t dest, uint32_t y, uint32_t height, uint32_t cmd) {
        g.BP(0x49, y << 10), g.BP(0x4A, 639u | ((height - 1) << 10));
        g.BP(0x4B, dest >> 5), g.BP(0x4D, 640 / 16), g.BP(0x4E, 256);
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
    };
    const auto scissor = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        g.BP(0x20, (342u + y0) | ((342u + x0) << 12)), g.BP(0x21, (342u + y1 - 1) | ((342u + x1 - 1) << 12));
    };
    const auto is = [](const uint8_t* p, int r, int gr, int b) { return std::abs(p[0] - r) <= 1 && std::abs(p[1] - gr) <= 1 && std::abs(p[2] - b) <= 1; };
    constexpr uint32_t kToXfb = 1u << 14, kClears = 1u << 11, kTexture = 3u << 3;
    g.BP(0x4F, 0), g.BP(0x50, 0), g.BP(0x51, 0xFFFFFF);
    // A frame of white at half depth, whose copy clears the first 448 lines (black, far); then one that
    // draws a small square in them, further away than the white.
    quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 255);
    copy(kXfb, 0, 448, kToXfb | kClears);
    t.shown();
    scissor(100, 100, 200, 200);
    quad(g, 0, 0, 640, 528, -0.8f, 200, 0, 0);
    scissor(0, 0, 640, 528);
    copy(kXfb, 0, 528, kToXfb);
    auto px = t.shown();
    check(is(at(px, 150, 150), 200, 0, 0) && is(at(px, 50, 50), 0, 0, 0) && is(at(px, 400, 440), 0, 0, 0) && is(at(px, 400, 480), 255, 255, 255),
          "a clear of part of the EFB, carried into the next frame: drawn " + rgb(at(px, 150, 150)) + ", cleared " + rgb(at(px, 50, 50)) +
              ", below it as it was " + rgb(at(px, 400, 480)));
    // Two copies with nothing drawn between: the second reads what the first cleared, and the one after
    // finds only the colour cleared (BP 0x40's update bit: the depth), so a quad behind stays hidden.
    g.clear();
    quad(g, 0, 0, 640, 528, -0.5f, 0, 0, 255);
    const uint32_t zmode = g.bp[0x40], blend = g.bp[0x41];
    g.BP(0x40, zmode & ~(1u << 4));
    copy(g.scratch, 0, 528, kTexture | kClears);
    copy(g.scratch, 0, 528, kTexture);
    g.BP(0x40, zmode);
    quad(g, 0, 0, 320, 528, -0.8f, 0, 255, 0);  // (behind the blue's depth)
    quad(g, 320, 0, 640, 528, -0.2f, 0, 255, 0);
    copy(kXfb, 0, 528, kToXfb);
    px = t.shown();
    check(is(at(px, 160, 264), 0, 0, 0) && is(at(px, 480, 264), 0, 255, 0),
          "a clear of the colour alone keeps the depth for the next pass: behind " + rgb(at(px, 160, 264)) + ", in front " + rgb(at(px, 480, 264)));
    // Clears of different parts one after another, of the depth alone and of the colour alone, with
    // nothing drawn between: each holds where the later ones don't reach. (White at half depth; the
    // depth of the upper half cleared to far, the colour of the lower half to red, then the depth of
    // the first 100 lines to near: a green quad at 0.8 shows in lines 100 to 263 only.)
    g.clear();
    quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 255);
    g.BP(0x41, blend & ~(3u << 3));
    copy(g.scratch, 0, 264, kTexture | kClears);
    g.BP(0x41, blend), g.BP(0x40, zmode & ~(1u << 4));
    g.BP(0x4F, 255);
    copy(g.scratch, 264, 264, kTexture | kClears);
    g.BP(0x40, zmode), g.BP(0x41, blend & ~(3u << 3)), g.BP(0x51, 0);
    copy(g.scratch, 0, 100, kTexture | kClears);
    g.BP(0x41, blend), g.BP(0x4F, 0), g.BP(0x51, 0xFFFFFF);
    quad(g, 0, 0, 640, 528, -0.8f, 0, 255, 0);
    copy(kXfb, 0, 528, kToXfb);
    px = t.shown();
    check(is(at(px, 320, 50), 255, 255, 255) && is(at(px, 320, 180), 0, 255, 0) && is(at(px, 320, 400), 255, 0, 0),
          "clears of different parts, nothing drawn between: " + rgb(at(px, 320, 50)) + " | " + rgb(at(px, 320, 180)) + " | " + rgb(at(px, 320, 400)));
    // What it is for: a frame that draws over a cleared EFB reads none of it back, and writes only
    // the colour, the depth being cleared by the frame's copy. (With multisampling only the resolved
    // colour: the samples are never read again.)
    g.clear();
    quad(g, 0, 0, 640, 528, -0.5f, 0, 0, 255);
    copy(kXfb, 0, 528, kToXfb | kClears);
    t.shown();
    const punchout::EfbTraffic before = t.renderer.efb_traffic();
    quad(g, 0, 0, 640, 528, -0.5f, 0, 0, 255);
    copy(kXfb, 0, 528, kToXfb | kClears);
    px = t.shown();
    const punchout::EfbTraffic after = t.renderer.efb_traffic();
    const uint64_t passes = after.passes - before.passes, read = after.read - before.read, written = after.written - before.written;
    const uint64_t one = uint64_t{640} * 528 * 4 * t.renderer.scale() * t.renderer.scale();
    check(is(at(px, 320, 264), 0, 0, 255) && (whole || (passes == 1 && read == 0 && written == one)),
          "a frame over a cleared EFB: " + std::to_string(passes) + " pass, " + std::to_string(read) + " bytes read, " + std::to_string(written) +
              " written (" + std::to_string(one) + ")");
    g.clear();
    // With multisampling, a copy reads what the passes before the last one drew too, though a pass resolves
    // only what it covers: a red band, a copy of the depth (which resolves no colour), then a small green
    // quad far from it, and the copy of the colour.
    const unsigned samples_before = t.renderer.msaa();
    for (const unsigned n : {2u, 4u}) {
        t.renderer.set_msaa(n);
        quad(g, 0, 0, 640, 528, -0.5f, 0, 0, 255);
        copy(kXfb, 0, 528, kToXfb | kClears);
        t.shown();
        const uint32_t pixels = g.bp[0x43];
        quad(g, 0, 100, 640, 200, -0.5f, 255, 0, 0);
        g.BP(0x43, 3);
        copy(g.scratch, 0, 528, kTexture);
        g.BP(0x43, pixels);
        scissor(100, 400, 200, 500);
        quad(g, 100, 400, 200, 500, -0.5f, 0, 255, 0);
        copy(kXfb, 0, 528, kToXfb);
        px = t.shown();
        check(is(at(px, 320, 150), 255, 0, 0) && is(at(px, 150, 450), 0, 255, 0) && is(at(px, 320, 450), 0, 0, 0),
              "multisampling, a copy reads what two passes drew: " + rgb(at(px, 320, 150)) + " | " + rgb(at(px, 150, 450)) + " | " + rgb(at(px, 320, 450)));
        // (Nothing is cleared, and the frame drew nothing into the band: its next one goes on from it.)
        scissor(300, 300, 340, 340);
        quad(g, 300, 300, 340, 340, -0.5f, 255, 255, 0);
        copy(kXfb, 0, 528, kToXfb | kClears);
        px = t.shown();
        check(is(at(px, 320, 150), 255, 0, 0) && is(at(px, 150, 450), 0, 255, 0) && is(at(px, 320, 320), 255, 255, 0),
              "multisampling, a frame that draws a part over the last one's picture: " + rgb(at(px, 320, 150)) + " | " + rgb(at(px, 320, 320)));
        // A copy narrower than the picture, which it clears: its pass resolves that part and lets its samples
        // go, so the copy mustn't resolve them again. Three passes: blue everywhere, red in the part, and
        // what the last copy reads (the part cleared, the blue around it).
        scissor(0, 0, 640, 528);
        const uint64_t passes_before = t.renderer.efb_traffic().passes;
        quad(g, 0, 0, 640, 528, -0.5f, 0, 0, 255);
        g.BP(0x43, 3);
        copy(g.scratch, 0, 528, kTexture);
        g.BP(0x43, pixels);
        scissor(0, 0, 608, 448);
        quad(g, 0, 0, 608, 448, -0.5f, 255, 0, 0);
        g.BP(0x49, 0), g.BP(0x4A, 607u | (447u << 10)), g.BP(0x4B, g.scratch >> 5), g.BP(0x4D, 608 / 16), g.BP(0x52, kTexture | kClears);
        gx::record_copy(g.regs(), kTexture | kClears);
        copy(kXfb, 0, 528, kToXfb | kClears);
        px = t.shown();
        const uint64_t made = t.renderer.efb_traffic().passes - passes_before;
        check(is(at(px, 300, 200), 0, 0, 0) && is(at(px, 624, 200), 0, 0, 255) && is(at(px, 300, 500), 0, 0, 255) && (whole || made == 3),
              "multisampling, a copy of a part that it clears: " + rgb(at(px, 300, 200)) + " | " + rgb(at(px, 624, 200)) + " | " + rgb(at(px, 300, 500)) + ", " +
                  std::to_string(made) + " passes");
        scissor(0, 0, 640, 528);
    }
    t.renderer.set_msaa(samples_before);
    g.clear();
}

// A copy's clear of the colour without the alpha (RGB8: no alpha to clear) is drawn by the clear
// pipeline, whose topology is dynamic as the draws' is: after lines or points it still covers
// its whole rectangle (left as theirs, it drew a line, or three points).
void clear_after_lines(Target& t, Gx& g) {
    for (const uint8_t opcode : {uint8_t(0xA8), uint8_t(0xB8)}) {
        quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 255);
        draw(g, opcode, {{100.0f, 200.0f, -0.5f, 255, 255, 255, 255}, {540.0f, 200.0f, -0.5f, 255, 255, 255, 255}});
        g.clear();
        const auto px = t.finish(g);
        const int left = lit(px, 0, 0, 640, 528);
        check(left == 0, std::string("a clear after ") + (opcode == 0xA8 ? "lines" : "points") + " covers the frame buffer: " +
                             std::to_string(left) + " pixels left lit");
    }
}

// XF's viewport left wild (not a number, or millions of pixels across: past what a device's viewport
// can be): the draw is skipped, as one with an empty viewport, and the draws around it are as ever.
void wild_viewports(Target& t, Gx& g) {
    const float nan = std::numeric_limits<float>::quiet_NaN(), mid_x = 342.0f + 320.0f;
    const auto viewport = [&](float half_w, float z_range, float x) { g.XFf(0x101A, half_w), g.XFf(0x101C, z_range), g.XFf(0x101D, x); };
    quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 0);
    viewport(nan, 16777215.0f, mid_x);
    quad(g, 0, 0, 640, 528, -0.4f, 0, 255, 0);
    viewport(320.0f, nan, mid_x);  // (the depth range)
    quad(g, 0, 0, 640, 528, -0.4f, 0, 255, 0);
    viewport(5.0e6f, 16777215.0f, mid_x);
    quad(g, 0, 0, 640, 528, -0.4f, 0, 0, 255);
    viewport(320.0f, 16777215.0f, mid_x - 4.0e6f);
    quad(g, 0, 0, 640, 528, -0.4f, 0, 0, 255);
    viewport(320.0f, 16777215.0f, mid_x);
    quad(g, 100, 100, 200, 200, -0.3f, 255, 255, 0);
    const auto px = t.finish(g);
    const bool ok = near(at(px, 50, 50), 255, 0, 0) && near(at(px, 600, 500), 255, 0, 0) && near(at(px, 320, 264), 255, 0, 0) &&
                    near(at(px, 150, 150), 255, 255, 0);
    check(ok, "a draw with a viewport that's not a number or past the device's is skipped, the others drawn: " + rgb(at(px, 50, 50)) +
                  " | " + rgb(at(px, 320, 264)) + " | " + rgb(at(px, 150, 150)));
}

// Triangle strips and lists are drawn as Vulkan strips and lists, without
// indices: a strip's alternate triangles must keep GX's winding (with culling
// on, all of the strip shows, or none), and a list's triangles all show.
void strips_and_lists(Target& t, Gx& g) {
    const uint32_t genmode = g.bp[0x00];
    int shown[3] = {};
    for (unsigned cull = 0; cull < 3; ++cull) {  // none, back, front
        g.BP(0x00, (genmode & ~(3u << 14)) | (cull << 14));
        draw(g, 0x98, {{100, 100, -0.5f, 255, 255, 255, 255}, {100, 300, -0.5f, 255, 255, 255, 255},
                       {200, 100, -0.5f, 255, 255, 255, 255}, {200, 300, -0.5f, 255, 255, 255, 255},
                       {300, 100, -0.5f, 255, 255, 255, 255}, {300, 300, -0.5f, 255, 255, 255, 255}});
        const auto px = t.finish(g);
        shown[cull] = lit(px, 100, 100, 300, 300);
    }
    g.BP(0x00, genmode);
    const int all = 200 * 200;
    check(std::abs(shown[0] - all) <= 400, "a triangle strip covers its band: " + std::to_string(shown[0]) + " of " + std::to_string(all));
    const bool one_way = (std::abs(shown[1] - all) <= 400 && shown[2] == 0) || (std::abs(shown[2] - all) <= 400 && shown[1] == 0);
    check(one_way, "culling keeps or drops a whole strip (its triangles wind alike): back " + std::to_string(shown[1]) + ", front " +
                       std::to_string(shown[2]));
    draw(g, 0x90, {{100, 100, -0.5f, 255, 255, 255, 255}, {100, 300, -0.5f, 255, 255, 255, 255}, {300, 100, -0.5f, 255, 255, 255, 255},
                   {300, 100, -0.5f, 255, 255, 255, 255}, {100, 300, -0.5f, 255, 255, 255, 255}, {300, 300, -0.5f, 255, 255, 255, 255}});
    const auto px = t.finish(g);
    const int list = lit(px, 100, 100, 300, 300);
    check(std::abs(list - all) <= 400, "a triangle list covers its square: " + std::to_string(list) + " of " + std::to_string(all));
}

// A texture of one I8 value, 8x4 (one tile), in guest memory.
void i8_texture(uint32_t phys, uint8_t value) { std::memset(rt::guest_ptr(0x80000000u | phys), value, 32); }

// A display list's run of primitives kept decoded (record_kept_run): from its second time it comes from
// the geometry kept for all frames, with the picture decoding it gives; one whose array elements or
// commands were written is decoded anew, and kept again some frames later.
void kept_runs(Target& t, Gx& g) {
    const char* const off = std::getenv("PUNCHOUT_KEEP_LISTS");
    const bool keeps = !(off && *off == '0') && !std::getenv("PUNCHOUT_FULL_VERTICES");
    g.setup();
    g.CP(0x50, (2u << 9) | (1u << 11) | (1u << 13));                     // position by an 8-bit index, normal and colour direct
    g.CP(0x70, 1u | (4u << 1) | (1u << 10) | (1u << 13) | (5u << 14));   // xyz f32, a normal of s8, RGBA8
    constexpr uint32_t kPlaces = 0x00680000u;
    g.CP(0xA0, kPlaces), g.CP(0xB0, 12);
    // Four squares side by side, a primitive each.
    const auto place = [&](uint32_t i, float x, float y) {
        const uint32_t words[3] = {f2u(x), f2u(y), f2u(-0.5f)};
        for (uint32_t w = 0; w < 3; ++w)
            for (uint32_t b = 0; b < 4; ++b) rt::guest_ptr(0x80000000u | kPlaces)[12 * i + 4 * w + b] = uint8_t(words[w] >> (24 - 8 * b));
    };
    std::vector<uint8_t> list;
    for (uint32_t q = 0; q < 4; ++q) {
        const float x = 40.0f + 100.0f * float(q);
        place(4 * q, x, 40), place(4 * q + 1, x + 60, 40), place(4 * q + 2, x + 60, 100), place(4 * q + 3, x, 100);
        list.insert(list.end(), {0x80, 0, 4});
        for (uint32_t v = 0; v < 4; ++v) list.insert(list.end(), {uint8_t(4 * q + v), 0, 0, 64, uint8_t(50 * (q + 1)), 100, 30, 255});
    }
    uint32_t serial = 1000;
    const auto frame = [&](bool may_keep, bool& kept) {
        gx::RunDrawn run{};
        kept = may_keep && gx::record_kept_run(g.regs(), list.data(), list.size(), 0x00690000u, ++serial, false, run);
        if (kept) check(run.bytes == list.size() && run.primitives == 4 && run.vertices == 16, "a kept run is its four primitives");
        else
            for (size_t at_ = 0; at_ < list.size(); at_ += 35) gx::record_primitive(g.regs(), list[at_], &list[at_ + 3], 4);
        return t.finish(g);
    };
    const auto same = [&](const std::vector<uint8_t>& px, const char* what) {
        bool kept;
        check(px == frame(false, kept), std::string("the picture of ") + what + " is the one decoding gives");
    };
    bool kept;
    auto px = frame(true, kept);
    check(!kept && near(at(px, 70, 70), 50, 100, 30) && near(at(px, 370, 70), 200, 100, 30), "a run's first time is decoded");
    frame(true, kept), frame(true, kept);  // (the kept geometry makes its first room, for vertices and then for indices)
    for (int i = 0; i < 3; ++i) {
        px = frame(true, kept);
        check(kept == keeps, "a run's next times come from the kept geometry");
    }
    same(px, "a kept run");
    // One place moved down: this frame already shows it.
    place(2, 100, 200), place(3, 40, 200);
    px = frame(true, kept);
    check(!kept && near(at(px, 70, 150), 50, 100, 30), "a run whose array was written is decoded anew");
    for (int i = 0; i < 4; ++i) px = frame(true, kept);
    check(kept == keeps && near(at(px, 70, 150), 50, 100, 30), "and kept again some frames later");
    same(px, "the run kept again");
    list[3 + 4] = 255;  // the first corner's red
    list[3 + 8 + 4] = list[3 + 16 + 4] = list[3 + 24 + 4] = 255;
    px = frame(true, kept);
    check(!kept && near(at(px, 70, 70), 255, 100, 30), "a run whose commands changed is decoded anew");
    for (int i = 0; i < 6; ++i) px = frame(true, kept);
    check(kept == keeps, "and kept again");
    same(px, "the run with new commands");
    // The kept geometry's room grows (the renderer makes its buffers anew): once with the graphics card
    // refusing the memory for its own copies, where the draws read the mapped ones, and once giving it.
    const auto grow = [](uint32_t vertices, uint32_t indices) {
        gx::kept_geometry().place(gx::KeptGeometry::kSmall, vertices);
        gx::kept_geometry().place(gx::KeptGeometry::kIndices, indices);
    };
    const bool copied = t.renderer.kept_copied();  // (not where the mapped memory is the GPU's own)
    for (const bool refused : {true, false}) {
        if (!keeps) break;
        refused ? grow(1u << 17, 1u << 19) : grow(1u << 18, 1u << 20);  // (each more than there is: the next frame's)
        check(frame(true, kept) == px && kept, "a kept run in the frame before");
        if (refused) host::set_refused_images(1, 2);
        const auto grown = frame(true, kept);
        host::set_refused_images(0, 0);
        check(kept && grown == px, refused ? "a kept run is drawn without graphics memory for its copy" : "and with a longer copy");
        check(t.renderer.kept_copied() == (copied && !refused), refused ? "from the mapped buffers" : "from the copy again");
        for (int k = 0; k < 2; ++k) check(frame(true, kept) == px && kept, "and in the frames after it");
    }
}

// A log of several frames played again by one thread, which takes them only at its end: it doesn't wait for
// another to take them (it would have for ever, at the third).
void frames_alone(Target& t, Gx& g) {
    gx::set_rendering(true, true);
    g.setup();
    for (int i = 0; i < 4; ++i) {
        g.BP(0x49, 0), g.BP(0x4A, 639u | (527u << 10)), g.BP(0x4B, kXfb >> 5), g.BP(0x4D, 640 / 16), g.BP(0x4E, 256), g.BP(0x52, 1u << 14);
        gx::record_copy(g.regs(), 1u << 14);
    }
    int frames = 0;
    while (auto f = gx::next_frame(0)) ++frames, t.renderer.render(*f), gx::recycle_frame(std::move(f));
    check(frames == 4, "four frames recorded and then taken by one thread: " + std::to_string(frames));
    gx::set_rendering(true);
}

void z_textures(Target& t, Gx& g) {
    for (int early = 0; early < 2; ++early) {
        i8_texture(kTexI8, 0x10);
        g.texture(kTexI8, 8, 4, 1);                       // I8: alpha 0x10
        g.color_from(10, 5);                              // draw the vertex colour; the texture is sampled all the same
        g.BP(0x43, early ? (1u << 6) : 0u);
        g.BP(0xF4, 0x100000), g.BP(0xF5, 0u | (2u << 2));  // Z texture: u8, replace: z = 0x100010, near
        quad(g, 0, 0, 640, 528, -0.5f, 0, 255, 0, true);   // green, at mid depth by its vertices
        g.BP(0xF5, 0), g.BP(0x43, 0);
        g.no_texture();
        quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 0);         // red at mid depth, LEQUAL: hidden only if the green wrote 0x100010
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        if (!early) check(near(p, 0, 255, 0), "a Z texture (replace, Z after texturing) writes depth: " + rgb(p));
        else check(near(p, 255, 0, 0), "a Z texture with the Z test before texturing leaves depth alone: " + rgb(p));
    }
}

// A frame with more textures than a pool of descriptor sets holds (4096 and some): drawn, not
// fatal. 4500 I8 textures, each one tile; the last one drawn is white over the middle.
void many_textures(Target& t, Gx& g) {
    constexpr uint32_t kMany = 0x00700000u, kCount = 4500;
    uint8_t* tiles = rt::guest_ptr(0x80000000u | kMany);
    std::memset(tiles, 0x00, size_t{kCount} * 32);
    std::memset(tiles + size_t{kCount - 1} * 32, 0xFF, 32);
    g.color_from(8, 4);  // the texture's colour
    for (uint32_t i = 0; i < kCount; ++i) {
        g.texture(kMany + i * 32, 8, 4, 1);
        quad(g, 300, 250, 340, 280, -0.5f, 255, 255, 255, true);
    }
    g.color_from(10, 5);
    g.no_texture();
    const auto px = t.finish(g);
    check(near(at(px, 320, 264), 255, 255, 255), "a frame of 4500 textures is drawn, the last one over the rest: " + rgb(at(px, 320, 264)));
}

// A texture's LOD bias, the game's (in 1/32) and the player's (set_lod_bias, as Billy Hatcher's):
// drawn one texel a pixel, a bias of +1 takes the second level (black here; the first is white),
// not the third (grey): the game's bias counted once, though both the sampler and the shader could give it.
void lod_bias(Target& t, Gx& g) {
    constexpr uint32_t kMip = 0x00380000u;
    uint8_t* levels = rt::guest_ptr(0x80000000u | kMip);
    std::memset(levels, 0xFF, 256), std::memset(levels + 256, 0x00, 64);  // I8 16x16, then 8x8
    std::memset(levels + 320, 0x80, 32);                                  // and 4x4 (one 8x4 tile)
    int got[3] = {};
    for (int pass = 0; pass < 3; ++pass) {  // no bias, the game's, the player's
        t.renderer.set_lod_bias(pass == 2 ? 1.0f : 0.0f);
        g.texture(kMip, 16, 16, 1);
        g.BP(0x80, 1u | (1u << 2) | (1u << 5) | (pass == 1 ? 32u << 9 : 0u));  // repeat; the nearest level, nearest texel
        g.BP(0x84, 32u << 8);                                                // levels 0 to 2
        g.color_from(8, 5);                                                  // the texture's colour
        quad(g, 0, 0, 16, 16, -0.5f, 255, 255, 255, true);
        // (Off the quad's diagonals: multisampled, the pixels along the edge its two triangles share
        // take their texture coordinates at a covered sample, not the centre, which upsets the
        // level of detail there; one texel a pixel is just where a slip picks the next level.)
        got[pass] = at(t.finish(g), 4, 8)[0];
    }
    t.renderer.set_lod_bias(0.0f);
    g.no_texture();
    check(got[0] == 255 && got[1] == 0 && got[2] == 0, "a LOD bias of +1, the game's or the player's, samples the next mip level (once): " +
                                                       std::to_string(got[0]) + " without, " + std::to_string(got[1]) + " the game's, " +
                                                       std::to_string(got[2]) + " the player's");
}

void depth_copy(Target& t, Gx& g) {
    // Depth 0.3 of the way: 0x4CCCCC, so Z8 (the high byte) is 0x4C and Z8M (the
    // middle byte) 0xCC. Z8M is what shows the bytes are split: reading the
    // depth image as a colour gets the high byte about right by itself.
    const uint32_t z = uint32_t(0.3 * 16777215.0);
    struct Case { uint32_t fmt4; const char* name; int want; };
    const Case cases[] = {{1, "Z8 (the high byte)", int(z >> 16)}, {3, "Z8M (the middle byte)", int((z >> 8) & 255)}};
    for (const Case& k : cases) {
        quad(g, 0, 0, 640, 528, -0.3f, 0, 0, 0);
        g.BP(0x43, 3);                                    // Z24: the copy reads depth
        g.BP(0x49, 0), g.BP(0x4A, 63u | (63u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 64 / 32);
        const uint32_t cmd = k.fmt4 << 3;                 // texture copy: R8 (8) or G8 (9)
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        g.BP(0x43, 0);
        g.texture(kCopyTex, 64, 64, 1);                   // sampled as I8
        g.color_from(8, 4);                               // texture colour
        quad(g, 0, 0, 640, 528, -0.1f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        char want[8];
        std::snprintf(want, sizeof want, "0x%02X", k.want);
        check(near(p, k.want, k.want, k.want, 2), std::string("an EFB copy of depth as ") + k.name + " is " + want + ": " + rgb(p));
    }
    // The copy filter isn't for a copy of depth (its bytes are one number, not channels to blend):
    // with deflicker weights of 16/32/16 set, the last line above a step in depth keeps its own
    // value. Blended with the line below it would be 0x4C + (0xB3 - 0x4C) / 4 = 0x65.
    {
        quad(g, 0, 0, 640, 32, -0.3f, 0, 0, 0);
        quad(g, 0, 32, 640, 528, -0.7f, 0, 0, 0);
        g.BP(0x53, 8u | (8u << 6) | (10u << 12) | (12u << 18));
        g.BP(0x54, 10u | (8u << 6) | (8u << 12));
        g.BP(0x43, 3);                                    // Z24: the copy reads depth
        g.BP(0x49, 0), g.BP(0x4A, 63u | (63u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 64 / 32);
        const uint32_t cmd = 1u << 3;                     // Z8
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        g.BP(0x53, 0x595000), g.BP(0x54, 0x15);           // GXInit's again
        g.BP(0x43, 0);
        g.texture(kCopyTex, 64, 64, 1);
        g.color_from(8, 4);
        quad(g, 0, 0, 640, 528, -0.1f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 259);              // the copy's line 31, the last above the step
        check(near(p, int(z >> 16), int(z >> 16), int(z >> 16), 2),
              "the copy filter leaves a copy of depth alone (0x4C above a step, not 0x65): " + rgb(p));
    }
}

// An EFB copy is drawn from while the memory under it holds what it did then (the copy itself
// isn't written there): the CPU writing past its first 4 KB, the texture is drawn from memory.
void copy_memory_rewritten(Target& t, Gx& g) {
    uint8_t* const m = rt::guest_ptr(0x80000000u | kCopyTex);
    std::memset(m, 0x20, 128 * 128);
    quad(g, 0, 0, 640, 528, -0.3f, 0, 0, 0);
    g.BP(0x43, 3);                                        // Z24: a Z8 copy, 0x4C, at 128x128 I8 (16 KB)
    g.BP(0x49, 0), g.BP(0x4A, 127u | (127u << 10));
    g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 128 / 32);
    g.BP(0x52, 1u << 3);
    gx::record_copy(g.regs(), 1u << 3);
    g.BP(0x43, 0);
    const auto drawn = [&] {
        g.texture(kCopyTex, 128, 128, 1);
        g.color_from(8, 4);
        quad(g, 0, 0, 640, 528, -0.1f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        return t.finish(g);
    };
    const auto copied = drawn();
    std::memset(m + 8192, 0xFF, 8192);                    // the copy's lower half, by the CPU
    const auto rewritten = drawn();
    check(near(at(copied, 320, 400), 0x4C, 0x4C, 0x4C) && near(at(rewritten, 320, 100), 0x20, 0x20, 0x20) &&
              near(at(rewritten, 320, 400), 255, 255, 255),
          "a copy's memory rewritten past its first 4 KB is drawn as written: " + rgb(at(copied, 320, 400)) + " then " +
              rgb(at(rewritten, 320, 100)) + " | " + rgb(at(rewritten, 320, 400)));
}

void rg8_gb8(Target& t, Gx& g) {
    for (int gb = 0; gb < 2; ++gb) {
        quad(g, 0, 0, 640, 528, -0.5f, 0x40, 0x80, 0xC0);
        g.BP(0x49, 0), g.BP(0x4A, 63u | (63u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 64 / 16);
        const uint32_t fmt4 = gb ? 9u : 7u;               // RG8 = 11, GB8 = 12: fmt/2 + (fmt & 1) * 8
        const uint32_t cmd = fmt4 << 3;
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        g.texture(kCopyTex, 64, 64, 3);                   // sampled as IA8
        g.color_from(8, 4);
        quad(g, 0, 0, 640, 528, -0.25f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        const int want = gb ? 0x80 : 0x40;
        check(near(p, want, want, want), std::string(gb ? "GB8" : "RG8") + " copies sample with intensity from " +
                                             (gb ? "green" : "red") + ": " + rgb(p));
    }
}

// ---- pictures between frames (interp.hpp; Mario Kart's render_test cases)

// A perspective projection for the scenes below: x and y of a point ten units ahead reach the
// picture's edge at 5; near 1, far 400 (the cut and jump rules are in shares of the far
// distance: a camera step over 1.56 here is a cut, a model's over 3.1 a jump).
void perspective(Gx& g) {
    g.XFf(0x1020, 2.0f), g.XFf(0x1021, 0.0f), g.XFf(0x1022, 2.0f), g.XFf(0x1023, 0.0f);
    g.XFf(0x1024, -1.0f / 399.0f), g.XFf(0x1025, -400.0f / 399.0f), g.XF(0x1026, 0);
}
struct Mat {
    float m[12];
};
Mat camera_at(float x) { return {{1, 0, 0, -x, 0, 1, 0, 0, 0, 0, 1, 0}}; }
// A model turned `degrees` about the axis towards the camera, at (x, y) ten units ahead.
Mat model_at(float x, float y, float degrees = 0) {
    const float a = degrees * 3.14159265f / 180.0f, c = std::cos(a), s = std::sin(a);
    return {{c, -s, 0, x, s, c, 0, y, 0, 0, 1, -10}};
}
// A white rectangle (half sizes w, h) drawn with the model matrix under the view, its load
// tagged `tag` as the native loader tags it (gpu.cpp hands the recorder the same).
void object(Gx& g, const Mat& view, const Mat& model, uint32_t tag, float w = 0.25f, float h = 0.25f) {
    Mat mv = model;
    for (int r = 0; r < 3; ++r) mv.m[4 * r + 3] += view.m[4 * r + 3];  // the cameras here only move
    for (unsigned i = 0; i < 12; ++i) g.xf[i] = f2u(mv.m[i]);
    gx::xf_changed(0, 12);
    gx::matrix_loaded(0, g.xf, tag, view.m);
    quad(g, -w, h, w, -h, 0, 255, 255, 255);
}
// The middle of what is lit in a window, and its extent.
struct Blob {
    double x = 0, y = 0;
    int n = 0, w = 0, h = 0;
};
Blob blob(const std::vector<uint8_t>& px, int x0, int y0, int x1, int y1) {
    Blob b;
    int lx = 1 << 20, hx = -1, ly = 1 << 20, hy = -1;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            if (at(px, x, y)[0] > 128) b.x += x + 0.5, b.y += y + 0.5, ++b.n, lx = std::min(lx, x), hx = std::max(hx, x), ly = std::min(ly, y), hy = std::max(hy, y);
    if (b.n) b.x /= b.n, b.y /= b.n, b.w = hx - lx + 1, b.h = hy - ly + 1;
    return b;
}
std::string num(double v) {
    char s[32];
    std::snprintf(s, sizeof s, "%.1f", v);
    return s;
}

// Two frames, the camera moving 0.4 to the right between them: an object that
// moves, one that turns 170 degrees, one that jumps, one only in the newer
// frame and one only in the older. Screen x of world x under a camera at e:
// 320 + 64 (x - e). `clearing`: the frames end by clearing the EFB; else the
// renderer keeps what each started from (Punch-Out's fights leave the depth).
void between_frames(Target& t, Gx& g, bool clearing) {
    const std::string how = clearing ? "" : " (frames that don't clear)";
    const auto frame = [&](int n) {
        perspective(g);
        const Mat cam = camera_at(n ? 0.4f : 0.0f);
        object(g, cam, model_at(n ? -1.0f : -2.0f, 3.0f), 0x80100000u);              // moves one unit
        object(g, cam, model_at(2.0f, 3.0f, n ? 170.0f : 0.0f), 0x80100040u, 0.5f, 0.05f);  // a bar, turning
        object(g, cam, model_at(n ? 3.0f : -3.0f, -1.5f), 0x80100080u);              // jumps six units
        if (n) object(g, cam, model_at(0.0f, -3.5f), 0x801000C0u);                   // new in the second frame
        else object(g, cam, model_at(3.0f, -3.5f), 0x80100100u);                     // gone from the second
        return t.end_frame(g, true, clearing);
    };
    t.end_frame(g, true, clearing);  // (the frame before the first ends as the others do)
    const auto a = frame(0), b = frame(1);
    const auto& pc = t.renderer.pairing();
    check(pc.paired == 2 && pc.jumped == 1 && pc.alone == 2 && pc.cuts == 0,
          "matrices pair by tag: " + std::to_string(pc.paired) + " paired, " + std::to_string(pc.jumped) + " jumped, " +
              std::to_string(pc.alone) + " alone (2, 1, 2)" + how);
    const auto one = t.between(1.0f), half = t.between(0.5f);
    check(!one.empty() && one == b, "the picture at phase 1 is the frame's own, pixel for pixel" + how);
    if (half.empty()) return check(false, "no picture between the two frames" + how);
    // At 0.5 the camera is at 0.2. The mover is at -1.5: x = 320 + 64 * -1.7 = 211.2 (the frames: 192 and 230.4).
    const Blob mover = blob(half, 100, 20, 300, 130);
    // (Over 800 pixels as drawn without multisampling; with 2x those half covered at its edges are half white, not lit.)
    check(std::abs(mover.x - 211.2) < 1.0 && mover.n > 700, "half way, a moving object is half way: x " + num(mover.x) + " (211.2)" + how);
    // The bar is 64 pixels long: at 85 degrees it stands (blending the matrices' entries would leave a speck).
    const Blob bar = blob(half, 380, 20, 520, 150);
    check(bar.h > 45 && bar.w < 20 && std::abs(bar.x - (320 + 64 * 1.8)) < 1.5,
          "half way through a half turn, a bar stands on end: " + std::to_string(bar.w) + " x " + std::to_string(bar.h) + " at x " + num(bar.x) + how);
    // The jumper is where the newer frame has it (3), seen from 0.2: 499.2. Nothing at the place half way.
    const Blob jumper = blob(half, 420, 300, 600, 400), midway = blob(half, 250, 300, 400, 400);
    check(std::abs(jumper.x - 499.2) < 1.0 && midway.n == 0,
          "an object that jumps isn't shown half way: x " + num(jumper.x) + " (499.2), " + std::to_string(midway.n) + " pixels in between" + how);
    // The new object stays put in the world (0) under the blended camera: 307.2. The one that left is gone.
    const Blob fresh = blob(half, 200, 420, 420, 528), gone = blob(half, 440, 420, 640, 528);
    check(std::abs(fresh.x - 307.2) < 1.0 && gone.n == 0, "an object new in the frame stands still in the world, one gone from it isn't drawn: x " +
                                                              num(fresh.x) + " (307.2), " + std::to_string(gone.n) + " pixels of the other" + how);
    // Phase 0 with everything paired is the frame before (the same draws, its matrices).
    const auto pair = [&](int n) {
        perspective(g);
        const Mat cam = camera_at(n ? 0.4f : 0.0f);
        object(g, cam, model_at(n ? -1.0f : -2.0f, 3.0f), 0x80100000u);
        object(g, cam, model_at(2.0f, -2.0f, n ? 50.0f : 0.0f), 0x80100040u, 0.5f, 0.05f);
        return t.end_frame(g, true, clearing);
    };
    const auto a2 = pair(0);
    pair(1);
    check(t.between(0.0f) == a2, "the picture at phase 0 is the frame before, pixel for pixel" + how);
    (void)a;
    // A cut: the camera 30 units away in a tick. No picture between; the caller shows the frame.
    perspective(g);
    object(g, camera_at(30.4f), model_at(30.0f, 0.0f), 0x80100000u);
    t.end_frame(g, true, clearing);
    check(t.between(0.5f).empty() && t.renderer.pairing().cuts == 1, "a camera cut gives no picture between" + how);
    t.renderer.discard_held();
}

// Leaving interpolation or changing filtering invalidates recorded GPU resources
// and old frame history, even if no replacement frame is available yet.
void replay_changes(Target& t, Gx& g) {
    const auto frame = [&](float x, bool held) {
        perspective(g);
        object(g, camera_at(0), model_at(x, 0), 0x80100000u);
        t.end_frame(g, held);
    };
    frame(0, true), frame(0.2f, true);
    check(!t.between(0.5f).empty(), "replay history starts with consecutive frames");
    frame(0.4f, false);
    check(!t.renderer.held() && t.between(0.5f).empty(), "an ordinary frame discards old replay resources");
    frame(0.6f, true);
    check(t.between(0.5f).empty(), "resuming interpolation never blends across a gap in history");
    frame(0.8f, true);
    check(!t.between(0.5f).empty(), "the next consecutive frame resumes interpolation");
    t.renderer.discard_held();
    check(!t.renderer.held() && t.between(0.5f).empty(), "a mode change clears replay before a new frame arrives");
    frame(1.0f, true), frame(1.2f, true);
    check(!t.between(0.5f).empty(), "replay is ready before changing filtering");
    t.renderer.set_anisotropy(2);
    check(!t.renderer.held() && t.between(0.5f).empty(), "changing filtering discards descriptors using destroyed samplers");
    t.renderer.set_anisotropy(1);
    frame(1.4f, true), frame(1.6f, true);
    check(!t.between(0.5f).empty(), "replay is ready before changing the LOD bias");
    t.renderer.set_lod_bias(-0.5f);
    check(!t.renderer.held() && t.between(0.5f).empty(), "a new LOD bias discards descriptors using destroyed samplers");
    t.renderer.set_lod_bias(0.0f);
}

const rt::FunctionEntry kNoFunctions[] = {{0x80004000u, [](rt::Cpu&) {}}};

// punchout_render_test --pack-test: texture packs (texture.hpp), without a GPU. Names: the same bytes
// give the same name, another palette or format another; names read back. PNG files round trip.
// Then through the texture cache: textures dumped once each, as decoded; a replacement in a folder
// of the load folder drawn in its texture's place once read (the original until then), with its
// mip levels and LOD shift; the folder read again (files added, edited, removed: only those textures
// made again); a place whose texture changes every frame no longer dumped; packs off, the original again.
int pack_test() {
    namespace fs = std::filesystem;
    // Names.
    std::vector<uint8_t> bytes(512), palette_a(32), palette_b(32);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 7 + 3);
    for (size_t i = 0; i < palette_a.size(); ++i) palette_a[i] = uint8_t(i), palette_b[i] = uint8_t(i);
    palette_b[5] ^= 0x10;
    const gx::PackId a = gx::pack_id(8, 32, 32, 1, bytes.data(), bytes.size(), palette_a.data(), 32, 2);
    const gx::PackId a2 = gx::pack_id(8, 32, 32, 1, std::vector<uint8_t>(bytes).data(), bytes.size(), std::vector<uint8_t>(palette_a).data(), 32, 2);
    const gx::PackId b = gx::pack_id(8, 32, 32, 1, bytes.data(), bytes.size(), palette_b.data(), 32, 2);
    const gx::PackId b_format = gx::pack_id(8, 32, 32, 1, bytes.data(), bytes.size(), palette_a.data(), 32, 1);
    check(a == a2 && gx::pack_name(a, 8, 32, 32) == gx::pack_name(a2, 8, 32, 32), "packs: the same bytes and palette, the same name");
    check(a.texture == b.texture && a.palette != b.palette && gx::pack_name(a, 8, 32, 32) != gx::pack_name(b, 8, 32, 32),
          "packs: another palette, another name (" + gx::pack_name(a, 8, 32, 32) + ", " + gx::pack_name(b, 8, 32, 32) + ")");
    check(a.palette != b_format.palette, "packs: the palette's format counts");
    const gx::PackId i8 = gx::pack_id(1, 32, 16, 1, bytes.data(), bytes.size(), nullptr, 0, 0);
    check(i8.texture != a.texture && i8.palette == 0 && gx::pack_id(1, 16, 32, 1, bytes.data(), bytes.size(), nullptr, 0, 0).texture != i8.texture &&
              gx::pack_id(1, 32, 16, 2, bytes.data(), bytes.size(), nullptr, 0, 0).texture != i8.texture,
          "packs: the format, the shape and the level count count");
    bytes[300] ^= 1;
    check(gx::pack_id(1, 32, 16, 1, bytes.data(), bytes.size(), nullptr, 0, 0).texture != i8.texture, "packs: one bit of the data counts");
    bytes[300] ^= 1;
    // Fixed values: the names are a file format (texture.hpp: pack_id never changes).
    const std::string fixed = gx::pack_name(i8, 1, 32, 16);
    std::printf("     (the fixed name: %s)\n", fixed.c_str());
    check(fixed == "d78e48d37721e809_I8_32x16.png", "packs: the hash is the one it always was (" + fixed + ")");
    gx::PackId parsed;
    const std::string name_a = gx::pack_name(a, 8, 32, 32);
    std::string upper = name_a;
    for (char& c : upper) c = char(std::toupper(static_cast<unsigned char>(c)));
    check(gx::parse_pack_name(name_a, parsed) && parsed == a && gx::parse_pack_name(upper, parsed) && parsed == a &&
              gx::parse_pack_name(fixed, parsed) && parsed == i8,
          "packs: names read back (any case)");
    check(!gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x16.jpg", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d3_I8_32x16.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I9_32x16.png", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32y16.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_C8_32x16.png", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x16_0000000000000000.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_4294967297x16.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x4294967297.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_+32x16.png", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x16x.png", parsed) && !gx::parse_pack_name("notes.txt", parsed),
          "packs: other names aren't a texture's");
    {  // Any palette ($), and mip levels' files (_mip<n>).
        gx::PackId any;
        unsigned level = 99;
        check(gx::parse_pack_name("0123456789abcdef_C8_64x64_$.png", any, &level) && any.any_palette && any.palette == 0 &&
                  any.texture == 0x0123456789abcdefull && level == 0 && !gx::parse_pack_name("0123456789abcdef_I8_64x64_$.png", any),
              "packs: $ in the palette's place names any palette (palette formats only)");
        const std::string mip = gx::pack_mip_name(a, 8, 32, 32, 2);
        check(mip == name_a.substr(0, name_a.size() - 4) + "_mip2.png" && gx::parse_pack_name(mip, parsed, &level) && parsed == a && level == 2,
              "packs: a mip level's name reads back with its level (" + mip + ")");
        check(!gx::parse_pack_name(mip, parsed) && !gx::parse_pack_name(name_a.substr(0, name_a.size() - 4) + "_mip0.png", parsed, &level) &&
                  !gx::parse_pack_name(name_a.substr(0, name_a.size() - 4) + "_mip02.png", parsed, &level) &&
                  gx::parse_pack_name(fixed, parsed, &level) && level == 0,
              "packs: a level's file isn't a texture's own; level 0 and leading zeros aren't levels");
    }

    // PNG files.
    const fs::path root = fs::current_path() / "pack_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "load" / "folder", ec);
    std::vector<uint8_t> px(3 * 2 * 4);
    for (size_t i = 0; i < px.size(); ++i) px[i] = uint8_t(i * 37 + 1);
    std::string error;
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> back;
    check(host::save_png(root / "round.png", 3, 2, px.data(), error) && host::load_png(root / "round.png", w, h, back, error) && w == 3 && h == 2 &&
              back == px,
          "packs: a PNG file reads back as written, alpha too " + error);
#if defined(_WIN32)
    // Native file access reads a PNG even when a folder's UTF-16 name has no UTF-8 spelling.
    {
        const fs::path odd = root / fs::path(L"half-\xD83D");
        const bool made = fs::create_directories(odd, ec) && fs::copy_file(root / "round.png", odd / "round.png", ec);
        std::string opened, missing;
        const bool read = host::load_png(odd / "round.png", w, h, back, opened) && w == 3 && h == 2 && back == px;
        const bool refused = !host::load_png(odd / "none.png", w, h, back, missing);
        check(made && read && refused && missing.find("half-\xEF\xBF\xBD") != std::string::npos,
              "packs: PNG loading uses the native path and reports a missing file: " + missing);
        fs::remove_all(odd, ec);
    }
#endif
    // A PNG whose header says 20000 x 20000 is refused by that, before any of it is decoded (a real one
    // would take 1.6 GB, twice, first).
    if (std::FILE* f = std::fopen((root / "huge.png").string().c_str(), "wb")) {
        static constexpr unsigned char kHeader[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R',
                                                    0, 0, 0x4e, 0x20, 0, 0, 0x4e, 0x20, 8, 6, 0, 0, 0};
        std::fwrite(kHeader, 1, sizeof kHeader, f);
        std::fclose(f);
    }
    error.clear();
    check(!host::load_png(root / "huge.png", w, h, back, error) && error.find("too large picture (20000x20000;") != std::string::npos,
          "packs: a 20000x20000 PNG is refused by its header: " + error);

    // Through the texture cache: an I8 texture with five levels, and a C4 one under two palettes.
    constexpr uint32_t kI8 = 0x00300000, kC4 = 0x00310000, kPalA = 0x00320000, kPalB = 0x00320100;
    uint32_t i8_bytes = 0;
    for (uint32_t l = 0, s = 16; l < 5; ++l, s = std::max(1u, s / 2)) i8_bytes += gx::texture_bytes(1, s, s);
    for (uint32_t i = 0; i < i8_bytes; ++i) rt::guest_ptr(0x80000000u | kI8)[i] = uint8_t(i * 13);
    for (uint32_t i = 0; i < 32; ++i) rt::guest_ptr(0x80000000u | kC4)[i] = uint8_t(i * 29 + 5);
    for (uint32_t i = 0; i < 32; ++i) rt::guest_ptr(0x80000000u | kPalA)[i] = uint8_t(i * 11), rt::guest_ptr(0x80000000u | kPalB)[i] = uint8_t(255 - i * 11);
    gx::load_tlut(kPalA, 0x40000, 32);
    gx::load_tlut(kPalB, 0x40200, 32);
    uint32_t bp[256] = {};
    const auto map_i8 = [&] {
        bp[0x80] = 1 << 5, bp[0x84] = (3 * 16 + 8) << 8;  // mipmapped, LOD up to 3.5: five levels (the fifth blended in)
        bp[0x88] = 15 | 15 << 10 | 1u << 20, bp[0x94] = kI8 >> 5;
    };
    const auto map_c4 = [&](uint32_t tmem) {
        bp[0x80] = 0, bp[0x84] = 0;
        bp[0x88] = 7 | 7 << 10 | 8u << 20, bp[0x94] = kC4 >> 5, bp[0x98] = (tmem >> 9) | 2u << 10;  // RGB5A3 palette
    };
    gx::Frame frame;
    const auto texture = [&](int32_t id) -> const gx::Texture* {
        for (const gx::Texture& t : frame.textures)
            if (t.id == id) return &t;
        return nullptr;
    };
    const auto end_frame = [&] {
        gx::wait_texture_packs();
        frame.clear();
        gx::textures_end_frame(frame);
    };
    gx::set_texture_packs({}, root / "dump");
    end_frame();
    map_i8();
    const int32_t id_i8 = gx::texture_for(bp, 0, frame, w, h);
    const gx::Texture* t = texture(id_i8);
    const std::vector<uint8_t> original = t ? std::vector<uint8_t>(t->rgba.begin(), t->rgba.begin() + 16 * 16 * 4) : std::vector<uint8_t>{};
    check(t && t->levels == 5 && t->lod_shift == 0, "packs: the I8 texture decoded, five levels");
    map_c4(0x40000);
    const int32_t id_a = gx::texture_for(bp, 0, frame, w, h);
    map_c4(0x40200);
    const int32_t id_b = gx::texture_for(bp, 0, frame, w, h);
    check(id_a != id_b, "packs: the C4 texture under two palettes is two textures");
    end_frame();
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);  // (not decoded again: not dumped again)
    end_frame();
    std::vector<fs::path> dumped;
    for (const auto& e : fs::directory_iterator(root / "dump", ec)) dumped.push_back(e.path());
    std::sort(dumped.begin(), dumped.end());
    const gx::PackStats after_dump = gx::texture_pack_stats();
    check(dumped.size() == 3 && after_dump.dumped == 3, "packs: three textures, three files dumped (" + std::to_string(dumped.size()) + ")");
    const gx::PackId id_i8_pack = gx::pack_id(1, 16, 16, 5, rt::guest_ptr(0x80000000u | kI8), i8_bytes, nullptr, 0, 0);
    const fs::path i8_file = root / "dump" / gx::pack_name(id_i8_pack, 1, 16, 16);
    check(host::load_png(i8_file, w, h, back, error) && w == 16 && h == 16 && back == original,
          "packs: the I8 texture's file is its first level as decoded (" + i8_file.filename().string() + ")");
    unsigned palette_files = 0;
    for (const fs::path& p : dumped) palette_files += p.filename().string().find("_C4_8x8_") != std::string::npos;
    check(palette_files == 2, "packs: the C4 texture's two files, a palette hash each");

    // A replacement, 32x32 (twice the size: a level more, the LOD range one up), in a folder of the load folder.
    std::vector<uint8_t> yellow(32 * 32 * 4);
    for (size_t i = 0; i < yellow.size(); i += 4) yellow[i] = 250, yellow[i + 1] = 210, yellow[i + 2] = 20, yellow[i + 3] = 255;
    check(host::save_png(root / "load" / "folder" / gx::pack_name(id_i8_pack, 1, 16, 16), 32, 32, yellow.data(), error), "packs: a replacement written");
    gx::set_texture_packs(root / "load", {});
    end_frame();  // (the folder read: every texture released, to be made again)
    map_i8();
    const int32_t first = gx::texture_for(bp, 0, frame, w, h);
    t = texture(first);
    check(t && t->width == 16 && t->rgba.size() >= original.size() && std::equal(original.begin(), original.end(), t->rgba.begin()),
          "packs: the original drawn while its replacement is read");
    end_frame();  // (the replacement arrived: the texture released)
    map_i8();
    const int32_t replaced = gx::texture_for(bp, 0, frame, w, h);
    t = texture(replaced);
    size_t levels_bytes = 0;
    for (uint32_t s = 32; s >= 1; s /= 2) levels_bytes += size_t(s) * s * 4;
    check(replaced != first && t && t->width == 32 && t->height == 32 && t->levels == 6 && t->lod_shift == 1 && t->rgba.size() == levels_bytes &&
              t->rgba[0] == 250 && t->rgba[levels_bytes - 4] == 250 && t->rgba[levels_bytes - 2] == 20,
          "packs: the replacement drawn in its place, six levels, the LOD range one up");
    check(w == 16 && h == 16, "packs: the texture's size as the game has it is the original's");
    map_c4(0x40000);
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 8 && gx::texture_pack_stats().files == 1, "packs: a texture with no replacement is itself");

    // The folder read again (the menu's Reload): a file added is drawn, a file edited is read again,
    // a file removed gives the original back, and a texture whose file is unchanged isn't made again.
    const gx::PackId id_a_pack = gx::pack_id(8, 8, 8, 1, rt::guest_ptr(0x80000000u | kC4), 32, rt::guest_ptr(0x80000000u | kPalA), 32, 2);
    const fs::path c4_file = root / "load" / gx::pack_name(id_a_pack, 8, 8, 8);
    std::vector<uint8_t> green(8 * 8 * 4), blue(64 * 64 * 4);
    for (size_t i = 0; i < green.size(); i += 4) green[i] = 10, green[i + 1] = 200, green[i + 2] = 30, green[i + 3] = 255;
    for (size_t i = 0; i < blue.size(); i += 4) blue[i] = 5, blue[i + 1] = 40, blue[i + 2] = 240, blue[i + 3] = 255;
    check(host::save_png(c4_file, 8, 8, green.data(), error), "packs: a second replacement written");
    gx::set_texture_packs(root / "load", {});
    end_frame();  // (read again: the C4 texture released, the I8 one kept)
    map_i8();
    check(gx::texture_for(bp, 0, frame, w, h) == replaced && gx::texture_pack_stats().files == 2,
          "packs: read again, a texture whose file didn't change kept as it was");
    map_c4(0x40000);
    gx::texture_for(bp, 0, frame, w, h);
    end_frame();
    map_c4(0x40000);
    const int32_t green_id = gx::texture_for(bp, 0, frame, w, h);
    t = texture(green_id);
    check(t && t->width == 8 && t->rgba.size() >= 4 && t->rgba[1] == 200, "packs: read again, a file added drawn");
    const fs::path i8_load = root / "load" / "folder" / gx::pack_name(id_i8_pack, 1, 16, 16);
    check(host::save_png(i8_load, 64, 64, blue.data(), error), "packs: a replacement edited");
    fs::remove(c4_file, ec);
    gx::set_texture_packs(root / "load", {});
    end_frame();
    map_c4(0x40000);
    const int32_t c4_back = gx::texture_for(bp, 0, frame, w, h);
    t = texture(c4_back);
    check(c4_back != green_id && t && t->width == 8 && t->rgba.size() >= 4 && t->rgba[1] != 200 && gx::texture_pack_stats().files == 1,
          "packs: read again, a file removed gives the original back");
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);  // (the edited file asked for)
    end_frame();
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 64 && t->levels == 7 && t->lod_shift == 2 && t->rgba[2] == 240, "packs: read again, a file edited drawn as it now is");
    // A replacement larger than the GPU's textures may be (here 32 each way): halved until it fits.
    gx::set_largest_texture(32);
    std::vector<uint8_t> wide(128 * 64 * 4);
    for (size_t i = 0; i < wide.size(); i += 4) wide[i] = 5, wide[i + 1] = 180, wide[i + 2] = 60, wide[i + 3] = 255;
    check(host::save_png(i8_load, 128, 64, wide.data(), error), "packs: a replacement too large for the GPU written");
    gx::set_texture_packs(root / "load", {});
    end_frame();
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);
    end_frame();
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 32 && t->height == 16 && t->rgba.size() >= 4 && t->rgba[1] == 180,
          "packs: a replacement too large for the GPU halved to fit (" + std::to_string(t ? t->width : 0) + "x" + std::to_string(t ? t->height : 0) + ")");
    gx::set_largest_texture(0);

    // A place whose texture changes every frame: dumped a few times, then not while it does.
    gx::set_texture_packs({}, root / "dump2");
    end_frame();
    const uint64_t skipped = gx::texture_pack_stats().skipped;
    for (unsigned n = 0; n < 8; ++n) {
        rt::guest_ptr(0x80000000u | kC4)[0] = uint8_t(100 + n);
        gx::textures_invalidated();
        map_c4(0x40000);
        gx::texture_for(bp, 0, frame, w, h);
        end_frame();
    }
    size_t dump2 = 0;
    for (const auto& e : fs::directory_iterator(root / "dump2", ec)) dump2 += e.is_regular_file();
    check(dump2 == 3 && gx::texture_pack_stats().skipped - skipped == 5,
          "packs: a texture changing every frame dumped three times, then skipped (" + std::to_string(dump2) + " files)");

    // Dumps dropped as the writer fell 64 MB behind (a scene's loading): dumped once it has caught
    // up. They stayed in the cache, so they were never decoded again and never dumped.
    {
        gx::set_texture_packs({}, root / "dump3");
        end_frame();
        constexpr uint32_t kBig = 0x00400000;  // 1 MB of I8, read as 1024 wide and 24 heights
        for (uint32_t i = 0; i < (1u << 20); ++i) rt::guest_ptr(0x80000000u | kBig)[i] = uint8_t((i * 2654435761u) >> 13);
        constexpr unsigned kBigCount = 24;
        const auto draw_big = [&] {
            for (unsigned n = 0; n < kBigCount; ++n) {
                bp[0x80] = 0, bp[0x84] = 0;
                bp[0x88] = 1023 | (1023 - n * 4) << 10 | 1u << 20, bp[0x94] = kBig >> 5;
                gx::texture_for(bp, 0, frame, w, h);
            }
        };
        const uint64_t dropped_before = gx::texture_pack_stats().dropped;
        draw_big();
        end_frame();
        const uint64_t dropped = gx::texture_pack_stats().dropped - dropped_before;
        for (unsigned round = 0; round < 3; ++round) {
            draw_big();
            end_frame();
        }
        size_t dump3 = 0;
        for (const auto& e : fs::directory_iterator(root / "dump3", ec)) dump3 += e.is_regular_file();
        check(dump3 == kBigCount, "packs: textures whose dumps were dropped (" + std::to_string(dropped) + ") are dumped once the writer catches up (" +
                                       std::to_string(dump3) + " files of " + std::to_string(kBigCount) + ")");
    }

    // texture_dump_mips: the I8 texture's five levels, each a file.
    {
        gx::set_texture_pack_options(true, false);
        gx::set_texture_packs({}, root / "dump4");
        end_frame();
        map_i8();
        gx::texture_for(bp, 0, frame, w, h);
        end_frame();
        size_t files = 0, mips = 0;
        for (const auto& e : fs::directory_iterator(root / "dump4", ec)) files += e.is_regular_file(), mips += e.path().filename().string().find("_mip") != std::string::npos;
        const fs::path level4 = root / "dump4" / gx::pack_mip_name(id_i8_pack, 1, 16, 16, 4);
        check(files == 5 && mips == 4 && host::load_png(level4, w, h, back, error) && w == 1 && h == 1,
              "packs: with its mip levels, a five-level texture dumped as five files, the last 1x1 (" + std::to_string(files) + ")");
    }
    // A pack's own mip level: drawn in place of the made one; a level of the wrong size is made.
    {
        gx::set_texture_pack_options(false, false);
        const fs::path dir = root / "load_mips";
        fs::create_directories(dir, ec);
        std::vector<uint8_t> white(16 * 16 * 4, 255), red(8 * 8 * 4), odd(5 * 5 * 4, 9);
        for (size_t i = 0; i < red.size(); i += 4) red[i] = 220, red[i + 1] = 0, red[i + 2] = 0, red[i + 3] = 255;
        check(host::save_png(dir / gx::pack_name(id_i8_pack, 1, 16, 16), 16, 16, white.data(), error) &&
                  host::save_png(dir / gx::pack_mip_name(id_i8_pack, 1, 16, 16, 1), 8, 8, red.data(), error) &&
                  host::save_png(dir / gx::pack_mip_name(id_i8_pack, 1, 16, 16, 2), 5, 5, odd.data(), error),
              "packs: a replacement with two levels of its own written");
        gx::set_texture_packs(dir, {});
        end_frame();
        map_i8();
        gx::texture_for(bp, 0, frame, w, h);
        end_frame();
        map_i8();
        t = texture(gx::texture_for(bp, 0, frame, w, h));
        const size_t one = 16 * 16 * 4, two = one + 8 * 8 * 4;
        check(t && t->width == 16 && t->levels == 5 && t->rgba.size() > two + 4 && t->rgba[0] == 255 && t->rgba[one] == 220 && t->rgba[one + 1] == 0 &&
                  t->rgba[two] == 220 && t->rgba[two + 1] == 0,
              "packs: level 1 is the pack's own, level 2 (5x5, not 4x4) made from that one");
    }
    // A file for any palette ($), read ahead (texture_preload): drawn under either palette from the
    // first decode, without waiting a frame.
    {
        gx::set_texture_pack_options(false, true);
        const fs::path dir = root / "load_any";
        fs::create_directories(dir, ec);
        const gx::PackId c4_now = gx::pack_id(8, 8, 8, 1, rt::guest_ptr(0x80000000u | kC4), 32, rt::guest_ptr(0x80000000u | kPalB), 32, 2);
        char name[80];
        std::snprintf(name, sizeof name, "%016llx_C4_8x8_$.png", static_cast<unsigned long long>(c4_now.texture));
        std::vector<uint8_t> teal(16 * 16 * 4);
        for (size_t i = 0; i < teal.size(); i += 4) teal[i] = 0, teal[i + 1] = 128, teal[i + 2] = 128, teal[i + 3] = 255;
        check(host::save_png(dir / name, 16, 16, teal.data(), error), "packs: a replacement for any palette written");
        gx::set_texture_packs(dir, {});
        end_frame();
        map_c4(0x40200);
        const gx::Texture* under_b = texture(gx::texture_for(bp, 0, frame, w, h));
        const bool b_ok = under_b && under_b->width == 16 && under_b->rgba[1] == 128;
        map_c4(0x40000);
        const gx::Texture* under_a = texture(gx::texture_for(bp, 0, frame, w, h));
        check(b_ok && under_a && under_a->width == 16 && under_a->rgba[1] == 128,
              "packs: a file for any palette drawn under both palettes, read ahead: at the first decode");
        gx::set_texture_pack_options(false, false);
        gx::set_texture_packs({}, {});
        end_frame();
    }

    // A replacement that isn't a PNG: said in the log, and the game's own texture drawn, not a stop.
    fs::create_directories(root / "load_bad", ec);
    {
        std::FILE* bad = std::fopen((root / "load_bad" / gx::pack_name(id_i8_pack, 1, 16, 16)).string().c_str(), "wb");
        if (bad) std::fputs("not a PNG", bad), std::fclose(bad);
    }
    gx::set_texture_packs(root / "load_bad", {});
    end_frame();
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);
    end_frame();  // (its file tried and failed)
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 16 && t->levels == 5 && std::equal(original.begin(), original.end(), t->rgba.begin()),
          "packs: a file that can't be read leaves the original");

    // Packs off: the original again.
    gx::set_texture_packs({}, {});
    end_frame();
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 16 && t->levels == 5 && std::equal(original.begin(), original.end(), t->rgba.begin()), "packs: off, the original again");

    // The cache's bound (texture.hpp): a palette changed every frame (a fade) makes a texture each
    // time. Small ones, six a frame: no more than kCacheEntries kept; large ones, one a frame: no
    // more than kCacheBytes; the one just drawn is still cached.
    {
        constexpr uint32_t kTex = 0x00400000, kPal = 0x00500000, kTmem = 0x60000;
        std::map<int32_t, size_t> live;  // made and not released: id -> bytes
        const auto churn = [&](uint32_t size, unsigned frames, unsigned per_frame) {
            for (uint32_t i = 0; i < size * size; ++i) rt::guest_ptr(0x80000000u | kTex)[i] = uint8_t(i * 7);
            bp[0x80] = 0, bp[0x84] = 0;
            bp[0x88] = (size - 1) | (size - 1) << 10 | 9u << 20, bp[0x94] = kTex >> 5, bp[0x98] = (kTmem >> 9) | 2u << 10;  // C8
            int32_t last = -1;
            for (unsigned f = 0, n = 0; f < frames; ++f) {
                for (unsigned k = 0; k < per_frame; ++k, ++n) {
                    uint8_t* pal = rt::guest_ptr(0x80000000u | kPal);
                    for (uint32_t e = 0; e < 512; e += 2) pal[e] = uint8_t(n >> 8), pal[e + 1] = uint8_t(n);
                    gx::load_tlut(kPal, kTmem, 512);
                    last = gx::texture_for(bp, 0, frame, w, h);
                }
                for (const gx::Texture& x : frame.textures) live[x.id] = x.rgba.size();
                for (int32_t id : frame.released) live.erase(id);
                frame.clear();
                gx::textures_end_frame(frame);
                for (int32_t id : frame.released) live.erase(id);
                frame.clear();
            }
            const int32_t again = gx::texture_for(bp, 0, frame, w, h);
            check(again == last && frame.textures.empty(), "cache: the texture drawn last is still cached");
            return live.size();
        };
        const size_t small = churn(8, 500, 6);
        check(small <= gx::kCacheEntries, "cache: 3000 palettes in 500 frames keep " + std::to_string(small) + " textures");
        live.clear();
        churn(1024, 200, 1);
        size_t kept = 0;
        for (const auto& [id, size] : live) kept += size;
        check(kept <= gx::kCacheBytes, "cache: 200 large textures in 200 frames keep " + std::to_string(kept >> 20) + " MB");
        frame.clear();
    }
    fs::remove_all(root, ec);
    std::puts(g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}

// The recorder keeps what it copied of the BP registers until each is written again: on going from one Gx to
// another, all of the other's are. (The TEV's colours, 0xE0 to 0xE7, are two registers each: a test writes its own.)
void take_over(const Gx& g) {
    for (uint32_t reg = 0; reg < 256; ++reg)
        if (reg < 0xE0 || reg > 0xE7) gx::bp_written(reg, g.bp[reg], true);
    gx::state_changed();
}

// The console's command stream, as far as the tests below need it (AV-Flipper QilinRecomp's, which they come from): registers
// go to the recorder as Gx's do, and a primitive's bytes when the next command shows that it is whole.
struct Stream {
    Gx gx;
    std::vector<uint8_t> b;  // a primitive so far: its opcode, two bytes of count, the vertices
    void u8(uint8_t v) { flush(), b.push_back(v); }  // (only ever a primitive's opcode)
    void u16(uint32_t v) { b.push_back(uint8_t(v >> 8)), b.push_back(uint8_t(v)); }
    void u32(uint32_t v) { put_be32(b, v); }
    void bp(uint32_t reg, uint32_t v) {
        flush();
        const uint32_t before = gx.bp[reg];
        gx.BP(reg, v & 0xFFFFFFu);
        if (reg == 0x43 && ((before ^ v) & 7u)) gx::record_pixel_format(before & 7u, v & 7u);
        if (reg == 0x52) gx::record_copy(gx.regs(), v);
    }
    void cp(uint32_t reg, uint32_t v) { flush(), gx.CP(reg, v); }
    void xf(uint32_t address, std::initializer_list<uint32_t> words) {
        flush();
        for (uint32_t w : words) gx.XF(address++, w);
    }
    void xff(uint32_t address, std::initializer_list<float> words) {
        flush();
        for (float w : words) gx.XFf(address++, w);
    }
    // The viewport and scissor of a w x h rectangle at (x, y), with an orthographic projection over it in pixels.
    void port(float x, float y, float w, float h) {
        xff(0x101A, {w / 2, -h / 2, 16777215.0f, 342.0f + x + w / 2, 342.0f + y + h / 2, 16777215.0f});
        xff(0x1020, {2.0f / w, -1.0f, 2.0f / -h, 1.0f, -1.0f, -1.0f});
        xf(0x1026, {1});
        bp(0x20, (342u + uint32_t(y)) | ((342u + uint32_t(x)) << 12));
        bp(0x21, (342u + uint32_t(y + h) - 1) | ((342u + uint32_t(x + w) - 1) << 12));
        bp(0x59, (342u >> 1) | ((342u >> 1) << 10));
    }
    // Gx::setup's state, as commands.
    void setup() {
        bp(0x00, 1u << 4);
        port(0, 0, 640, 528);
        xff(0x0000, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});            // position matrix 0: identity
        xff(30 * 4, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});            // texture matrix 30: identity
        cp(0x30, 30u << 6), cp(0x40, 0);
        xf(0x1009, {1}), xf(0x100E, {1}), xf(0x1010, {1}), xf(0x103F, {0});
        bp(0x28, 0);
        bp(0xC0, 10u | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
        bp(0xC1, (5u << 4) | (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19));
        for (uint32_t s = 0; s < 4; ++s) bp(0xF6 + 2 * s, 0 | (1u << 2)), bp(0xF7 + 2 * s, 2 | (3u << 2));
        bp(0xF3, (7u << 16) | (7u << 19));
        bp(0x40, 1u | (3u << 1) | (1u << 4));
        bp(0x41, 1u << 3);
        bp(0x43, 0);
        bp(0x53, 0x595000), bp(0x54, 0x15);
        bp(0x22, 6u | (6u << 8));
    }
    // Texture map 0 on stage 0 from texture coordinate 0, colour = texture x rasterised.
    void texture(uint32_t address, uint32_t w, uint32_t h, uint32_t format) {
        bp(0x80, 0), bp(0x84, 0);
        bp(0x88, (w - 1) | ((h - 1) << 10) | (format << 20));
        bp(0x94, address >> 5);
        bp(0x30, w - 1), bp(0x31, h - 1);
        xf(0x103F, {1}), xf(0x1040, {5u << 7});
        bp(0x28, 1u << 6);
        bp(0xC0, 15u | (8u << 4) | (10u << 8) | (15u << 12) | (1u << 19));   // a 0, b texc, c rasc, d 0
    }
    // The copy of the w x h EFB to the frame buffer, clearing: the frame's end.
    void end_frame(uint32_t w = 640, uint32_t h = 528) {
        bp(0x4F, 0), bp(0x50, 0), bp(0x51, 0xFFFFFF);
        bp(0x49, 0), bp(0x4A, (w - 1) | ((h - 1) << 10));
        bp(0x4B, kXfb >> 5), bp(0x4D, w / 16), bp(0x4E, 256);
        bp(0x52, (1u << 14) | (1u << 11));
    }
    void flush() {
        if (!b.empty()) gx::record_primitive(gx.regs(), b[0], b.data() + 3, uint32_t(b[1] << 8 | b[2]));
        b.clear();
    }
    void send() { flush(); }
};

void stream_format(Stream& st, bool tex) {
    st.cp(0x50, (1u << 9) | (1u << 13)), st.cp(0x60, tex ? 1u : 0u);
    st.cp(0x70, 1u | (4u << 1) | (5u << 14) | (1u << 21) | (4u << 22));
}
void stream_quad(Stream& st, float x0, float y0, float x1, float y1, float z, uint32_t rgba, bool tex = false, float s1 = 1, float t1 = 1) {
    stream_format(st, tex);
    st.u8(0x80), st.u16(4);
    const float xy[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, uv[4][2] = {{0, 0}, {s1, 0}, {s1, t1}, {0, t1}};
    for (int i = 0; i < 4; ++i) {
        st.u32(f2u(xy[i][0])), st.u32(f2u(xy[i][1])), st.u32(f2u(z)), st.u32(rgba);
        if (tex) st.u32(f2u(uv[i][0])), st.u32(f2u(uv[i][1]));
    }
}
// Every scenario starts from setup()'s state, whatever the one before left.
void stream_begin(Stream& st) {
    gx::state_changed();
    st.setup();
    st.xf(0x103F, {0});
    st.bp(0xF4, 0), st.bp(0xF5, 0), st.bp(0x42, 0);
}

// The card refuses the test's own submission once, as Windows does while other programs fill it: the picture read is
// the one drawn, not what the memory held.
PFN_vkQueueSubmit g_submit = nullptr;
PFN_vkQueueSubmit2 g_submit2 = nullptr;
int g_refuse_submits = 0;
void reading_refused(Target& t, Stream& st) {
    for (const uint32_t color : {0xFF0000FFu, 0x00FF00FFu}) {
        stream_begin(st);
        stream_quad(st, 0, 0, 640, 528, -0.5f, color);
        st.end_frame();
        st.send();
        if (color == 0xFF0000FFu) t.shown();
    }
    while (auto f = gx::next_frame(0)) t.renderer.render(*f), gx::recycle_frame(std::move(f));
    g_submit = vkQueueSubmit, g_submit2 = vkQueueSubmit2, g_refuse_submits = 1;
    vkQueueSubmit = [](VkQueue q, uint32_t n, const VkSubmitInfo* si, VkFence f) { return g_refuse_submits-- > 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : g_submit(q, n, si, f); };
    vkQueueSubmit2 = [](VkQueue q, uint32_t n, const VkSubmitInfo2* si, VkFence f) { return g_refuse_submits-- > 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : g_submit2(q, n, si, f); };
    const auto px = t.read(t.renderer.xfb(kXfb));
    vkQueueSubmit = g_submit, vkQueueSubmit2 = g_submit2;
    check(near(at(px, 320, 240), 0, 255, 0), "a picture read while the card refuses work is the one drawn: " + rgb(at(px, 320, 240)));
}
uint8_t* guest(uint32_t physical) { return rt::guest_ptr(0x80000000u | physical); }

// The recorder alone: the viewport, scissor and depth range it gives a draw for registers written
// here, and the lights in its state. Coordinates in the registers are 342 more than the pixel's,
// the box offset (342 + offset) / 2 (libogc's GX_SetViewport, GX_SetScissor, GX_SetScissorBoxOffset).
void recorded_places(Target& t, Stream& st) {
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    constexpr float kFar = 16777215.0f, kOne = 16777215.0f / 16777216.0f;
    struct Case {
        const char* what;
        float half_w, half_h, range, mid_x, mid_y, far_z;
        uint32_t x0, y0, x1, y1;        // the scissor's first and last pixels, as registers
        uint32_t box_x, box_y;          // its offset's fields
        float viewport[6];
        int32_t scissor[4];
    };
    const Case cases[] = {
        {"the whole screen", 320, -240, kFar, 662, 582, kFar, 342, 342, 981, 821, 171, 171, {0, 0, 640, 480, kOne, 0}, {0, 0, 640, 480}},
        {"a part, scissor smaller than the viewport", 50, -40, kFar, 492, 422, kFar, 452, 392, 461, 411, 171, 171, {100, 40, 100, 80, kOne, 0}, {110, 50, 10, 20}},
        // A size turned over covers the same pixels.
        {"negative sizes", -50, 40, kFar, 492, 422, kFar, 342, 342, 981, 869, 171, 171, {100, 40, 100, 80, kOne, 0}, {0, 0, 640, 528}},
        {"a scissor past the picture on every side", 320, -264, kFar, 662, 606, kFar, 332, 322, 1041, 941, 171, 171, {0, 0, 640, 528, kOne, 0}, {0, 0, 640, 528}},
        {"a scissor whose last pixel is before its first", 320, -264, kFar, 662, 606, kFar, 400, 342, 399, 869, 171, 171, {0, 0, 640, 528, kOne, 0}, {0, 0, 0, 0}},
        {"a scissor off the picture", 320, -264, kFar, 662, 606, kFar, 342, 870, 981, 900, 171, 171, {0, 0, 640, 528, kOne, 0}, {0, 0, 0, 0}},
        // An offset of 100, 60: fields 221 and 201. Both move back by it.
        {"a box offset", 50, -40, kFar, 492, 422, kFar, 442, 402, 541, 481, 221, 201, {0, -20, 100, 80, kOne, 0}, {0, 0, 100, 80}},
        // 0 to 99 less 974 is -974, and 1024 on 50.
        {"a box a repeat away", 50, -264, kFar, 50, 606, kFar, 0, 342, 99, 869, 487, 171, {50, 0, 100, 528, kOne, 0}, {50, 0, 100, 528}},
        // 1536 pixels from 0 show twice: 0 to 639, and from 1024 on 0 to 511. The viewport says which.
        {"a box that shows twice, the viewport in the second", 50, -264, kFar, 1074, 606, kFar, 0, 342, 1535, 869, 0, 171, {0, 0, 100, 528, kOne, 0}, {0, 0, 512, 528}},
        {"a box that shows twice, the viewport in the first", 50, -264, kFar, 60, 606, kFar, 0, 342, 1535, 869, 0, 171, {10, 0, 100, 528, kOne, 0}, {0, 0, 640, 528}},
        {"a box that shows twice, the viewport in neither: the longer", 50, -264, kFar, 750, 606, kFar, 0, 342, 1535, 869, 0, 171, {700, 0, 100, 528, kOne, 0}, {0, 0, 640, 528}},
        // Depth: 12582912 is three quarters of 2^24, less a half a quarter. Near comes first.
        {"part of the depth", 320, -264, 8388608, 662, 606, 12582912, 342, 342, 981, 869, 171, 171, {0, 0, 640, 528, 0.75f, 0.25f}, {0, 0, 640, 528}},
        {"no depth at all", 320, -264, 0, 662, 606, 0, 342, 342, 981, 869, 171, 171, {0, 0, 640, 528, 0, 0}, {0, 0, 640, 528}},
        {"a range nearer than 0", 320, -264, 12582912, 662, 606, 8388608, 342, 342, 981, 869, 171, 171, {0, 0, 640, 528, kOne, 0}, {0, 0, 640, 528}},
        {"a range past the farthest", 320, -264, 8388608, 662, 606, 16777216, 342, 342, 981, 869, 171, 171, {0, 0, 640, 528, kOne, 0}, {0, 0, 640, 528}},
        {"a range turned round", 320, -264, -8388608, 662, 606, 4194304, 342, 342, 981, 869, 171, 171, {0, 0, 640, 528, 0, kOne}, {0, 0, 640, 528}},
        {"a range that's no number", 320, -264, nan, 662, 606, kFar, 342, 342, 981, 869, 171, 171, {0, 0, 640, 528, kOne, 0}, {0, 0, 640, 528}},
        {"a size that's no number: the scissor stands", nan, -264, kFar, 662, 606, kFar, 342, 342, 981, 869, 171, 171, {nan, 0, nan, 528, kOne, 0}, {0, 0, 640, 528}},
    };
    stream_begin(st);
    for (const Case& c : cases) {
        st.xff(0x101A, {c.half_w, c.half_h, c.range, c.mid_x, c.mid_y, c.far_z});
        st.bp(0x20, c.y0 | (c.x0 << 12)), st.bp(0x21, c.y1 | (c.x1 << 12)), st.bp(0x59, c.box_x | (c.box_y << 10));
        stream_quad(st, 0, 0, 8, 8, -0.5f, 0xFFFFFFFFu);
    }
    // Lights 0 to 3; the words not named are left as numbers that would show if they were taken.
    st.port(0, 0, 640, 528);
    const auto light = [&](uint32_t n, uint32_t rgba, std::initializer_list<float> rest) {
        st.xff(0x0600 + 16 * n, {9e9f, 9e9f, 9e9f}), st.xf(0x0603 + 16 * n, {rgba}), st.xff(0x0604 + 16 * n, rest);
    };
    light(0, 0x10203040u, {1, 2, 3, 4, 5, 6, 7, 8, 9, 3, 0, -4});
    light(1, 0xFF00FF00u, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    light(2, 0, {0, 0, 0, 0, 0, 0.25f, 0, 0, 0, inf, 1, 0});
    light(7, 0, {0, 0, 0, 0, 0, 1e-12f, 0, 0, 0, 1e30f, 0, 0});  // (its square is past a float's)
    stream_quad(st, 0, 0, 8, 8, -0.5f, 0xFFFFFFFFu);
    st.end_frame(), st.send();
    std::vector<std::unique_ptr<gx::Frame>> frames;
    while (auto f = gx::next_frame(0)) frames.push_back(std::move(f));
    if (frames.size() != 1 || frames[0]->draws.size() != std::size(cases) + 1)
        return check(false, "recorded places: a frame of " + std::to_string(std::size(cases) + 1) + " draws (" +
                                std::to_string(frames.empty() ? 0 : frames[0]->draws.size()) + ")");
    const gx::Frame& f = *frames[0];
    size_t right = 0;
    for (size_t i = 0; i < std::size(cases); ++i) {
        const Case& c = cases[i];
        const gx::Draw& d = f.draws[i];
        bool same = std::memcmp(d.scissor, c.scissor, sizeof d.scissor) == 0;
        for (int k = 0; k < 6; ++k) same = same && (std::isnan(c.viewport[k]) ? std::isnan(d.viewport[k]) : d.viewport[k] == c.viewport[k]);
        right += same;
        if (same) continue;
        std::string got;
        for (float v : d.viewport) got += " " + std::to_string(v);
        got += " |";
        for (int32_t v : d.scissor) got += " " + std::to_string(v);
        check(false, std::string("recorded places: ") + c.what + ":" + got);
    }
    check(right == std::size(cases), "viewports and scissors as recorded: " + std::to_string(right) + " of " + std::to_string(std::size(cases)));

    const gx::State s = f.states[f.draws.back().state];
    const auto is = [](const float* v, std::initializer_list<float> want) { return std::equal(want.begin(), want.end(), v); };
    const auto& a = s.lights[0];
    check(is(a.color, {16, 32, 48, 64}) && is(a.cosatt, {1, 2, 3}) && is(a.distatt, {4, 5, 6}) && is(a.pos, {7, 8, 9}) && is(a.dir, {0.6f, 0, -0.8f}),
          "a light's words, its direction at length one");
    const auto &none = s.lights[1], &odd = s.lights[2], &far_off = s.lights[7];
    check(is(none.color, {255, 0, 255, 0}) && is(none.dir, {0, 0, 0}) && none.distatt[0] > 0 && 1.0f / 255 / none.distatt[0] > 100000.0f && none.distatt[0] * none.distatt[0] > 0 && none.distatt[1] == 0 && none.distatt[2] == 0,
          "a light of zeros has no direction, and a small constant distance coefficient");
    check(is(odd.distatt, {0, 0, 0.25f}) && is(odd.dir, {0, 0, 0}), "one distance coefficient is enough; an infinite direction is none");
    check(is(far_off.distatt, {0, 0, 1e-12f}) && is(far_off.dir, {1, 0, 0}), "a tiny distance coefficient is kept as it is; a direction of 1e30 is one");
    // Drawn too, all in the last one's place: what a frame makes, later ones count on.
    for (gx::Draw& d : frames[0]->draws) d = frames[0]->draws.back();
    t.renderer.render(*frames[0]);
    gx::recycle_frame(std::move(frames[0]));
}

// The swap tables on the rasterised colour and on a texture's, and the konstants: a whole one added
// in the second stage, one component of one, and one of the fixed fractions.
void konst_and_swap(Target& t, Stream& st) {
    constexpr uint32_t kTex = 0x009F8000u;
    for (uint32_t i = 0; i < 16; ++i) guest(kTex)[2 * i] = 0xC3, guest(kTex)[2 * i + 1] = 0x26;  // RGB565: 198, 101, 49
    constexpr uint32_t kPass = (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19), kPassAlpha = (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19);
    stream_begin(st);
    st.bp(0xF8, 2u), st.bp(0xF9, 1u | (3u << 2));                           // table 1: blue, red, green, alpha
    st.bp(0xE2, 0x800000u | 10u | (255u << 12)), st.bp(0xE3, 0x800000u | 30u | (20u << 12));  // K1: 10, 20, 30
    st.bp(0xF6, (1u << 2) | (13u << 14));                                   // stage 1's konstant: K1
    st.bp(0x00, (1u << 4) | (1u << 10));                                    // two stages
    st.bp(0xC0, 10u | kPass), st.bp(0xC1, (5u << 4) | kPassAlpha | 1u);     // the rasterised colour through table 1
    st.bp(0xC2, 0u | (15u << 4) | (15u << 8) | (14u << 12) | (1u << 19)), st.bp(0xC3, kPassAlpha);  // plus the konstant
    stream_quad(st, 0, 0, 100, 100, -0.1f, 0xC86432FFu);                    // 200, 100, 50
    st.bp(0x00, 1u << 4);
    st.bp(0xC0, 14u | kPass), st.bp(0xC1, (5u << 4) | kPassAlpha);
    st.bp(0xF6, (1u << 2) | (21u << 4));                                    // K1's green
    stream_quad(st, 100, 0, 200, 100, -0.1f, 0xFFFFFFFFu);
    st.bp(0xF6, (1u << 2) | (2u << 4));                                     // three quarters
    stream_quad(st, 200, 0, 300, 100, -0.1f, 0xFFFFFFFFu);
    st.bp(0xF6, 1u << 2);
    st.texture(kTex, 4, 4, 4);
    st.bp(0xC0, 8u | kPass), st.bp(0xC1, (5u << 4) | kPassAlpha | (1u << 2));  // the texture through table 1
    stream_quad(st, 300, 0, 400, 100, -0.1f, 0xFFFFFFFFu, true);
    st.end_frame();
    st.send();
    const auto px = t.shown();
    const uint8_t *added = at(px, 50, 50), *component = at(px, 150, 50), *fraction = at(px, 250, 50), *texture = at(px, 350, 50);
    check(near(added, 60, 220, 130, 1), "a swapped rasterised colour plus a konstant in the second stage (60,220,130): " + rgb(added));
    check(near(component, 20, 20, 20, 1) && near(fraction, 191, 191, 191, 1), "one component of a konstant, and a fraction: " + rgb(component) + " | " + rgb(fraction));
    check(near(texture, 49, 198, 101, 1), "a texture through a swap table (49,198,101): " + rgb(texture));
}

// ---- the graphics chip's arithmetic, case by case
//
// Many small tiles a picture, each one flat colour whose value is worked out by hand from the chip's
// documentation (the working is beside it), not from the shaders. A tile's name says what it is.
// "Observed", "as this renderer has it": no published source has it.
struct Tiles {
    static constexpr int kSize = 40, kAcross = 640 / kSize;
    Target& t;
    Stream& st;
    struct Want {
        std::string what;
        int r, g, b, tolerance;
    };
    std::vector<Want> wants;
    Tiles(Target& target, Stream& stream) : t(target), st(stream) { stream_begin(st); }
    float x() const { return float(int(wants.size()) % kAcross * kSize); }
    float y() const { return float(int(wants.size()) / kAcross * kSize); }
    void want(std::string what, int r, int g, int b, int tolerance = 0) { wants.push_back({std::move(what), r, g, b, tolerance}); }
    // The next tile, one colour and one texture coordinate all over it. `normal`: three floats, or nine
    // with a tangent and a binormal (`normals` of them).
    void tile(uint32_t rgba = 0xFFFFFFFFu, bool tex = false, float s = 0, float v = 0, const float* normal = nullptr, int normals = 0, float z = -0.1f) {
        st.cp(0x50, (1u << 9) | (normal ? 1u << 11 : 0u) | (1u << 13)), st.cp(0x60, tex ? 1u : 0u);
        st.cp(0x70, 1u | (4u << 1) | (normals == 9 ? 1u << 9 : 0u) | (4u << 10) | (5u << 14) | (1u << 21) | (4u << 22));
        st.u8(0x80), st.u16(4);
        const float x0 = x(), y0 = y(), n = float(kSize), xy[4][2] = {{x0, y0}, {x0 + n, y0}, {x0 + n, y0 + n}, {x0, y0 + n}};
        for (const auto& p : xy) {
            st.u32(f2u(p[0])), st.u32(f2u(p[1])), st.u32(f2u(z));
            for (int i = 0; i < normals; ++i) st.u32(f2u(normal[i]));
            st.u32(rgba);
            if (tex) st.u32(f2u(s)), st.u32(f2u(v));
        }
    }
    void finish(const char* group) {
        st.end_frame();
        st.send();
        const auto px = t.shown();
        int wrong = 0;
        for (size_t i = 0; i < wants.size(); ++i) {
            const Want& w = wants[i];
            const int cx = int(i) % kAcross * kSize + kSize / 2, cy = int(i) / kAcross * kSize + kSize / 2;
            const uint8_t* p = at(px, cx, cy);
            if (near(p, w.r, w.g, w.b, w.tolerance)) continue;
            ++wrong;
            check(false, std::string(group) + ": " + w.what + ": " + rgb(p) + ", not " + std::to_string(w.r) + "," + std::to_string(w.g) + "," + std::to_string(w.b));
        }
        check(wrong == 0, std::string(group) + ": " + std::to_string(wants.size() - size_t(wrong)) + " of " + std::to_string(wants.size()) + " cases");
        stream_begin(st);
        wants.clear();
    }
};

// The lights: XF's colour channels (US 6,639,595; YAGCD 0x100A-0x1011 and 0x0600). A material of 255
// under light l shows (255 (l + (l > 127))) / 256: 80 gives 79, 200 gives 200.
void lighting(Target& t, Stream& st) {
    constexpr uint32_t kLit = 2, kVertex = 1, kAmbientVertex = 0x40, kSigned = 1u << 7, kClamped = 2u << 7, kSpecular = 1u << 9, kSpot = 3u << 9;
    const auto on = [](uint32_t light) { return light < 4 ? 4u << light : 0x80u << light; };
    const float up[3] = {0, 0, 1}, down[3] = {0, 0, -1};
    Tiles c(t, st);
    st.xff(0x0400, {1, 0, 0, 0, 1, 0, 0, 0, 1});  // normal matrix 0
    const auto light = [&](uint32_t n, uint32_t rgba, float x, float y, float z, std::initializer_list<float> cosine = {1, 0, 0},
                           std::initializer_list<float> distance = {1, 0, 0}, std::initializer_list<float> direction = {0, 0, 1}) {
        st.xf(0x0603 + 16 * n, {rgba});
        st.xff(0x0604 + 16 * n, cosine), st.xff(0x0607 + 16 * n, distance), st.xff(0x060A + 16 * n, {x, y, z}), st.xff(0x060D + 16 * n, direction);
    };
    // Straight above the tile's middle by 10: 30 from each corner (20, 20, 10), at a cosine of 1/3 to the vertical.
    const auto above = [&](uint32_t n, uint32_t rgba, std::initializer_list<float> cosine = {1, 0, 0}, std::initializer_list<float> distance = {1, 0, 0}) {
        light(n, rgba, c.x() + 20, c.y() + 20, 9.9f, cosine, distance);
    };
    const auto channel = [&](uint32_t control, uint32_t ambient, uint32_t material = 0xFFFFFFFFu) {
        st.xf(0x100E, {control}), st.xf(0x100A, {ambient}), st.xf(0x100C, {material});
    };
    const auto tile = [&](const char* what, const float* normal, int r, int g, int b, uint32_t rgba = 0xFFFFFFFFu) {
        c.tile(rgba, false, 0, 0, normal, normal ? 3 : 0), c.want(what, r, g, b, 1);
    };

    channel(0, 0, 0x40506070u);
    tile("no lighting: the material's register", up, 0x40, 0x50, 0x60);
    channel(kLit, 0x6496C8FFu, 0xFF8040FFu);  // 255 x 100 / 256, 128 x 151 / 256, 64 x 201 / 256
    tile("ambient light alone", up, 99, 75, 50);
    light(0, 0x643219FFu, 0, 0, 1000);
    channel(kLit | on(0), 0x0A0A0AFFu);  // 110, 60, 35
    tile("a light with no diffuse function adds its colour", down, 109, 59, 34);
    above(0, 0xF0783CFFu);  // a third: 80, 40, 20
    channel(kLit | on(0) | kSigned, 0);
    tile("signed diffuse, facing", up, 79, 39, 19);
    above(0, 0xF0783CFFu);  // 100 less them: 20, 60, 80
    channel(kLit | on(0) | kSigned, 0x646464FFu);
    tile("signed diffuse, turned away: light is taken off", down, 19, 59, 79);
    above(0, 0xF0783CFFu);
    channel(kLit | on(0) | kClamped, 0x646464FFu);
    tile("clamped diffuse, turned away: nothing", down, 99, 99, 99);
    above(0, 0xF0783CFFu);
    channel(kLit | on(0) | kClamped, 0x646464FFu);  // 180, 140, 120
    tile("clamped diffuse, facing", up, 180, 140, 119);
    light(0, 0xC8C8C8FFu, 0, 0, 1e6f), light(5, 0xC8C8C8FFu, 0, 0, 1e6f), light(7, 0xC8C8C8FFu, 0, 0, -1e6f);
    channel(kLit | on(0) | on(5) | on(7) | kSigned, 0);  // 200 + 200 - 200 (clamped light by light: 55)
    tile("two lights and one that takes away, clamped at the end", up, 200, 200, 200);
    channel(kLit | on(0) | on(5) | kSigned, 0);
    tile("two lights past white", up, 255, 255, 255);
    // Spot: the cosine to the light's direction is a third, the distance 30.
    above(0, 0xC8C8C8FFu, {0, 0, 9}, {1, 0.1f, 0});  // 9 / 9 over 1 + 3: 50
    channel(kLit | on(0) | kSpot, 0);
    tile("spot: an angle's square, and distance", up, 49, 49, 49);
    above(0, 0xC8C8C8FFu, {0.5f, 0.75f, 0}, {0, 0, 1.0f / 450.0f});  // 0.75 over 2: 75
    tile("spot: an angle, and distance squared", up, 74, 74, 74);
    above(0, 0xF0F0F0FFu, {1, 0, 0}, {0.5f, 0, 0});  // a third of 240, doubled: 160
    channel(kLit | on(0) | kSpot | kClamped, 0);
    tile("spot with a diffuse function", up, 160, 160, 160);
    above(0, 0xC8C8C8FFu, {-1, 0, 0}, {1, 0, 0});
    channel(kLit | on(0) | kSpot, 0x202020FFu);
    tile("spot: outside the cone nothing, not less", up, 31, 31, 31);
    // Specular: the half-angle's cosine is 0.8, in both polynomials.
    light(0, 0xC8C8C8FFu, 0, 0, 1e6f, {0, 0, 1}, {0, 2, 0}, {0, 0.6f, 0.8f});  // 0.64 / 1.6: 80
    channel(kLit | on(0) | kSpecular, 0);
    tile("specular", up, 79, 79, 79);
    light(0, 0xC8C8C8FFu, 0, 0, 1e6f, {0.25f, 1, 0}, {1, 0, 0}, {0, 0.6f, 0.8f});  // turned away the cosine is 0: a0 over k0, 50
    tile("specular, turned away", down, 49, 49, 49);
    light(0, 0xC8C8C8FFu, 0, 0, 1e6f, {0, 0, 1}, {0, 2, 0}, {0, 0.6f, 0.8f});  // k at length one is 0, 1, 0: 0.64 / 0.8, 160
    channel(kLit | on(0) | kSpecular | kClamped, 0);
    tile("specular with a diffuse function (as this renderer has it: no source)", up, 160, 160, 160);

    channel(kLit | kVertex, 0x646464FFu);  // half the light's 100 of 200: 200 x 100 / 256
    tile("the vertex's colour as material", up, 78, 39, 19, 0xC86432FFu);
    channel(kLit | kAmbientVertex, 0);
    tile("the vertex's colour as ambient", up, 200, 99, 49, 0xC86432FFu);
    // Alpha, shown as grey, has a control of its own.
    st.bp(0xC0, 11u | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
    light(0, 0x000000C8u, 0, 0, 1e6f);
    channel(kLit | on(0) | kSigned, 0, 0xFFFFFFFFu), st.xf(0x1010, {kVertex});
    tile("alpha from the vertex, colour lit", up, 0x81, 0x81, 0x81, 0xFFFFFF81u);
    st.xf(0x1010, {kLit | on(0) | kSigned});
    tile("alpha lit by the light's alpha", up, 200, 200, 200);
    st.xf(0x1010, {kLit}), st.xf(0x100A, {0x00000050u});
    tile("alpha lit by its ambient alone", up, 79, 79, 79);
    st.bp(0xC0, 10u | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
    channel(kVertex, 0), st.xf(0x1010, {1}), st.xf(0x1009, {0});
    tile("no colour channels: black", up, 0, 0, 0);
    st.xf(0x1009, {1}), st.xf(0x100F, {0}), st.xf(0x100D, {0xFFFFFFFFu});
    st.bp(0x28, 1u << 7);
    tile("one colour channel: the second is black", up, 0, 0, 0);
    st.xf(0x1009, {2});
    tile("two colour channels", up, 255, 255, 255);
    st.xf(0x1009, {1});
    c.finish("lighting");
}

constexpr uint32_t combiner_bits(uint32_t bias, uint32_t minus, uint32_t scale, uint32_t clamped, uint32_t to = 0) {
    return bias << 16 | minus << 18 | clamped << 19 | scale << 20 | to << 22;
}
// A TEV register's four components; `konst`: a constant's.
void tev_register(Stream& st, uint32_t n, int r, int g, int b, int a, bool konst = false) {
    const uint32_t k = konst ? 0x800000u : 0u;
    st.bp(0xE0 + 2 * n, k | (uint32_t(r) & 0x7FFu) | (uint32_t(a) & 0x7FFu) << 12);
    st.bp(0xE1 + 2 * n, k | (uint32_t(b) & 0x7FFu) | (uint32_t(g) & 0x7FFu) << 12);
}

// The TEV's sums (US 7,034,828): (d + bias +- lerp(a, b, c)) x scale, in whole numbers.
void tev_sums(Target& t, Stream& st) {
    constexpr uint32_t kZero = 15u << 4 | 15u << 8 | 15u << 12, kZeroAlpha = 7u << 7 | 7u << 10 | 7u << 13, kClamp = 1u << 19;
    // a, b, c, d from C0, C1, C2, PREV; and what is to come out. In 256ths the lerp is 256 a + (b - a) c', c' one more
    // than c from 128 up; the sum of a scale of one, two or four rounds it with 128 (127 to take it off), a half's not at all.
    struct Case { int a, b, c, d; uint32_t bias, minus, scale; int want; const char* what; };
    static constexpr Case kCases[] = {
        {0, 1, 128, 0, 0, 0, 0, 1, "129/256 rounds up"},
        {0, 1, 127, 0, 0, 0, 0, 0, "127/256 rounds down"},
        {0, 2, 64, 0, 0, 0, 0, 1, "a half, added, rounds up"},
        {0, 2, 64, 10, 0, 1, 0, 10, "a half, taken off, rounds down"},
        {0, 1, 128, 10, 0, 1, 0, 9, "129/256 taken off"},
        {100, 200, 128, 0, 0, 0, 0, 150, "halfway"},              // 25600 + 12900 = 38500, 150.4
        {100, 200, 255, 0, 0, 0, 0, 200, "c of 255 is all of b"},
        {200, 100, 0, 0, 0, 0, 0, 200, "c of 0 is all of a"},
        {255, 0, 64, 0, 0, 0, 0, 191, "downwards"},               // 65280 - 16320 = 48960, 191.25
        {0, 0, 0, 10, 1, 0, 0, 138, "bias of a half"},
        {0, 0, 0, 200, 2, 0, 0, 72, "bias of a half off"},
        {0, 0, 0, 200, 2, 0, 1, 144, "the bias is scaled too"},
        {0, 1, 128, 10, 0, 0, 1, 21, "twice: 258/256"},
        {0, 1, 64, 10, 0, 0, 1, 21, "twice: 128/256, up"},
        {0, 1, 64, 10, 0, 1, 1, 20, "twice: 128/256 off, down"},
        {0, 1, 128, 10, 0, 0, 2, 42, "four times: 516/256"},
        {0, 1, 160, 10, 0, 0, 2, 43, "four times: 644/256"},
        {0, 1, 160, 10, 0, 1, 2, 37, "four times: 644/256 off"},
        {0, 3, 128, 10, 0, 0, 3, 5, "half: 387/256 isn't rounded"},  // (10 + 1) / 2; rounded it would be 6
        {0, 3, 128, 10, 0, 1, 3, 4, "half: 387/256 off"},            // (10 - 1) / 2
        {200, 200, 0, 55, 0, 0, 3, 127, "half of 255"},
        {200, 200, 0, 100, 0, 0, 0, 255, "over white is white"},
        {200, 200, 0, 100, 0, 1, 0, 0, "under black is black"},
        {-1, -1, 0, 0, 0, 0, 0, 255, "a of -1 is 255"},
        {256, 256, 0, 7, 0, 0, 0, 7, "a of 256 is 0"},
        {0, 100, 511, 0, 0, 0, 0, 100, "c of 511 is 255"},
        {50, 50, 0, -20, 0, 0, 0, 30, "d keeps its sign"},
        {50, 50, 0, 300, 0, 1, 0, 250, "d keeps what is over 255"},
    };
    Tiles c(t, st);
    for (const Case& k : kCases) {
        const uint32_t how = combiner_bits(k.bias, k.minus, k.scale, 1);
        tev_register(st, 0, k.d, k.d, k.d, k.d), tev_register(st, 1, k.a, k.a, k.a, k.a);
        tev_register(st, 2, k.b, k.b, k.b, k.b), tev_register(st, 3, k.c, k.c, k.c, k.c);
        st.bp(0xC0, 2u << 12 | 4u << 8 | 6u << 4 | 0u | how), st.bp(0xC1, kZeroAlpha | 7u << 4 | kClamp);
        st.bp(0x00, 1u << 4);
        c.tile(), c.want(std::string("colour, ") + k.what, k.want, k.want, k.want);
        // Alpha, through a second stage that shows it.
        st.bp(0xC0, kZero | 15u | kClamp), st.bp(0xC1, 1u << 13 | 2u << 10 | 3u << 7 | 0u << 4 | how);
        st.bp(0xC2, kZero | 1u | kClamp), st.bp(0xC3, kZeroAlpha | kClamp);
        st.bp(0x00, 1u << 4 | 1u << 10);
        c.tile(), c.want(std::string("alpha, ") + k.what, k.want, k.want, k.want);
    }
    c.finish("TEV sums");

    // Results left unclamped: eleven bits and a sign, read back whole as d and as a byte as a.
    // Each case is a row of stages: d is PREV, a (and so the lerp) as given, added or taken off.
    struct Step { uint32_t a; bool minus, clamped; };  // a: 2 C0, 12 one (255), 0 PREV, 15 zero
    struct Chain { const char* what; int prev, c0; std::vector<Step> steps; int want; bool d_zero_last; };
    const std::vector<Chain> chains = {
        {"-10 read as a is 246", 10, 20, {{2, true, false}, {0, false, true}}, 246, true},
        {"-10 read as d is under black", 10, 20, {{2, true, false}, {15, false, true}}, 0, false},
        {"-10 read as d, and 20", 10, 20, {{2, true, false}, {2, false, true}}, 10, false},
        {"400 read as a is 144", 200, 200, {{2, false, false}, {0, false, true}}, 144, true},
        {"400 read as d, less 255", 200, 200, {{2, false, false}, {12, true, true}}, 145, false},
        {"no higher than 1023", 1000, 20, {{12, false, false}, {12, true, false}, {12, true, false}, {12, true, false}, {2, true, true}}, 238, false},
        {"no lower than -1024", -1000, 20, {{12, true, false}, {12, false, false}, {12, false, false}, {12, false, false}, {12, false, false}, {2, false, true}}, 16, false},
        {"a last result of -10 is shown as its byte", 10, 20, {{2, true, false}}, 246, false},
        {"a last result of 400 is shown as its byte", 200, 200, {{2, false, false}}, 144, false},
    };
    for (const Chain& k : chains) {
        tev_register(st, 0, k.prev, k.prev, k.prev, k.prev), tev_register(st, 1, k.c0, k.c0, k.c0, k.c0);
        for (uint32_t i = 0; i < k.steps.size(); ++i) {
            const Step& s = k.steps[i];
            const uint32_t d = k.d_zero_last && i + 1 == k.steps.size() ? 15u : 0u;
            st.bp(0xC0 + 2 * i, s.a << 12 | s.a << 8 | 15u << 4 | d | combiner_bits(0, s.minus, 0, s.clamped)), st.bp(0xC1 + 2 * i, kZeroAlpha | kClamp);
        }
        st.bp(0x00, 1u << 4 | uint32_t(k.steps.size() - 1) << 10);
        c.tile(), c.want(k.what, k.want, k.want, k.want);
    }
    // The registers a stage writes, colour and alpha apart: C1's colour and C2's alpha, added up by the next.
    tev_register(st, 1, 10, 20, 30, 40);
    st.bp(0xC0, kZero | 2u | combiner_bits(0, 0, 0, 1, 2)), st.bp(0xC1, kZeroAlpha | 1u << 4 | combiner_bits(0, 0, 0, 1, 3));
    st.bp(0xC2, 7u << 12 | 7u << 8 | 15u << 4 | 4u | kClamp), st.bp(0xC3, kZeroAlpha | kClamp);
    st.bp(0x00, 1u << 4 | 1u << 10);
    c.tile(), c.want("results to C1 and to C2's alpha", 50, 60, 70);
    c.finish("TEV registers");
}

// Compare mode: d, and c where a is above (or equal to) b, by one byte, two, three, or each its own.
void tev_compares(Target& t, Stream& st) {
    constexpr uint32_t kZero = 15u << 4 | 15u << 8 | 15u << 12, kZeroAlpha = 7u << 7 | 7u << 10 | 7u << 13, kClamp = 1u << 19;
    struct Colors { int a[3], b[3]; };
    static constexpr Colors kColors[3] = {{{10, 20, 30}, {10, 21, 29}}, {{0, 22, 30}, {255, 21, 30}}, {{9, 8, 7}, {9, 8, 7}}};
    // Which components pass, red in bit 0. First: red equal, green below, blue above. Second: red below,
    // green above, blue equal, so as two bytes and as three a is above. Third: all equal.
    static constexpr int kPass[3][8] = {{0, 7, 0, 0, 7, 0, 4, 1}, {0, 0, 7, 0, 7, 0, 2, 4}, {0, 7, 0, 7, 0, 7, 0, 7}};
    static const char* const kNames[8] = {"red above", "red equal", "green and red above", "green and red equal", "all above", "all equal", "each above", "each equal"};
    Tiles c(t, st);
    tev_register(st, 0, 5, 5, 5, 5), tev_register(st, 3, 128, 128, 128, 128);  // d; c (which stays 128, not 129)
    for (int set = 0; set < 3; ++set) {
        const Colors& k = kColors[set];
        const bool alpha_above = set == 0, alpha_equal = set == 1;
        tev_register(st, 1, k.a[0], k.a[1], k.a[2], 50), tev_register(st, 2, k.b[0], k.b[1], k.b[2], alpha_above ? 40 : alpha_equal ? 50 : 60);
        for (uint32_t op = 0; op < 8; ++op) {
            const uint32_t how = combiner_bits(3, op & 1, op >> 1, 1);
            const std::string name = std::string(kNames[op]) + ", colours " + std::to_string(set + 1);
            const int pass = kPass[set][op];
            st.bp(0xC0, 2u << 12 | 4u << 8 | 6u << 4 | 0u | how), st.bp(0xC1, kZeroAlpha | 7u << 4 | kClamp);
            st.bp(0x00, 1u << 4);
            c.tile(), c.want("colour, " + name, pass & 1 ? 133 : 5, pass & 2 ? 133 : 5, pass & 4 ? 133 : 5);
            // Alpha compares the colours' a and b, but for the last two: its own.
            const bool passes = op == 6 ? alpha_above : op == 7 ? alpha_equal : pass != 0;
            st.bp(0xC0, 2u << 12 | 4u << 8 | 15u << 4 | 15u | kClamp), st.bp(0xC1, 1u << 13 | 2u << 10 | 3u << 7 | 0u << 4 | how);
            st.bp(0xC2, kZero | 1u | kClamp), st.bp(0xC3, kZeroAlpha | kClamp);
            st.bp(0x00, 1u << 4 | 1u << 10);
            c.tile(), c.want("alpha, " + name, passes ? 133 : 5, passes ? 133 : 5, passes ? 133 : 5);
        }
    }
    c.finish("TEV compares");
}

// One stage to sixteen, each adding ten and each reading a constant of its own choosing.
void stage_counts(Target& t, Stream& st) {
    Tiles c(t, st);
    for (uint32_t k = 0; k < 4; ++k) tev_register(st, k, int(k) + 9, int(k) + 9, int(k) + 9, 255, true);  // K0-K3: 9 to 12
    for (uint32_t i = 0; i < 8; ++i) {  // stage n's constant: K(n mod 4), whole
        const uint32_t even = 12 + 2 * i % 4, odd = 12 + (2 * i + 1) % 4;
        st.bp(0xF6 + i, (i % 2 ? 2u | 3u << 2 : 0u | 1u << 2) | even << 4 | odd << 14);
    }
    int sum = 0;
    for (uint32_t n = 0; n < 16; ++n) {
        st.bp(0xC0 + 2 * n, 14u << 12 | 14u << 8 | 15u << 4 | (n ? 0u : 15u) | 1u << 19), st.bp(0xC1 + 2 * n, 7u << 4 | 7u << 7 | 7u << 10 | 7u << 13 | 1u << 19);
        st.bp(0x00, 1u << 4 | n << 10);
        sum += int(n % 4) + 9;
        c.tile(), c.want(std::to_string(n + 1) + " stages", sum, sum, sum);
    }
    c.finish("TEV stages");
}

// A 16x16 texture whose texel in column x of row y is 16 y + x.
constexpr uint32_t kNumbers = 0x009C0000u;
void numbered_texture(Stream& st) {
    for (uint32_t y = 0; y < 16; ++y)
        for (uint32_t x = 0; x < 16; ++x) guest(kNumbers)[(y / 4 * 2 + x / 8) * 32 + y % 4 * 8 + x % 8] = uint8_t(16 * y + x);
    st.texture(kNumbers, 16, 16, 1);
    st.bp(0xC0, 8u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19);
}
constexpr float texels(float n) { return n / 16.0f; }

// Texture coordinates made from the vertex (YAGCD 0x1040-0x1057). Each case ends on texel (5, 2), number 37, unless it says otherwise.
void texture_coordinates(Target& t, Stream& st) {
    Tiles c(t, st);
    numbered_texture(st);
    const auto rows = [&](std::initializer_list<float> twelve) { st.xff(30 * 4, twelve); };
    const auto identity = [&] { rows({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}); };
    const auto tile = [&](const char* what, float s, float v, int want = 37) { c.tile(0xFFFFFFFFu, true, texels(s), texels(v)), c.want(what, want, want, want); };
    constexpr uint32_t kThree = 2, kABC = 4, kUv0 = 5u << 7;
    tile("two rows", 5.5f, 2.5f);
    rows({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 2});
    tile("two rows leave the third alone", 5.5f, 2.5f);
    st.xf(0x1040, {kThree | kUv0});
    tile("three rows: divided by q", 11, 5);
    rows({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0});
    tile("no q: halved, not divided", 11, 5);
    st.bp(0x80, 1u | 1u << 2);  // repeat
    tile("no q: halved, and no further than one", 43, 5, 32);  // 21.5 texels would be column 5; 16 is column 0
    st.bp(0x80, 0);
    rows({0, 0, texels(5.5f), 0, 0, 0, texels(2.5f), 0, 0, 0, 1, 0});
    st.xf(0x1040, {kABC | kUv0});
    tile("a texture coordinate's third component is one", 1, 1);
    st.xf(0x1040, {kABC | 0u << 7});  // z is -0.1
    rows({0, 0, texels(-55), 0, 0, 0, texels(-25), 0, 0, 0, 1, 0});
    tile("from the position", 0, 0);
    st.xf(0x1040, {0u << 7});
    rows({0, 0, texels(5.5f), 0, 0, 0, texels(2.5f), 0, 0, 0, 1, 0});
    tile("from the position's first two components", 0, 0);
    st.xf(0x1040, {kABC | 8u << 7});  // texture coordinate 3, which the vertex hasn't: (0, 0, 1, 1)
    rows({9, 9, texels(5), texels(0.5f), 9, 9, texels(2), texels(0.5f), 0, 0, 1, 0});
    tile("from an attribute the vertex hasn't", 3, 3);
    st.xf(0x1040, {kABC | 1u << 7});
    rows({texels(5.5f), 0, 0, 0, 0, texels(2.5f), 0, 0, 0, 0, 1, 0});
    const float ones[3] = {1, 1, 1};
    c.tile(0xFFFFFFFFu, true, 0, 0, ones, 3), c.want("from the normal, as the vertex has it", 37, 37, 37);
    identity();

    // Transformed twice.
    st.xf(0x1040, {kUv0}), st.xf(0x1012, {1}), st.xf(0x1050, {61});
    st.xff(0x0500 + 61 * 4, {0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0});
    tile("a second matrix: s and t changed over", 2.5f, 5.5f);
    st.xff(0x0500 + 61 * 4, {0, 0, texels(5), texels(0.5f), 0, 0, texels(2), texels(0.5f), 0, 0, 0, 1});
    tile("a second matrix has q and one to work with", 1, 1);
    rows({3 * 16, 0, 0, 0, 0, 4 * 16, 0, 0, 0, 0, 0, 0});  // from (1, 1) texels: (3, 4, 0), at length one (0.6, 0.8, 0)
    st.xf(0x1040, {kThree | kUv0}), st.xf(0x1050, {61u | 0x100u});
    st.xff(0x0500 + 61 * 4, {texels(5.5f) / 0.6f, 0, 0, 0, 0, texels(2.5f) / 0.8f, 0, 0, 0, 0, 0, 1});
    tile("made unit length before the second matrix", 1, 1);
    st.xf(0x1012, {0});
    identity();

    // From the colours: 88/255 is 5.5 texels, 40/255 2.5.
    st.xf(0x1040, {2u << 4});
    c.tile(0x582863FFu, true, 0, 0), c.want("from colour 0's red and green", 37, 37, 37);
    st.xf(0x1040, {3u << 4}), st.xf(0x100F, {0}), st.xf(0x100D, {0x582863FFu});
    tile("from colour 1, of one channel", 0, 0);

    // Emboss: coordinate 1 is coordinate 0 moved along tangent and binormal by the light's direction, (0.6, 0.8, 0) here.
    st.xf(0x103F, {2}), st.xf(0x1040, {kUv0, 1u << 4 | 0u << 12 | 3u << 15});
    st.bp(0x32, 15), st.bp(0x33, 15), st.bp(0x28, 1u << 6 | 1u << 3);
    st.xff(0x0400, {1, 0, 0, 0, 1, 0, 0, 0, 1});
    st.xff(0x060A + 16 * 3, {6e6f, 8e6f, 0});
    const float nbt[9] = {0, 0, 1, texels(5), 0, 0, 0, texels(2.5f), 0};  // 5 x 0.6 is 3 texels, 2.5 x 0.8 is 2
    c.tile(0xFFFFFFFFu, true, texels(2.5f), texels(0.5f), nbt, 9), c.want("emboss", 37, 37, 37);
    c.finish("texture coordinates");
}

// Indirect textures (US 7,002,591): the texel of map 1 (alpha, blue and green are s, t and u) moves the
// coordinate stage 0 samples the numbered texture at. A matrix element of 512 is a half.
void indirect_cases(Target& t, Stream& st) {
    constexpr uint32_t kMoves = 0x009C2000u;
    uint32_t textures = 0;
    Tiles c(t, st);
    numbered_texture(st);
    st.bp(0x00, 1u | 1u << 4 | 1u << 16), st.bp(0x27, 1u), st.bp(0x25, 0);
    st.bp(0x81, 0), st.bp(0x85, 0), st.bp(0x89, 3u | 3u << 10 | 6u << 20);  // map 1: RGBA8, 4x4
    const auto moves = [&](uint32_t s, uint32_t tt, uint32_t u) {
        const uint32_t where = kMoves + 64 * textures++;
        for (uint32_t i = 0; i < 16; ++i) guest(where)[2 * i] = uint8_t(s), guest(where)[2 * i + 1] = 0, guest(where)[32 + 2 * i] = uint8_t(u), guest(where)[33 + 2 * i] = uint8_t(tt);
        st.bp(0x95, where >> 5);
    };
    // Matrix 0: its two rows and the stored scale (17 more than the exponent).
    const auto matrix = [&](std::initializer_list<int> six, uint32_t scale) {
        const int* m = six.begin();
        for (uint32_t k = 0; k < 3; ++k) st.bp(0x06 + k, (uint32_t(m[k]) & 0x7FFu) | (uint32_t(m[3 + k]) & 0x7FFu) << 11 | (scale >> (2 * k) & 3u) << 22);
    };
    const auto tile = [&](const std::string& what, uint32_t word, float s, float v, int want = 37) {
        st.bp(0x10, word), c.tile(0xFFFFFFFFu, true, texels(s), texels(v)), c.want(what, want, want, want);
    };
    constexpr uint32_t kMatrix0 = 1u << 9, kBiasS = 1u << 4, kBiasT = 2u << 4;
    // A half, times 1/8 (the seven bits of fraction, less the matrix's ten), times 2: 128, a texel.
    matrix({512, 0, 0, 0, 512, 0}, 18);
    moves(3, 1, 200), tile("8-bit offsets", kMatrix0, 2.5f, 1.5f);
    tile("no matrix, no offset", 1u << 7, 5.5f, 2.5f);
    moves(131, 129, 0), tile("8-bit offsets less 128", kMatrix0 | kBiasS | kBiasT, 2.5f, 1.5f);
    moves(2 << 3 | 7, 1 << 3 | 7, 0), tile("5-bit offsets, s one more", 1u << 2 | kMatrix0 | kBiasS, 2.5f, 1.5f);
    moves(2 << 4 | 15, 1 << 4 | 15, 0), tile("4-bit offsets, s one more", 2u << 2 | kMatrix0 | kBiasS, 2.5f, 1.5f);
    moves(2 << 5 | 31, 1 << 5 | 31, 0), tile("3-bit offsets, s one more", 3u << 2 | kMatrix0 | kBiasS, 2.5f, 1.5f);
    matrix({0, 0, 512, 512, 0, 0}, 18);
    moves(1, 9, 3), tile("s from u, t from s", kMatrix0, 2.5f, 1.5f);
    matrix({-512, 0, 0, 0, 512, 0}, 18);
    moves(3, 1, 0), tile("a negative element", kMatrix0, 8.5f, 1.5f);
    matrix({512, 0, 0, 0, 512, 0}, 16);
    moves(12, 4, 0), tile("a smaller scale", kMatrix0, 2.5f, 1.5f);
    matrix({32, 0, 0, 0, 32, 0}, 22);  // 1/32, times 32: a texel
    moves(3, 1, 0), tile("a larger scale", kMatrix0, 2.5f, 1.5f);
    // The matrices made of the coordinate: it, times an offset's 256ths. 2.5 and 1.5 times 1.5 are 3.75 and 2.25.
    matrix({0, 0, 0, 0, 0, 0}, 17);
    moves(128, 0, 0), tile("the S matrix", kMatrix0 | 1u << 11, 2.5f, 1.5f, 35);
    moves(0, 128, 0), tile("the T matrix", kMatrix0 | 2u << 11, 2.5f, 1.5f, 35);
    // The direct coordinate's wrap, where the sampler would clamp.
    for (uint32_t mode = 1; mode <= 5; ++mode) {
        const float size = float(512 >> mode);
        tile("s wrapped at " + std::to_string(512 >> mode), mode << 13, size + 5.5f, 2.5f);
        tile("t wrapped at " + std::to_string(512 >> mode), mode << 16, 5.5f, size + 2.5f);
    }
    matrix({512, 0, 0, 0, 512, 0}, 18);
    moves(5, 2, 0), tile("the direct coordinate dropped", kMatrix0 | 6u << 13 | 6u << 16, 9.5f, 9.5f);
    // The lookup's own coordinate, halved: texel (5, 1) of the numbers, 21, where unhalved it is (10, 2), 42.
    // Offsets of 21/16 texel from 10.5 and 2.5: 11.8 and 3.8.
    st.bp(0x27, 0), st.bp(0x25, 0x11), matrix({64, 0, 0, 0, 64, 0}, 17);
    tile("the lookup's coordinate halved", kMatrix0, 10.5f, 2.5f, 3 * 16 + 11);
    // Two lookups, the second (map 2) used.
    st.bp(0x25, 0), st.bp(0x27, 1u | 2u << 6), st.bp(0x00, 1u | 1u << 4 | 2u << 16), matrix({512, 0, 0, 0, 512, 0}, 18);
    moves(3, 1, 0), st.bp(0x82, 0), st.bp(0x86, 0), st.bp(0x8A, 3u | 3u << 10 | 6u << 20), st.bp(0x96, (kMoves + 64 * (textures - 1)) >> 5);
    moves(9, 9, 9), tile("the second lookup", 1u | kMatrix0, 2.5f, 1.5f);
    tile("a lookup that isn't there moves nothing", 2u | kMatrix0, 5.5f, 2.5f);
    // Bump alpha, as a stage's rasterised colour, and with its top bits repeated below.
    st.bp(0x27, 1u);
    struct Bump { uint32_t format, byte; int plain, whole; };
    for (const Bump& b : {Bump{0, 0xFF, 0xF8, 0xFF}, Bump{1, 0x05, 0xA0, 0xA5}, Bump{2, 0x3A, 0xA0, 0xA5}, Bump{3, 0xF5, 0xA8, 0xAD}}) {
        st.bp(0xC0, 10u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19);
        moves(b.byte, 0, 0), st.bp(0x28, 1u << 6 | 5u << 7), tile("bump alpha of format " + std::to_string(b.format), b.format << 2 | 1u << 7, 0, 0, b.plain);
        st.bp(0x28, 1u << 6 | 6u << 7), tile("bump alpha, normalised, of format " + std::to_string(b.format), b.format << 2 | 1u << 7, 0, 0, b.whole);
    }
    moves(0, 0x80, 0), st.bp(0x28, 1u << 6 | 5u << 7), tile("bump alpha from t", 2u << 7, 0, 0, 0x80);
    moves(0, 0, 0x40), tile("bump alpha from u", 3u << 7, 0, 0, 0x40);
    // A second stage that adds the first's coordinate to its own: twice (2.75, 1.25), and with its own dropped, once.
    st.bp(0x28, 1u << 6 | 1u << 18), st.bp(0x00, 1u | 1u << 4 | 1u << 10);
    st.bp(0xC2, 8u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19), st.bp(0xC3, 7u << 4 | 7u << 7 | 7u << 10 | 7u << 13 | 1u << 19);
    st.bp(0x11, 1u << 20), tile("the stage before's coordinate added", 0, 2.75f, 1.25f);
    st.bp(0x11, 1u << 20 | 6u << 13 | 6u << 16), tile("the stage before's coordinate alone", 0, 5.5f, 2.5f);
    st.bp(0x10, 0), st.bp(0x11, 0), st.bp(0x00, 1u << 4);
    c.finish("indirect textures");
}

// Fog (US 6,580,430) in perspective: A / (B - z), z shifted, less C. Here z is a half, halved again: 1/4 over 3/4 - 1/4
// is a half, less 1/8: 3/8. Then the five curves of 3/8, and red mixed with blue in 256ths.
void fog_curves(Target& t, Stream& st) {
    Tiles c(t, st);
    const auto top20 = [](float v) { return f2u(v) >> 12; };
    st.bp(0xEE, top20(0.25f)), st.bp(0xEF, 0xC00000), st.bp(0xF0, 1), st.bp(0xF2, 0x0000FF);
    struct Curve { uint32_t kind; int part; const char* what; };
    static constexpr Curve kCurves[] = {{0, 0, "none"}, {2, 96, "linear"}, {4, 224, "exponential"},  // 1 - 2^-3
                                        {5, 139, "exponential squared"},                                // 1 - 2^-1.125 = 0.5415
                                        {6, 8, "backward exponential"},                                 // 2^-5
                                        {7, 29, "backward exponential squared"}};                       // 2^-3.125 = 0.1146
    for (const Curve& k : kCurves) {
        st.bp(0xF1, top20(0.125f) | k.kind << 21);
        c.tile(0xFF0000FFu, false, 0, 0, nullptr, 0, -0.5f), c.want(std::string("perspective, ") + k.what, 255 * (256 - k.part) / 256, 0, 255 * k.part / 256, 1);
    }
    st.bp(0xEF, 0x800000), st.bp(0xF0, 0), st.bp(0xEE, top20(1.0f)), st.bp(0xF1, 2u << 21);
    c.tile(0xFF0000FFu, false, 0, 0, nullptr, 0, -0.9f), c.want("past B: below nothing, so none", 255, 0, 0, 1);
    st.bp(0xF1, 0);
    c.finish("fog");
}

// Z textures (US 6,664,958): the depth a green tile writes, by whether a red one at a half then hides it.
void ztexture_cases(Target& t, Stream& st) {
    constexpr uint32_t kI8 = 0x009C4000u, kIA8 = 0x009C4040u, kColor = 0x009C4080u;
    Tiles c(t, st);
    std::memset(guest(kI8), 0x10, 32);
    for (uint32_t i = 0; i < 16; ++i) {
        guest(kIA8)[2 * i] = 0x01, guest(kIA8)[2 * i + 1] = 0xFF;                              // alpha 1, intensity FF: 01FF
        guest(kColor)[2 * i] = 0xFF, guest(kColor)[2 * i + 1] = 0x7F, guest(kColor)[32 + 2 * i] = 0x80, guest(kColor)[33 + 2 * i] = 0x90;  // 7F8090
    }
    struct Case { const char* what; uint32_t texture, format, kind, how, bias; float z; bool nearer; };
    static constexpr Case kCases[] = {
        {"8 bits in place of the depth", kI8, 1, 0, 2, 0x7FFFE0, -0.9f, true},          // 7FFFF0
        {"8 bits in place, behind", kI8, 1, 0, 2, 0x800000, -0.1f, false},              // 800010
        {"8 bits added to the depth", kI8, 1, 0, 1, 0x300000, -0.25f, true},            // 700010
        {"8 bits added, behind", kI8, 1, 0, 1, 0x500000, -0.25f, false},                // 900010 (in place: 500010)
        {"a sum past 24 bits starts again", kI8, 1, 0, 1, 0xF00000, -0.25f, true},      // 300010
        {"16 bits: alpha is the high byte", kIA8, 3, 1, 2, 0x7FFD00, -0.9f, true},      // 7FFEFF (the other way 80FC01)
        {"24 bits: red is the high byte", kColor, 6, 2, 2, 0, -0.9f, true},             // 7F8090
        {"24 bits, behind", kColor, 6, 2, 2, 0x010000, -0.1f, false},                   // 808090
    };
    for (const Case& k : kCases) {
        st.texture(k.texture, k.format == 1 ? 8 : 4, 4, k.format);
        st.bp(0xC0, 10u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19);
        st.bp(0xF4, k.bias), st.bp(0xF5, k.kind | k.how << 2);
        c.tile(0x00FF00FFu, true, 0.5f, 0.5f, nullptr, 0, k.z);
        st.bp(0xF5, 0), st.xf(0x103F, {0}), st.bp(0x28, 0);
        c.tile(0xFF0000FFu, false, 0, 0, nullptr, 0, -0.5f);
        c.want(k.what, k.nearer ? 0 : 255, k.nearer ? 255 : 0, 0);
    }
    c.finish("Z textures");
}

// What becomes of the TEV's result: an alpha of one, six bits a channel, the dither.
void pixel_output(Target& t, Stream& st) {
    {
        Tiles c(t, st);
        const auto added = [&](uint32_t alpha, int want, const char* what) {
            st.bp(0x41, 1u << 3), c.tile(0x646464FFu);
            st.bp(0x41, 1u | 1u << 3 | 1u << 5 | 4u << 8);  // the source by its alpha, added
            c.tile(0xFFFFFF00u | alpha), c.want(what, want, want, want);
            st.bp(0x41, 1u << 3);
        };
        added(0, 100, "an alpha of 0 adds nothing");
        added(1, 100, "an alpha of 1 adds nothing (as this renderer has it: no source)");
        added(2, 102, "an alpha of 2 adds two");
        c.finish("alpha to the blend");
    }
    {
        Tiles c(t, st);
        st.bp(0x43, 1);
        c.tile(0x818181FFu), c.want("129 at six bits", 130, 130, 130, 1);  // 32/63, stored in eight bits
        c.tile(0x7F0304FFu), c.want("127, 3 and 4 at six bits", 125, 0, 4, 1);
        c.tile(0xFFFFFFFFu), c.want("white at six bits", 255, 255, 255);
        // Dithered: 122 less its top two bits' 1, with 0, 2, 3 and 1 added by the pixel: only 124 is a step up, at
        // even columns of odd lines.
        st.bp(0x41, 1u << 2 | 1u << 3);
        stream_quad(st, 0, 480, 640, 528, -0.1f, 0x7A7A7AFFu);
        st.end_frame(), st.send();
        const auto px = t.shown();
        bool ok = true;
        for (int y = 500; y < 504; ++y)
            for (int x = 300; x < 304; ++x) ok = ok && (at(px, x, y)[0] >= 124) == (x % 2 == 0 && y % 2 == 1);
        check(ok, "the dither's four pixels: " + rgb(at(px, 300, 500)) + " | " + rgb(at(px, 301, 500)) + " | " + rgb(at(px, 300, 501)) + " | " + rgb(at(px, 301, 501)));
        for (size_t i = 0; i < c.wants.size(); ++i)
            check(near(at(px, int(i) * Tiles::kSize + 20, 20), c.wants[i].r, c.wants[i].g, c.wants[i].b, c.wants[i].tolerance), c.wants[i].what + ": " + rgb(at(px, int(i) * Tiles::kSize + 20, 20)));
        stream_begin(st);
        st.bp(0x43, 0), st.bp(0x41, 1u << 3);
    }
}

// The alpha test by sample at 2x and 8x too: along the test's edge the pixels take as many values
// between as there are samples to a pixel, no more, and elsewhere none.
void cover_counts(Target& t, Gx& g) {
    const unsigned before = t.renderer.msaa();
    for (const unsigned n : {2u, 8u}) {
        t.renderer.set_msaa(n);
        if (t.renderer.msaa() != n) continue;  // (the device hasn't it)
        g.BP(0xF3, 128u | (4u << 16) | (7u << 19));
        draw(g, 0x80, {{100, 200, -0.5f, 255, 255, 255, 0}, {600, 200, -0.5f, 255, 255, 255, 40}, {600, 220, -0.5f, 255, 255, 255, 255},
                       {100, 220, -0.5f, 255, 255, 255, 215}});
        g.BP(0xF3, (7u << 16) | (7u << 19));
        const auto px = t.finish(g);
        int mixed = 0, odd = 0;
        for (int y = 201; y < 219; ++y)
            for (int x = 110; x < 590; ++x) {
                const int v = at(px, x, y)[0];
                mixed += v > 0 && v < 255;
                const double samples = v * double(n) / 255.0;
                odd += std::abs(samples - std::round(samples)) > 0.05 * n / 8.0 + 0.02;
            }
        check(mixed >= 100 && mixed <= 1500 && odd == 0, "the alpha test by sample at " + std::to_string(n) + "x: " + std::to_string(mixed) + " pixels mixed, " +
                                                             std::to_string(odd) + " of them by no whole number of samples");
    }
    t.renderer.set_msaa(before);
}

// A cut-out whose alpha rises steeply to 255 under a test of "greater than 79 and at most 255", as games
// write a one-sided test. The second half can't fail, alpha having eight bits; but a sample's alpha is
// reckoned from the pixel's and its slope, and may come out past 255. Every pixel at 255 has all its samples: beside
// one at 0 the least of them is at 255 - 255 x 7/16 = 143. So it is white, not grey.
void steep_cutout(Target& t, Gx& g) {
    const unsigned before = t.renderer.msaa();
    for (const unsigned n : {2u, 4u, 8u}) {
        t.renderer.set_msaa(n);
        if (t.renderer.msaa() != n) continue;  // (the device hasn't it)
        g.BP(0xF3, 0x1CFF4Fu);
        g.BP(0xC1, (5u << 4) | (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19) | (2u << 20));  // four times the vertices' alpha, limited
        // Eight pixels long, the vertices' alpha rising by 10 to 31 a pixel; rightwards from even and odd columns, then downwards.
        constexpr int kLong = 8, kWide = 20;
        const auto step = [](int i) { return 10 + 3 * i; };
        const auto across = [](int i) { return 100 + 50 * i + (i & 1); };
        const auto down = [](int i) { return 300 + (i & 1); };
        for (int i = 0; i < 8; ++i) {
            const uint8_t top = uint8_t(step(i) * kLong);
            const float x = float(across(i)), y = float(down(i));
            draw(g, 0x80, {{x, 200, -0.5f, 255, 255, 255, 0}, {x + kLong, 200, -0.5f, 255, 255, 255, top}, {x + kLong, 200 + kWide, -0.5f, 255, 255, 255, top},
                           {x, 200 + kWide, -0.5f, 255, 255, 255, 0}});
            draw(g, 0x80, {{x, y, -0.5f, 255, 255, 255, 0}, {x + kWide, y, -0.5f, 255, 255, 255, 0}, {x + kWide, y + kLong, -0.5f, 255, 255, 255, top},
                           {x, y + kLong, -0.5f, 255, 255, 255, top}});
        }
        g.BP(0xF3, (7u << 16) | (7u << 19));
        g.color_from(10, 5);
        const auto px = t.finish(g);
        int full = 0, lost = 0;
        for (int i = 0; i < 8; ++i)
            for (int k = 0; k < kLong - 1; ++k) {  // (not the last: the console's sample, 1/12 on, leaves an 8x one outside the edge)
                if (4 * step(i) * (2 * k + 1) / 2 < 255 + 4) continue;  // (the pixel's middle is short of 255, or nearly)
                for (int w = 1; w < kWide - 1; ++w)
                    for (const uint8_t* p : {at(px, across(i) + k, 200 + w), at(px, across(i) + w, down(i) + k)}) ++full, lost += p[0] != 255;
            }
        check(full > 0 && lost == 0, "a steep cut-out tested \"at most 255\" loses no sample at " + std::to_string(n) + "x: " + std::to_string(lost) + " of " +
                                         std::to_string(full) + " pixels lack some");
    }
    t.renderer.set_msaa(before);
}

// Constant alpha (BP 0x42) with every kind of blending, over a depth that hides the draw on the right: the colour
// blends by the TEV's alpha, and the EFB's alpha is the constant where the draw is seen, there alone. Colours are in
// red; then green is added by the EFB's alpha, which shows it (six bits: 90 is 89). `exact` false: a device without
// dual-source blending, where a blend by the source's alpha keeps that alpha (64 is 65).
void constant_alpha_ways(Target& t, Gx& g, bool exact, const char* how) {
    constexpr uint32_t kOn = 1u << 3 | 1u << 4;  // colour and alpha written
    struct Way {
        const char* name;
        uint32_t blend;
        int red;
        bool by_source;
    };
    constexpr Way kWays[] = {{"no blending", 0, 100, false},
                             {"added", 1u | 1u << 5 | 1u << 8, 150, false},
                             {"by the source's alpha", 1u | 5u << 5 | 4u << 8, 62, true},
                             {"by both alphas", 1u | 7u << 5 | 4u << 8, 45, true},
                             {"subtracted", 1u | 1u << 11, 0, false}};
    const auto rect = [&](float x0, float x1, float z, uint8_t r, uint8_t gr, uint8_t a) {
        draw(g, 0x80, {{x0, 100, z, r, gr, 0, a}, {x1, 100, z, r, gr, 0, a}, {x1, 200, z, r, gr, 0, a}, {x0, 200, z, r, gr, 0, a}});
    };
    for (const Way& w : kWays) {
        g.BP(0x43, 1), g.BP(0x41, kOn);  // RGBA6_Z24
        rect(100, 300, -0.5f, 48, 0, 150), rect(200, 300, -0.1f, 48, 0, 150);
        g.BP(0x42, 1u << 8 | 90u), g.BP(0x41, kOn | w.blend);
        rect(100, 300, -0.3f, 100, 0, 64);
        g.BP(0x42, 0), g.BP(0x40, 0), g.BP(0x41, 1u | 1u << 3 | 1u << 5 | 6u << 8);  // by the EFB's alpha, added
        rect(100, 300, -0.3f, 0, 255, 255);
        g.BP(0x40, 1u | 3u << 1 | 1u << 4), g.BP(0x41, 1u << 3), g.BP(0x43, 0);
        const auto px = t.finish(g);
        const uint8_t *seen = at(px, 150, 150), *hidden = at(px, 250, 150);
        check(near(seen, w.red, exact || !w.by_source ? 89 : 65, 0, 5) && near(hidden, 48, 150, 0, 5),
              std::string("a constant alpha, ") + w.name + ", " + how + ": " + rgb(seen) + " | behind " + rgb(hidden));
    }
}

// Frames that end with nothing drawn or copied since the one before: the picture stays, and what comes after is drawn.
void nothing_drawn(Target& t, Gx& g) {
    quad(g, 100, 100, 200, 200, -0.5f, 10, 200, 30);
    const auto first = t.finish(g, false), second = t.finish(g, false), third = t.finish(g, true);
    check(near(at(first, 150, 150), 10, 200, 30) && first == second && second == third, "two frames in a row with nothing drawn keep the picture");
    quad(g, 100, 100, 200, 200, -0.5f, 200, 10, 30);
    const auto after = t.finish(g);
    check(near(at(after, 150, 150), 200, 10, 30) && near(at(after, 50, 150), 0, 0, 0), "and the next is drawn");
}

// A cut-out whose depth is tested, and written, before texturing (BP 0x43 bit 6).
void early_edge(Target& t, Gx& g) {
    const unsigned before = t.renderer.msaa();
    // The test's edge along a slope of alpha, on black: the same picture wherever Z is, smoothed with multisampling and
    // hard without. With red behind it, none shows through where Z came first: the dropped samples kept their depth.
    // (Hard with it too, so unlike, where Renderer::early_cover says no: Metal.)
    for (const unsigned samples : {1u, 2u, 4u, 8u}) {
        t.renderer.set_msaa(samples);
        if (t.renderer.msaa() != samples) continue;
        const auto edge = [&](bool early, bool behind) {
            g.BP(0x43, early ? 1u << 6 : 0u), g.BP(0xF3, 128u | (4u << 16) | (7u << 19));
            draw(g, 0x80, {{100, 200, -0.2f, 0, 255, 0, 0}, {600, 200, -0.2f, 0, 255, 0, 40}, {600, 220, -0.2f, 0, 255, 0, 255}, {100, 220, -0.2f, 0, 255, 0, 215}});
            g.BP(0x43, 0), g.BP(0xF3, (7u << 16) | (7u << 19));
            if (behind) quad(g, 100, 200, 600, 220, -0.5f, 255, 0, 0);
            return t.finish(g);
        };
        const auto late = edge(false, false), first = edge(true, false), over = edge(true, true);
        int mixed = 0, differ = 0, red = 0;
        for (int y = 201; y < 219; ++y)
            for (int x = 101; x < 599; ++x) {
                mixed += at(first, x, y)[1] > 0 && at(first, x, y)[1] < 255;
                differ += std::memcmp(at(late, x, y), at(first, x, y), 3) != 0;
                red += at(over, x, y)[0] > 0;
            }
        const bool smooth = samples > 1 && punchout::Renderer::early_cover();
        check((smooth ? mixed >= 100 && mixed <= 1500 : mixed <= (samples > 1 ? 10 : 0)) && (differ == 0 || (samples > 1 && !smooth)) && red == 0,
              "a cut-out's edge with Z before the TEV, " + std::to_string(samples) + "x: " + std::to_string(mixed) + " pixels mixed, " + std::to_string(differ) +
                  " unlike Z after it, " + std::to_string(red) + " with red from behind");
    }
    t.renderer.set_msaa(before);
}

// FSR 3's motion pass draws the scene's triangles over the scene's own depth, by another vertex shader:
// its positions must be gx.vert's to the last bit. Here gx.vert writes the depth of a few hundred
// overlapping triangles under matrices with no round numbers, and the motion pass must then find
// every pixel of them at exactly that depth ("equal", harder than the renderer's "less or equal").
// Last frame's states are the same first, so the scene stands still and the motion is zero wherever it
// drew; then their projection is moved by a tenth of the screen's half, and so is every pixel.
void motion_pass(host::Gpu& gpu) {
    constexpr uint32_t kSize = 512;
    const VkDevice dev = gpu.device;
    // The second of two states in each buffer; the first is left zero.
    constexpr uint32_t kState = 1, kVectors = 312;
    static_assert(sizeof(gx::State) == kVectors * 16);
    struct Push {
        uint32_t state = kState, has = 0, flags = 0;
        float scale = 1, point_size = 1, unused[7] = {};
    } push;
    static_assert(sizeof(Push) == 48);
    host::Buffer states = host::Buffer::host_visible(gpu, 2 * kVectors * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    host::Buffer before = host::Buffer::host_visible(gpu, 2 * kVectors * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::memset(states.mapped, 0, 2 * kVectors * 16);
    const auto put = [&](uint32_t vector, std::initializer_list<float> v) {
        std::memcpy(static_cast<uint8_t*>(states.mapped) + (kState * kVectors + vector) * 16, v.begin(), v.size() * 4);
    };
    put(14, {0.8137f, -0.5711f, 0.1093f, 0.3171f}), put(15, {0.5533f, 0.8019f, 0.2251f, -0.2113f});  // the position matrix
    put(16, {-0.2163f, -0.1229f, 0.9687f, -7.3177f});
    put(200, {1.7321f, 0, 0.0131f, 0}), put(201, {0, 1.7321f, -0.0177f, 0}), put(202, {0, 0, -0.0010011f, -0.100091f}), put(203, {0, 0, -1, 0});
    put(204, {0.000325f, -0.000325f, 1, 0});
    std::vector<gx::Vertex> vertices(3 * 300);
    uint32_t seed = 12345;
    const auto random = [&] { return seed = seed * 1664525u + 1013904223u, float(seed >> 8) / float(1 << 24); };
    for (gx::Vertex& v : vertices) {
        v = {};
        for (float& p : v.pos) p = random() * 7.0f - 3.5f;
        v.matrices[0] = 14;
    }
    host::Buffer vb = host::Buffer::host_visible(gpu, vertices.size() * sizeof(gx::Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    std::memcpy(vb.mapped, vertices.data(), vertices.size() * sizeof(gx::Vertex));
    host::Buffer out = host::Buffer::host_visible(gpu, kSize * kSize * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    host::Image color = host::Image::create(gpu, kSize, kSize, VK_FORMAT_R32G32_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    host::Image depth = host::Image::create(gpu, kSize, kSize, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);

    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1, dl.pBindings = &binding;
    VkDescriptorSetLayout set_layout;
    vkCreateDescriptorSetLayout(dev, &dl, nullptr, &set_layout);
    // The scene's layout, and the motion pass's as renderer.cpp's make_motion has it: the fragment shader's half
    // size, and of the vertex shader's only the state's number.
    const VkPushConstantRange range{stages, 0, sizeof(Push)}, ranges[2] = {{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8}, {VK_SHADER_STAGE_VERTEX_BIT, 16, 4}};
    const VkDescriptorSetLayout set_layouts[2] = {set_layout, set_layout};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1, pl.pSetLayouts = set_layouts, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &range;
    VkPipelineLayout layout, motion_layout;
    vkCreatePipelineLayout(dev, &pl, nullptr, &layout);
    pl.setLayoutCount = 2, pl.pushConstantRangeCount = 2, pl.pPushConstantRanges = ranges;
    vkCreatePipelineLayout(dev, &pl, nullptr, &motion_layout);
    const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 2, dp.poolSizeCount = 1, dp.pPoolSizes = &pool_size;
    VkDescriptorPool sets;
    vkCreateDescriptorPool(dev, &dp, nullptr, &sets);
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = sets, da.descriptorSetCount = 2, da.pSetLayouts = set_layouts;
    VkDescriptorSet set[2];
    vkAllocateDescriptorSets(dev, &da, set);
    for (int i = 0; i < 2; ++i) {
        const VkDescriptorBufferInfo info{(i ? before : states).buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set[i], write.descriptorCount = 1, write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, write.pBufferInfo = &info;
        vkUpdateDescriptorSets(dev, 1, &write, 0, nullptr);
    }

    const auto module = [&](const uint32_t* code, size_t bytes) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = bytes, ci.pCode = code;
        VkShaderModule m;
        vkCreateShaderModule(dev, &ci, nullptr, &m);
        return m;
    };
    size_t fs_bytes = 0;
    const uint32_t* const fs_code = host::fsr3::object_motion_shader(&fs_bytes);
    const VkShaderModule scene_vs = module(kGxVert, sizeof kGxVert), motion_vs = module(kFsr3MotionVert, sizeof kFsr3MotionVert), motion_fs = module(fs_code, fs_bytes);
    // Two pipelines: gx.vert for the depth alone, and the motion pass, at an equal depth.
    const auto pipeline = [&](bool motion) {
        const VkPipelineShaderStageCreateInfo ss[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, motion ? motion_vs : scene_vs, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, motion_fs, "main", nullptr}};
        const VkVertexInputBindingDescription bind{0, sizeof(gx::Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        std::vector<VkVertexInputAttributeDescription> attrs = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, pos)},
                                                                {14, 0, VK_FORMAT_R32G32B32_UINT, offsetof(gx::Vertex, matrices)}};
        if (!motion) {  // (what else gx.vert reads)
            for (uint32_t i = 1; i < 4; ++i) attrs.push_back({i, 0, VK_FORMAT_R32G32B32_SFLOAT, uint32_t(offsetof(gx::Vertex, normal)) + 12 * (i - 1)});
            for (uint32_t i = 0; i < 2; ++i) attrs.push_back({4 + i, 0, VK_FORMAT_R8G8B8A8_UNORM, uint32_t(offsetof(gx::Vertex, color0)) + 4 * i});
            for (uint32_t i = 0; i < 8; ++i) attrs.push_back({6 + i, 0, VK_FORMAT_R32G32_SFLOAT, uint32_t(offsetof(gx::Vertex, uv)) + 8 * i});
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vi.vertexBindingDescriptionCount = 1, vi.pVertexBindingDescriptions = &bind;
        vi.vertexAttributeDescriptionCount = uint32_t(attrs.size()), vi.pVertexAttributeDescriptions = attrs.data();
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        const VkViewport viewport{0, 0, float(kSize), float(kSize), 0, 1};
        const VkRect2D scissor{{0, 0}, {kSize, kSize}};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1, vp.pViewports = &viewport, vp.pScissors = &scissor;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE, ds.depthWriteEnable = !motion, ds.depthCompareOp = motion ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask = motion ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT : 0u;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1, cb.pAttachments = &blend;
        VkPipelineRenderingCreateInfo rc{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rc.colorAttachmentCount = 1, rc.pColorAttachmentFormats = &color.format, rc.depthAttachmentFormat = depth.format;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.pNext = &rc, ci.stageCount = motion ? 2 : 1, ci.pStages = ss, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vp;
        ci.pRasterizationState = &rs, ci.pMultisampleState = &ms, ci.pDepthStencilState = &ds, ci.pColorBlendState = &cb, ci.layout = motion ? motion_layout : layout;
        VkPipeline p = VK_NULL_HANDLE;
        vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
        return p;
    };
    const VkPipeline scene_pipeline = pipeline(false), motion_pipeline = pipeline(true);

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = gpu.family;
    VkCommandPool pool;
    vkCreateCommandPool(dev, &pci, nullptr, &pool);
    for (const bool shifted : {false, true}) {
        std::memcpy(before.mapped, states.mapped, 2 * kVectors * 16);
        reinterpret_cast<float*>(static_cast<uint8_t*>(before.mapped) + (kState * kVectors + 200) * 16)[2] -= shifted ? 0.1f : 0.0f;  // w is -z
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
        VkCommandBuffer cmd;
        vkAllocateCommandBuffers(dev, &cai, &cmd);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmd, &bi);
        host::transition(cmd, color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        host::transition(cmd, depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, za{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = color.view, ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        ca.clearValue.color.float32[0] = ca.clearValue.color.float32[1] = 99.0f;
        za.imageView = depth.view, za.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        za.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, za.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        za.clearValue.depthStencil.depth = 1.0f;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea.extent = {kSize, kSize}, ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &ca, ri.pDepthAttachment = &za;
        vkCmdBeginRendering(cmd, &ri);
        const VkDeviceSize zero = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vb.buffer, &zero);
        for (const VkPipeline p : {scene_pipeline, motion_pipeline}) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            if (p == scene_pipeline) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, set, 0, nullptr);
                vkCmdPushConstants(cmd, layout, stages, 0, sizeof push, &push);
            } else {
                const float half[2] = {kSize / 2.0f, kSize / 2.0f};
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_layout, 0, 2, set, 0, nullptr);
                vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof half, half);
                vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_VERTEX_BIT, 16, 4, &kState);
            }
            vkCmdDraw(cmd, uint32_t(vertices.size()), 1, 0, 0);
        }
        vkCmdEndRendering(cmd);
        host::transition(cmd, color.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy r{};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, r.imageExtent = {kSize, kSize, 1};
        vkCmdCopyImageToBuffer(cmd, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &r);
        run_commands(gpu, cmd);
        // The triangles overlap to cover the middle of the picture whole: no pixel there may be left out.
        const float* const m = static_cast<const float*>(out.mapped);
        int drawn = 0, missing = 0;
        const float want = shifted ? 0.1f * kSize / 2 : 0.0f;
        float moved = 0;  // the most it is off, in pixels (the division, fused, may leave a last bit)
        for (uint32_t y = 0; y < kSize; ++y)
            for (uint32_t x = 0; x < kSize; ++x) {
                const float mx = m[(y * kSize + x) * 2], my = m[(y * kSize + x) * 2 + 1];
                const bool here = mx != 99.0f;
                drawn += here;
                if (here) moved = std::max({moved, std::fabs(std::fabs(mx) - want), std::fabs(my)});
                const float dx = float(x) - kSize / 2.0f, dy = float(y) - kSize / 2.0f;
                missing += !here && dx * dx + dy * dy < 80.0f * 80.0f;
            }
        check(drawn > 20000 && missing == 0 && moved < 0.001f,
              std::string("FSR 3's motion pass draws at exactly the scene's depth") + (shifted ? ", last frame's elsewhere" : "") + ": " + std::to_string(drawn) +
                  " pixels, " + std::to_string(missing) + " missing in the middle, the motion off by " + std::to_string(moved * 1e6f) + " millionths of a pixel");
    }
    vkDestroyCommandPool(dev, pool, nullptr);
    for (const VkPipeline p : {scene_pipeline, motion_pipeline}) vkDestroyPipeline(dev, p, nullptr);
    for (const VkShaderModule s : {scene_vs, motion_vs, motion_fs}) vkDestroyShaderModule(dev, s, nullptr);
    vkDestroyDescriptorPool(dev, sets, nullptr);
    for (const VkPipelineLayout l : {layout, motion_layout}) vkDestroyPipelineLayout(dev, l, nullptr);
    vkDestroyDescriptorSetLayout(dev, set_layout, nullptr);
    for (host::Buffer* b : {&states, &before, &vb, &out}) b->destroy(gpu);
    color.destroy(gpu), depth.destroy(gpu);
}

// One frame paints patches of the EFB and copies 32x32 pixels out of them; a second shows a texel of each copy as
// two tiles, its colour and its alpha.
struct CopyCases {
    static constexpr uint32_t kBase = 0x00E00000u, kPatch = 40, kSide = 32;
    static constexpr uint32_t kHalf = 1u << 9, kIntensity = 1u << 15, kGamma17 = 1u << 7, kGamma22 = 2u << 7, kClampTop = 1, kClampBottom = 2;  // the command's bits
    Target& t;
    Stream& st;
    uint32_t pixels;  // the EFB's format: 0 RGB8, 1 RGBA6
    bool of_depth = false;
    uint32_t patches = 0, copies = 0;
    struct Look {
        std::string what;
        uint32_t address, side, format;
        float s, v;
        int r, g, b, a, tolerance;
    };
    std::vector<Look> looks;
    Look last{};  // the copy made last
    CopyCases(Target& target, Stream& stream, uint32_t pixel_format) : t(target), st(stream), pixels(pixel_format) {
        stream_begin(st);
        st.bp(0x43, pixels), st.bp(0x41, 1u << 3 | 1u << 4), st.bp(0x40, 1u | 7u << 1 | 1u << 4);  // alpha written too, Z always
    }
    // The copied square's corner is 4 pixels into its patch, so that there is something around it.
    uint32_t left() const { return (patches - 1) % 16 * kPatch + 4; }
    uint32_t top() const { return (patches - 1) / 16 * kPatch + 4; }
    void paint(int dx, int dy, int w, int h, uint32_t rgba, float z = -0.5f) {
        const float x0 = float(int(left()) + dx), y0 = float(int(top()) + dy);
        stream_quad(st, x0, y0, x0 + float(w), y0 + float(h), z, rgba);
    }
    void patch(uint32_t rgba, float z = -0.5f) { ++patches, paint(-4, -4, int(kPatch), int(kPatch), rgba, z); }
    // Copy format `kind` (0-12), sampled as the texture format with its layout.
    void copy(uint32_t kind, uint32_t more = 0) {
        static constexpr uint32_t kSampled[13] = {0, 1, 2, 3, 4, 5, 6, 1, 1, 1, 1, 3, 3};
        last = {};
        last.address = kBase + 0x1000 * copies++, last.side = (more & kHalf) ? kSide / 2 : kSide, last.format = kSampled[kind];
        const uint32_t across = last.format <= 2 ? last.side / 8 : last.format == 6 ? last.side / 2 : last.side / 4;  // 32 bytes each
        if (of_depth) st.bp(0x43, 3);
        st.bp(0x49, left() | top() << 10), st.bp(0x4A, (kSide - 1) | (kSide - 1) << 10), st.bp(0x4B, last.address >> 5), st.bp(0x4D, across);
        st.bp(0x52, (kind < 8 ? 2 * kind : 2 * (kind - 8) + 1) << 3 | more);
        if (of_depth) st.bp(0x43, pixels);
    }
    // What texel (x, y) of the last copy reads as.
    void look(const std::string& what, int r, int g, int b, int a, uint32_t x = 4, uint32_t y = 4, int tolerance = 0) {
        Look l = last;
        l.what = what, l.r = r, l.g = g, l.b = b, l.a = a, l.tolerance = tolerance;
        l.s = (float(x) + 0.5f) / float(l.side), l.v = (float(y) + 0.5f) / float(l.side);
        looks.push_back(l);
    }
    // The copy filter: the weights of the line above, the line and the line below, over its seven taps (2, 3, 2).
    void weights(uint32_t above, uint32_t line, uint32_t below) {
        uint32_t tap[7] = {};
        const auto share = [&](uint32_t from, uint32_t to, uint32_t weight) {
            for (uint32_t i = from; i < to; ++i) tap[i] = std::min(weight, 63u), weight -= tap[i];
        };
        share(0, 2, above), share(2, 5, line), share(5, 7, below);
        st.bp(0x53, tap[0] | tap[1] << 6 | tap[2] << 12 | tap[3] << 18), st.bp(0x54, tap[4] | tap[5] << 6 | tap[6] << 12);
    }
    void finish(const char* group) {
        weights(0, 64, 0);
        st.end_frame();
        st.send();
        t.shown();
        Tiles c(t, st);
        for (const Look& l : looks) {
            st.texture(l.address, l.side, l.side, l.format);
            st.bp(0xC0, 8u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19);  // the texture's colour
            c.tile(0xFFFFFFFFu, true, l.s, l.v), c.want(l.what, l.r, l.g, l.b, l.tolerance);
            st.bp(0xC0, 9u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19);  // and its alpha
            c.tile(0xFFFFFFFFu, true, l.s, l.v), c.want(l.what + " (alpha)", l.a, l.a, l.a, l.tolerance);
        }
        c.finish(group);
    }
};

// Every copy format. A narrower channel keeps its top bits, and those again below them.
void copy_formats(Target& t, Stream& st) {
    {
        // 183, 109, 42 = B7 6D 2A. Four bits: 11, 6, 2 -> 187, 102, 34. Five: 22, 13, 5 -> 180.97, 106.9, 41.1. Six: G 27 -> 109.3.
        CopyCases c(t, st, 0);
        c.patch(0xB76D2AFFu);
        c.copy(0), c.look("I4: red's four bits", 187, 187, 187, 187);
        c.copy(1), c.look("R8", 183, 183, 183, 183);
        c.copy(2), c.look("IA4, no alpha in the EFB", 187, 187, 187, 255);
        c.copy(3), c.look("IA8, no alpha in the EFB", 183, 183, 183, 255);
        c.copy(4), c.look("RGB565", 181, 109, 41, 255);
        c.copy(5), c.look("RGB5A3, opaque", 181, 107, 41, 255);
        c.copy(6), c.look("RGBA8", 183, 109, 42, 255);
        c.copy(7), c.look("A8, no alpha in the EFB", 255, 255, 255, 255);
        c.copy(8), c.look("I8", 183, 183, 183, 183);
        c.copy(9), c.look("G8", 109, 109, 109, 109);
        c.copy(10), c.look("B8", 42, 42, 42, 42);
        c.copy(11), c.look("RG8", 183, 183, 183, 109);
        c.copy(12), c.look("GB8", 109, 109, 109, 42);
        c.finish("copies of RGB8");
    }
    {
        // Six bits a channel: 45, 27, 10, 36, whose top two bits are repeated below: 182, 109, 40, 146.
        CopyCases c(t, st, 1);
        c.patch(0xB46C2890u);
        c.copy(0), c.look("I4", 187, 187, 187, 187);
        c.copy(1), c.look("R8", 182, 182, 182, 182);
        c.copy(2), c.look("IA4", 187, 187, 187, 153);         // alpha 9 of 15
        c.copy(3), c.look("IA8", 182, 182, 182, 146);
        c.copy(4), c.look("RGB565 has no alpha", 181, 109, 41, 255);
        c.copy(5), c.look("RGB5A3, by its alpha", 187, 102, 34, 146);  // 11, 6, 2 of 15 and 4 of 7: 145.7
        c.copy(6), c.look("RGBA8", 182, 109, 40, 146);
        c.copy(7), c.look("A8", 146, 146, 146, 146);
        c.copy(11), c.look("RG8", 182, 182, 182, 109);
        c.copy(12), c.look("GB8", 109, 109, 109, 40);
        c.patch(0xB46C28DCu);                                  // 55 of 63: 220 + 3 = 223, whose top three bits are 6 of 7: 218.6
        c.copy(5), c.look("RGB5A3, alpha 223", 187, 102, 34, 219);
        c.patch(0xB46C28E0u);                                  // 56: 224 + 3 = 227, all three set
        c.copy(5), c.look("RGB5A3, alpha 227: opaque, in fives (observed)", 181, 107, 41, 255);
        c.finish("copies of RGBA6");
    }
}

// Many copies of one size in a frame, as a fight's crowd begins with: most of their images are made several in one
// allocation, and each still holds its own picture, in a second frame too, whose images are spares and new ones.
void many_copies(Target& t, Stream& st) {
    const uint64_t before = gx::recorder_stats().images_together.load();
    for (uint32_t frame = 0; frame < 2; ++frame) {
        CopyCases c(t, st, 0);
        for (uint32_t i = 0; i < 90; ++i) {
            const uint32_t r = 40 + 2 * i, g = 230 - i, b = 20 + 60 * frame;
            c.patch(r << 24 | g << 16 | b << 8 | 255u);
            c.copy(6), c.look("copy " + std::to_string(i) + " of many", int(r), int(g), int(b), 255);
        }
        c.finish("many copies in one frame");
    }
    const uint64_t together = gx::recorder_stats().images_together.load() - before;
    check(together >= 60, "most of many copies' images are made several at once (" + std::to_string(together) + ")");
}

// A copy in sixteen bits reads as a texture of the game's own with the same bits does, in every value of every channel:
// 32 x 32 pixels a format, each its own colour, the copy and the texture beside each other.
void copies_as_textures(Target& t, Stream& st) {
    constexpr uint32_t kSide = 32, kCopies = 0x00E40000u, kOwn = 0x00E50000u;
    struct Case { const char* what; uint32_t format, pixels; };  // (pixels: the EFB's format, 0 RGB8, 1 RGBA6)
    static constexpr Case kCases[] = {{"RGB565", 4, 0}, {"RGB5A3, opaque", 5, 0}, {"RGB5A3, seen through", 5, 1}};
    const auto top = [](uint32_t value, uint32_t bits) { return value << (8 - bits); };
    uint32_t number = 0;
    for (const Case& k : kCases) {
        const uint32_t copied = kCopies + 0x1000 * number, own = kOwn + 0x1000 * number;
        ++number;
        stream_begin(st);
        st.bp(0x43, k.pixels), st.bp(0x41, 1u << 3 | 1u << 4), st.bp(0x40, 1u | 7u << 1 | 1u << 4);  // alpha written too, Z always
        for (uint32_t y = 0; y < kSide; ++y)
            for (uint32_t x = 0; x < kSide; ++x) {
                uint32_t rgba, bits;
                if (k.format == 4) {
                    const uint32_t r = x, g = 2 * y + x % 2, b = 31 - x;
                    rgba = top(r, 5) << 24 | top(g, 6) << 16 | top(b, 5) << 8 | 255u, bits = r << 11 | g << 5 | b;
                } else if (!k.pixels) {
                    const uint32_t r = x, g = y, b = 31 - x;
                    rgba = top(r, 5) << 24 | top(g, 5) << 16 | top(b, 5) << 8 | 255u, bits = 0x8000u | r << 10 | g << 5 | b;
                } else {
                    const uint32_t r = x % 16, g = y % 16, b = 15 - r, a = (x / 16 + 2 * (y / 16) + y) % 7;  // (an alpha of 7 is opaque)
                    rgba = top(r, 4) << 24 | top(g, 4) << 16 | top(b, 4) << 8 | top(a, 3), bits = a << 12 | r << 8 | g << 4 | b;
                }
                stream_quad(st, float(x), float(y), float(x + 1), float(y + 1), -0.5f, rgba);
                uint8_t* const p = guest(own + 32 * (y / 4 * (kSide / 4) + x / 4)) + 2 * (y % 4 * 4 + x % 4);  // tiles of 4 x 4
                p[0] = uint8_t(bits >> 8), p[1] = uint8_t(bits);
            }
        st.bp(0x49, 0), st.bp(0x4A, (kSide - 1) | (kSide - 1) << 10), st.bp(0x4B, copied >> 5), st.bp(0x4D, kSide / 4);
        st.bp(0x52, 2 * k.format << 3);
        st.end_frame(), st.send();
        t.shown();
        stream_begin(st);
        for (uint32_t i = 0; i < 4; ++i) {  // the copy and the texture: their colours, then their alphas
            st.texture(i % 2 ? own : copied, kSide, kSide, k.format);
            st.bp(0xC0, (i < 2 ? 8u : 9u) | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19);
            stream_quad(st, float(100 * i), 0, float(100 * i + kSide), float(kSide), -0.5f, 0xFFFFFFFFu, true);
        }
        st.end_frame(), st.send();
        const auto px = t.shown();
        int wrong = 0;
        std::string first;
        for (int y = 0; y < int(kSide); ++y)
            for (int x = 0; x < int(kSide); ++x)
                for (int i = 0; i < 4; i += 2) {
                    const uint8_t *copy = at(px, 100 * i + x, y), *texture = at(px, 100 * i + 100 + x, y);
                    if (near(copy, texture[0], texture[1], texture[2], 0)) continue;
                    if (!wrong++) first = ": " + rgb(copy) + ", not " + rgb(texture);
                }
        const uint8_t* const last = at(px, 131, 31);  // (something was drawn)
        check(wrong == 0 && last[0] + last[1] > 200, std::string("a copy in ") + k.what + " reads as a texture of the same bits: " + std::to_string(wrong) + " texels differ" + first);
    }
    stream_begin(st);
}

// Luma in red's place: (66 R + 129 G + 25 B) / 256 + 16, to the nearest (the rounding observed).
void copy_intensity(Target& t, Stream& st) {
    constexpr uint32_t kY = CopyCases::kIntensity;
    {
        CopyCases c(t, st, 0);
        c.patch(0xB76D2AFFu);                                  // 12078 + 14061 + 1050 = 27189: 106.2 + 16
        c.copy(0, kY), c.look("I4", 119, 119, 119, 119);       // 122 is 7 of 15
        c.copy(1, kY), c.look("I8", 122, 122, 122, 122);
        c.copy(3, kY), c.look("IA8", 122, 122, 122, 255);
        c.patch(0xC86432FFu), c.copy(1, kY);                   // 13200 + 12900 + 1250 = 27350: 106.8 + 16
        c.look("I8, rounded up", 123, 123, 123, 123);
        c.patch(0xFFFFFFFFu), c.copy(1, kY);                   // 220 x 255 = 56100: 219.1 + 16
        c.look("I8 of white", 235, 235, 235, 235);
        c.patch(0x000000FFu), c.copy(1, kY);
        c.look("I8 of black", 16, 16, 16, 16);
        c.finish("intensity copies of RGB8");
    }
    {
        CopyCases c(t, st, 1);
        c.patch(0xB46C2890u);                                  // 182, 109, 40, 146: 12012 + 14061 + 1000 = 27073: 105.75 + 16
        c.copy(2, kY), c.look("IA4", 119, 119, 119, 153);
        c.copy(3, kY), c.look("IA8: alpha as it was", 122, 122, 122, 146);
        c.finish("intensity copies of RGBA6");
    }
}

// Half scale: the average of two pixels by two, its fraction dropped (observed).
void copy_half_scale(Target& t, Stream& st) {
    constexpr uint32_t kHalf = CopyCases::kHalf;
    const auto four = [](CopyCases& c, uint32_t a, uint32_t b, uint32_t d, uint32_t e) {  // the first box's
        c.paint(0, 0, 1, 1, a), c.paint(1, 0, 1, 1, b), c.paint(0, 1, 1, 1, d), c.paint(1, 1, 1, 1, e);
    };
    {
        CopyCases c(t, st, 0);
        c.patch(0xC86432FFu);
        four(c, 0x0AFF00FFu, 0x14FF00FFu, 0x1EFF00FFu, 0x29FE03FFu);
        c.copy(6, kHalf);
        c.look("four pixels: 101 / 4, 1019 / 4, 3 / 4", 25, 254, 0, 255, 0, 0);
        c.look("four alike", 200, 100, 50, 255);
        c.look("the box beside them", 200, 100, 50, 255, 1, 0), c.look("the last", 200, 100, 50, 255, 15, 15);
        c.finish("half scale copies of RGB8");
    }
    {
        // In sixes the four are added and the sum's top two bits added to it. R 1 + 2 + 3 + 4 = 10, G 4 x 63 = 252 + 3,
        // B 3 x 32 + 33 = 129 + 2, A 3 x 16 + 17 = 65 + 1.
        CopyCases c(t, st, 1);
        c.patch(0xFCFCFCFCu);
        four(c, 0x04FC8040u, 0x08FC8040u, 0x0CFC8040u, 0x10FC8444u);
        c.copy(6, kHalf);
        c.look("four pixels in sixes", 10, 255, 131, 66, 0, 0);
        c.look("full stays full", 255, 255, 255, 255);
        c.finish("half scale copies of RGBA6");
    }
}

constexpr float depth_z(uint32_t depth) { return -float(depth) / 16777215.0f; }  // (the vertex's z that gives it, here)

// Copies of depth: its 24 bits as three bytes, R the highest. The low byte may be off by the floats' last bits.
void copy_depths(Target& t, Stream& st) {
    CopyCases c(t, st, 0);
    c.of_depth = true;
    c.patch(0x000000FFu, depth_z(0x4C8030));
    c.copy(0), c.look("Z4", 68, 68, 68, 68);                   // 4 of 15
    c.copy(1), c.look("R8 of depth", 0x4C, 0x4C, 0x4C, 0x4C);
    c.copy(3), c.look("Z16: the high byte is alpha (observed)", 0x80, 0x80, 0x80, 0x4C);
    c.copy(11), c.look("Z16 as format 11, the SDK's: the same", 0x80, 0x80, 0x80, 0x4C);
    c.copy(6), c.look("Z24X8", 0x4C, 0x80, 0x30, 255, 4, 4, 4);
    c.copy(8), c.look("Z8", 0x4C, 0x4C, 0x4C, 0x4C);
    c.copy(9), c.look("Z8M", 0x80, 0x80, 0x80, 0x80);
    c.copy(10), c.look("Z8L", 0x30, 0x30, 0x30, 0x30, 4, 4, 4);
    c.copy(12), c.look("Z16L: the middle byte is alpha (observed)", 0x30, 0x30, 0x30, 0x80, 4, 4, 4);
    // At half scale the numbers are averaged, not their bytes (observed): 40F080 and 411080 are 410080 (by bytes 408080).
    c.patch(0x000000FFu, depth_z(0x40F080));
    c.paint(0, 0, 1, 2, 0x000000FFu, depth_z(0x411080));
    c.copy(8, CopyCases::kHalf), c.look("Z8 at half scale", 0x41, 0x41, 0x41, 0x41, 0, 0);
    c.copy(6, CopyCases::kHalf), c.look("Z24X8 at half scale", 0x41, 0x00, 0x80, 255, 0, 0, 4);
    c.look("Z24X8 at half scale, four alike", 0x40, 0xF0, 0x80, 255, 4, 4, 4);
    c.finish("copies of depth");
}

// The vertical filter: 64ths of the line above, the line and the line below, the fraction dropped (observed).
void copy_filters(Target& t, Stream& st) {
    {
        CopyCases c(t, st, 0);
        c.patch(0x000000FFu);
        c.paint(-4, 10, 40, 1, 0x6400FFFFu), c.paint(-4, 11, 40, 1, 0xC800FFFFu), c.paint(-4, 12, 40, 1, 0x3900FFFFu);  // red 100, 200, 57
        c.weights(20, 30, 14), c.copy(6);
        c.look("the first of three lines", 90, 0, 175, 255, 4, 10);   // 3000 + 2800 = 5800 / 64 = 90.6; 255 x 44 / 64 = 175.3
        c.look("the middle one", 137, 0, 255, 255, 4, 11);            // 2000 + 6000 + 798 = 8798 / 64 = 137.5
        c.look("the last", 89, 0, 199, 255, 4, 12);                   // 4000 + 1710 = 5710 / 64 = 89.2; 255 x 50 / 64 = 199.2
        c.look("the line after them", 17, 0, 79, 255, 4, 13);         // 1140 / 64 = 17.8; 255 x 20 / 64 = 79.7
        c.weights(0, 32, 0), c.copy(6);
        c.look("the line alone, by a half", 100, 0, 127, 255, 4, 11);  // 200 x 32 / 64, 255 x 32 / 64 = 127.5
        c.patch(0xFFFFFFFFu);
        c.weights(40, 40, 20), c.copy(6), c.look("100 of 64: limited", 255, 255, 255, 255);  // 398
        c.weights(40, 60, 40), c.copy(6), c.look("140 of 64: nine bits kept (observed)", 45, 45, 45, 255);  // 35700 / 64 = 557 - 512
        // 240 around a black square: a quarter of it reaches the first and the last line, unless they are the limit.
        c.patch(0xF0F0F0FFu), c.paint(0, 0, 32, 32, 0x000000FFu);
        c.weights(16, 32, 16);
        struct Limit { uint32_t bits; int first, last; const char* what; };
        for (const Limit& l : {Limit{0, 60, 60, "no limits"}, Limit{CopyCases::kClampTop, 0, 60, "limited above"},
                               Limit{CopyCases::kClampBottom, 60, 0, "limited below"}, Limit{3, 0, 0, "limited both ways"}}) {
            c.copy(6, l.bits);
            c.look(std::string(l.what) + ", first line", l.first, l.first, l.first, 255, 4, 0);
            c.look(std::string(l.what) + ", second line", 0, 0, 0, 255, 4, 1);
            c.look(std::string(l.what) + ", last line", l.last, l.last, l.last, 255, 4, 31);
        }
        // At half scale the lines are the console's still: a texel's box of lines 0 and 1 is mixed with those of -1 and 0 and of
        // 1 and 2. Here 240 above the square, then 80, 160 and black: (80 + 160) / 2 = 120 by 32, (160 + 0) / 2 = 80 by 16, and
        // above (240 + 80) / 2 = 160 by 16. Limited, line 0 stands for line -1 (read so: the limit is each line's): 80 by 16.
        c.patch(0xF0F0F0FFu), c.paint(-4, 0, 40, 36, 0x000000FFu), c.paint(-4, 0, 40, 1, 0x505050FFu), c.paint(-4, 1, 40, 1, 0xA0A0A0FFu);
        c.copy(6, CopyCases::kHalf);
        c.look("half scale", 120, 120, 120, 255, 4, 0);          // 2560 + 3840 + 1280 = 7680 / 64
        c.look("half scale, the next", 20, 20, 20, 255, 4, 1);   // 80 x 16 / 64
        c.copy(6, CopyCases::kHalf | CopyCases::kClampTop);
        c.look("half scale, limited above", 100, 100, 100, 255, 4, 0);  // 1280 + 3840 + 1280 = 6400 / 64
        // Limited both ways, nothing outside the square is read: one colour in it is the copy's, to the edge lines. (The last
        // texel's lines are 30 and 31, and below them 31 and 32, which is read as 31.) Without limits the edges take a quarter
        // of a box half outside: 144 x 16 + 48 x 48 = 4608, by 64 is 72; 160 x 16 + 80 x 48 = 6400, 100; 128 x 16 + 16 x 48 = 2816, 44.
        c.patch(0xF0F0F0FFu), c.paint(0, 0, 32, 32, 0x305010FFu);
        c.copy(6, CopyCases::kHalf | CopyCases::kClampTop | CopyCases::kClampBottom);
        for (uint32_t y = 0; y < 16; ++y) c.look("half scale, limited both ways, line " + std::to_string(y), 48, 80, 16, 255, y % 2 ? 15 : 0, y);
        c.copy(6, CopyCases::kHalf);
        for (uint32_t y : {0u, 15u}) c.look("half scale, no limits, line " + std::to_string(y), 72, 100, 44, 255, 4, y);
        c.finish("the copy filter");
    }
    {
        // In sixes: 25 and 50 read 101 and 203 before they are mixed; alpha 40, read 162, isn't mixed with 10 (observed).
        CopyCases c(t, st, 1);
        c.patch(0x64646428u), c.paint(-4, 11, 40, 1, 0xC8C8C8A0u);
        c.weights(32, 32, 0), c.copy(6), c.look("six bits a channel", 152, 152, 152, 162, 4, 11);  // 304 / 2
        c.finish("the copy filter on RGBA6");
    }
}

// Gamma: the shader's curve, seen in copies to the frame buffer; a texture copy's command has the same bits, which the recorder
// leaves out.
void copy_gamma(Target& t, Stream& st) {
    {
        CopyCases c(t, st, 0);
        c.patch(0x1E64C8FFu);
        c.copy(6), c.look("1.0", 30, 100, 200, 255);
        c.copy(6, CopyCases::kGamma17), c.look("1.7's bits", 30, 100, 200, 255);
        c.copy(6, CopyCases::kGamma22), c.look("2.2's bits", 30, 100, 200, 255);
        c.finish("texture copies, which have no gamma");
    }
    struct Case { const char* what; uint32_t bits; int r, g, b, mixed; };
    for (const Case& k : {Case{"1.0", 0, 30, 100, 200, 100}, Case{"1.7", CopyCases::kGamma17, 72, 147, 221, 147}, Case{"2.2", CopyCases::kGamma22, 96, 167, 228, 167}}) {
        CopyCases c(t, st, 0);
        stream_quad(st, 0, 0, 100, 100, -0.5f, 0x1E64C8FFu), stream_quad(st, 100, 0, 200, 100, -0.5f, 0x00FF00FFu);
        // After the filter: 200 and black by halves is 100, then 167 at 2.2 (the other way 114).
        stream_quad(st, 200, 50, 300, 51, -0.5f, 0xC8C8C8FFu), c.weights(32, 32, 0);
        st.bp(0x49, 0), st.bp(0x4A, 639u | (527u << 10)), st.bp(0x4B, kXfb >> 5), st.bp(0x4D, 640 / 16), st.bp(0x4E, 256);
        st.bp(0x52, 1u << 14 | 1u << 11 | k.bits);
        c.weights(0, 64, 0);
        st.send();
        const auto px = t.shown();
        check(near(at(px, 50, 50), k.r, k.g, k.b, 0) && near(at(px, 150, 50), 0, 255, 0, 0) && near(at(px, 250, 50), k.mixed, k.mixed, k.mixed, 0),
              std::string("a frame buffer copy with gamma ") + k.what + ": " + rgb(at(px, 50, 50)) + ", nothing and all " + rgb(at(px, 150, 50)) +
                  ", after the filter " + rgb(at(px, 250, 50)));
    }
    stream_begin(st);
}

// True colour (Renderer::set_true_color): RGBA6 keeps eight bits, and the copies in 16 bits aren't narrowed.
void copy_true_color(Target& t, Stream& st) {
    t.renderer.set_true_color(true);
    CopyCases c(t, st, 1);
    c.patch(0xB76D2A93u);
    c.copy(6), c.look("RGBA8", 183, 109, 42, 147);
    c.copy(4), c.look("RGB565", 183, 109, 42, 255);
    c.copy(5), c.look("RGB5A3", 183, 109, 42, 147);
    c.copy(3), c.look("IA8", 183, 183, 183, 147);
    c.copy(0), c.look("I4 is four bits all the same", 187, 187, 187, 187);
    c.paint(0, 0, 1, 1, 0x0AFF0001u), c.paint(1, 0, 1, 1, 0x14FF0002u), c.paint(0, 1, 1, 1, 0x1EFF0003u), c.paint(1, 1, 1, 1, 0x29FE0305u);
    c.copy(6, CopyCases::kHalf), c.look("half scale, in eight bits", 25, 254, 0, 2, 0, 0);  // alpha 11 / 4
    c.finish("copies in true colour");
    t.renderer.set_true_color(false);
}

// The EFB's pixel format changed with a picture in it: the same 24 bits a pixel, read the other way (the order observed).
// 12 34 56 is 000100 100011 010001 010110: 4, 35, 17, 22 of 63, which a copy reads as 16, 142, 69, 89.
void pixel_formats(Target& t, Stream& st) {
    {
        CopyCases c(t, st, 0);
        c.patch(0x123456FFu), c.patch(0xFFFFFFFFu);
        st.bp(0x43, c.pixels = 1);
        c.copy(6), c.look("white", 255, 255, 255, 255);
        c.patches = 1, c.copy(6), c.look("123456", 16, 142, 69, 89);
        c.finish("RGB8 read as RGBA6");
    }
    {
        CopyCases c(t, st, 1);
        c.patch(0x108C4458u), c.patch(0xFCFCFC00u);            // 63, 63, 63, 0: FF FF C0
        st.bp(0x43, c.pixels = 0);
        c.copy(6), c.look("white, alpha 0", 255, 255, 192, 255);
        c.patches = 1, c.copy(6), c.look("4, 35, 17, 22", 0x12, 0x34, 0x56, 255);
        c.finish("RGBA6 read as RGB8");
    }
}

// The depth is far + range x clip z, whatever GXSetViewport's registers make of the range (libogc): inside 0..1 it is the host's
// viewport's doing, elsewhere the vertex shader's. Clip z is -1 at a vertex z of 0 and 0 at -1. Each is read by a Z24X8 copy.
void depth_ranges(Target& t, Stream& st) {
    CopyCases c(t, st, 0);
    c.of_depth = true;
    const auto range = [&](const char* what, float size, float far_end, float z, int r, int g, int b) {
        st.xff(0x101C, {size}), st.xff(0x101F, {far_end});
        c.patch(0x000000FFu, z), c.copy(6), c.look(what, r, g, b, 255, 4, 4, 4);
        st.port(0, 0, 640, 528);
    };
    range("a part of the depth", float(0x404040), float(0x90A0C0), -0.5f, 0x70, 0x80, 0xA0);              // 90A0C0 - 202020
    range("a range larger than its far end", float(0x808080), float(0x40A0C0), -0.75f, 0x20, 0x80, 0xA0);  // 40A0C0 - 202020
    range("a range turned round", -float(0x404040), float(0x40A0C0), -0.5f, 0x60, 0xC0, 0xE0);            // 40A0C0 + 202020
    range("both past 24 bits", float(0x1004040), float(0x120A0C0), -0.5f, 0xA0, 0x80, 0xA0);              // 120A0C0 - 802020
    c.finish("depth ranges");
}

// The console samples 7/12 = 0.583 into a pixel (observed), the host half way: a quad from 0.54 covers its first pixel, one from
// 0.62 doesn't. In a small view as in a large one: the shift is in pixels.
// A frame left out (Renderer::leave_out): nothing of it is drawn, the picture before stays, a later frame that samples a
// texture it copied finds the one copied before at that address, one it brought is there, and the next starts cleared.
void picture_left_out(Target& t, Stream& st) {
    constexpr uint32_t kCopy = 0x009A0000u, kNew = 0x009C0000u;
    std::memset(guest(kNew), 0xFF, 64 * 64);
    const auto frame = [&](uint32_t colour, bool brings = false) {
        stream_begin(st);
        stream_quad(st, 0, 0, 640, 528, -0.5f, colour);
        if (brings) st.texture(kNew, 64, 64, 1), stream_quad(st, 0, 0, 64, 64, -0.4f, 0xFFFFFFFFu, true);
        st.bp(0x49, 100u | (200u << 10)), st.bp(0x4A, 63u | (63u << 10)), st.bp(0x4B, kCopy >> 5), st.bp(0x4D, 8);
        st.bp(0x52, 12u << 3);  // RGBA8, 64x64
        st.end_frame();
        st.send();
    };
    const auto leave = [&] {
        auto f = gx::next_frame(0);
        const bool left = f && t.renderer.leave_out(*f);
        if (f && !left) t.renderer.render(*f);
        if (f) gx::recycle_frame(std::move(f));
        return left;
    };
    frame(0xFF0000FFu);
    t.shown();
    frame(0x00FF00FFu, true);
    bool left = leave();
    frame(0x00FFFFFFu);
    left &= leave();
    const auto kept = t.read(t.renderer.xfb(kXfb));
    stream_begin(st);
    st.texture(kCopy, 64, 64, 6);
    stream_quad(st, 0, 0, 320, 264, -0.9f, 0xFFFFFFFFu, true);  // (farther than the frames left out drew)
    st.texture(kNew, 64, 64, 1);
    stream_quad(st, 400, 0, 500, 100, -0.9f, 0x8040C0FFu, true);
    st.end_frame();
    st.send();
    const auto px = t.shown();
    const uint8_t *before = at(kept, 300, 300), *copied = at(px, 100, 100), *brought = at(px, 450, 50), *rest = at(px, 500, 400);
    check(left && near(before, 255, 0, 0) && near(copied, 255, 0, 0) && near(brought, 0x80, 0x40, 0xC0) && near(rest, 0, 0, 0),
          std::string("frames left out: the picture before stays ") + rgb(before) + ", their copy is the one before " + rgb(copied) + ", a texture they brought is there " +
              rgb(brought) + ", the next starts cleared " + rgb(rest) + (left ? "" : " (not left out)"));
    frame(0x0000FFFFu);
    const auto after = t.shown();
    check(near(at(after, 300, 300), 0, 0, 255), std::string("... and the next one is drawn as ever ") + rgb(at(after, 300, 300)));
    // A copy to a place no frame drawn copied to, and an end that clears nothing: those are drawn.
    stream_begin(st);
    stream_quad(st, 0, 0, 640, 528, -0.5f, 0xFFFF00FFu);
    st.bp(0x49, 0), st.bp(0x4A, 31u | (31u << 10)), st.bp(0x4B, 0x009E0000u >> 5), st.bp(0x4D, 4), st.bp(0x52, 12u << 3);
    st.end_frame();
    st.send();
    check(!leave() && near(at(t.read(t.renderer.xfb(kXfb)), 300, 300), 255, 255, 0), "a frame with the first copy to a place is drawn");
}
void pixel_centre(Target& t, Stream& st) {
    if (t.renderer.msaa() > 1) return;  // (many samples a pixel: no yes or no)
    stream_begin(st);
    stream_quad(st, 400.54f, 100.54f, 450, 200, -0.5f, 0xFFFFFFFFu);
    stream_quad(st, 500.62f, 100.62f, 550, 200, -0.5f, 0xFFFFFFFFu);
    st.port(340, 300, 200, 100);
    stream_quad(st, 10.54f, 10.54f, 50, 50, -0.5f, 0xFFFFFFFFu);
    stream_quad(st, 110.62f, 10.62f, 150, 50, -0.5f, 0xFFFFFFFFu);
    // The same view with its width, its height or both negative and the projection turned round to match: the same places.
    // (Screen x is mid + half * ndc: mirrored twice it is the same, and the sample's place doesn't mirror. A correction that
    // did would be 2/12 out, and take the corner at .54 as past .58 or that at .62 as before it.)
    for (uint32_t m = 1; m < 4; ++m) {
        const float across = m & 1 ? -1.0f : 1.0f, down = m & 2 ? -1.0f : 1.0f, y = 100.0f * float(m);
        st.port(0, y - 100, 200, 100);
        st.xff(0x101A, {across * 100, down * -50}), st.xff(0x1020, {across * 2.0f / 200, -across, down * -2.0f / 100, down});
        stream_quad(st, 10.54f, 10.54f, 50, 50, -0.5f, 0xFFFFFFFFu);
        stream_quad(st, 60.62f, 10.62f, 95, 50, -0.5f, 0xFFFFFFFFu);
        stream_quad(st, 10.46f, 60.46f, 50, 95, -0.5f, 0xFFFFFFFFu);
    }
    st.end_frame();
    st.send();
    const auto px = t.shown();
    const auto on = [&](int x, int y) { return at(px, x, y)[0] > 128; };
    const auto corner = [&](int x, int y, bool covered) {  // the pixel the quad's corner is in, along both of its edges
        return on(x, y + 20) == covered && on(x + 20, y) == covered && on(x + 1, y + 1) && !on(x - 1, y + 20) && !on(x + 20, y - 1);
    };
    check(corner(400, 100, true) && corner(500, 100, false), "a pixel is sampled 7/12 into it each way");
    check(corner(350, 310, true) && corner(450, 310, false), "... in a small view too");
    const char* const mirrored[] = {"width", "height", "width and height"};
    for (int m = 0; m < 3; ++m)
        check(corner(10, 100 * m + 10, true) && corner(60, 100 * m + 10, false) && corner(10, 100 * m + 60, true),
              std::string("... and in one with a negative ") + mirrored[m]);
}

// Clipping at the planes themselves (state.glsl's clip_position): a depth past one by no more than
// the arithmetic's rounding is on it, anything further is cut away.
void clip_rounding(Target& t, Stream& st) {
    Tiles c(t, st);
    st.bp(0x40, 0);  // no depth test: only the clipping decides
    const auto tile = [&](const char* what, float z, bool shown) { c.tile(0xFFFFFFFFu, false, 0, 0, nullptr, 0, z), c.want(what, shown * 255, shown * 255, shown * 255); };
    // A flat picture's projection: z' = -0.001 z - 1 and w = 1, so near is at 0 and far at -1000. A float step
    // past 1 is 0.00000012; near, the terms add up to 1 and the slack is 0.00000024; far, to 2, and
    // it is 0.00000048.
    st.xff(0x1024, {-0.001f, -1.0f});
    tile("on the near plane", 0.0f, true);
    tile("0.0001 in front of it: one step", 0.0001f, true);
    tile("0.001 in front of it: eight steps, outside", 0.001f, false);
    tile("on the far plane", -1000.0f, true);
    tile("0.0001 behind it", -1000.0001f, true);
    tile("0.001 behind it, outside", -1000.001f, false);
    // Perspective, near 1 and far 100000, the quad `e` away and as large as it has to be there.
    const auto away = [&](float e) {
        st.xff(0x1020, {2 * e / 640, 1, -2 * e / 528, -1, -1.0f / 99999.0f, -100000.0f / 99999.0f}), st.xf(0x1026, {0});
    };
    away(100000), tile("perspective, on the far plane", -100000, true);
    away(101000), tile("perspective, a hundredth past the far plane", -101000, false);
    away(1), tile("perspective, on the near plane", -1, true);
    away(0.9999f), tile("perspective, a ten-thousandth in front of the near plane", -0.9999f, false);
    c.finish("clipping at the planes");
}

// The Z texture is the last stage's texel, whatever the stages before it sampled: 10 and 90 over 7FFF80 are in front
// of a red tile at a half and behind it; a last stage without a texture counts as FF, behind.
void last_ztexture(Target& t, Stream& st) {
    constexpr uint32_t kNear = 0x009C4100u, kFar = 0x009C4120u;
    std::memset(guest(kNear), 0x10, 32), std::memset(guest(kFar), 0x90, 32);
    Tiles c(t, st);
    struct Case { const char* what; uint32_t first, last; bool nearer; };  // (last: 0 for none)
    for (const Case& k : {Case{"the second of two stages, behind", kNear, kFar, false}, Case{"the second of two stages, in front", kFar, kNear, true},
                          Case{"a last stage with no texture", kNear, 0, false}}) {
        st.texture(k.first, 8, 4, 1);
        st.bp(0x81, 0), st.bp(0x85, 0), st.bp(0x89, 7u | 3u << 10 | 1u << 20), st.bp(0x95, (k.last ? k.last : kNear) >> 5);  // map 1
        st.bp(0x28, 1u << 6 | (k.last ? 1u | 1u << 6 : 0u) << 12);
        st.bp(0x00, 1u | 1u << 4 | 1u << 10);
        for (uint32_t stage = 0; stage < 2; ++stage)
            st.bp(0xC0 + 2 * stage, 10u | 15u << 4 | 15u << 8 | 15u << 12 | 1u << 19), st.bp(0xC1 + 2 * stage, 5u << 4 | 7u << 7 | 7u << 10 | 7u << 13 | 1u << 19);
        st.bp(0xF4, 0x7FFF80), st.bp(0xF5, 0u | 2u << 2);
        c.tile(0x00FF00FFu, true, 0.5f, 0.5f, nullptr, 0, k.nearer ? -0.9f : -0.1f);
        st.bp(0xF5, 0), st.bp(0x00, 1u << 4), st.xf(0x103F, {0}), st.bp(0x28, 0);
        c.tile(0xFF0000FFu, false, 0, 0, nullptr, 0, -0.5f);
        c.want(k.what, k.nearer ? 0 : 255, k.nearer ? 255 : 0, 0);
    }
    c.finish("the last stage's Z texture");
}

// Dither comes after the fog (as this renderer has it): a black quad wholly in fog of 122 shows the pattern of
// pixel_output's 122, 124 at even columns of odd lines. Dithered first, the fog would cover it.
void fog_then_dither(Target& t, Stream& st) {
    stream_begin(st);
    const auto top20 = [](float v) { return f2u(v) >> 12; };
    st.bp(0xEE, top20(4.0f)), st.bp(0xF1, 1u << 20 | 2u << 21), st.bp(0xF2, 0x7A7A7A);  // orthographic, linear: 4 x 0.5
    st.bp(0x43, 1), st.bp(0x41, 1u << 2 | 1u << 3);
    stream_quad(st, 0, 0, 640, 528, -0.5f, 0x000000FFu);
    st.end_frame(), st.send();
    const auto px = t.shown();
    bool ok = true;
    for (int y = 300; y < 304; ++y)
        for (int x = 300; x < 304; ++x) ok = ok && near(at(px, x, y), x % 2 == 0 && y % 2 == 1 ? 125 : 121, x % 2 == 0 && y % 2 == 1 ? 125 : 121, x % 2 == 0 && y % 2 == 1 ? 125 : 121, 1);
    check(ok, "fog is dithered: " + rgb(at(px, 300, 300)) + " | " + rgb(at(px, 301, 300)) + " | " + rgb(at(px, 300, 301)) + " | " + rgb(at(px, 301, 301)));
    st.bp(0xF1, 0);
    stream_begin(st);
}

// The depth tested and written before the TEV (GXSetZCompLoc, BP 0x43 bit 6): pixels the alpha test drops leave their
// depth all the same. Green, nearer, is dropped whole; the red behind it is then hidden, or shown where Z comes after.
void early_depth(Target& t, Gx& g) {
    const unsigned before = t.renderer.msaa();
    for (const unsigned samples : {1u, 4u}) {
        t.renderer.set_msaa(samples);
        if (t.renderer.msaa() != samples) continue;  // (the device hasn't it)
        for (const bool early : {false, true}) {
            g.BP(0x43, early ? 1u << 6 : 0u), g.BP(0xF3, 128u | (4u << 16) | (7u << 19));  // alpha above 128
            draw(g, 0x80, {{100, 100, -0.2f, 0, 255, 0, 100}, {200, 100, -0.2f, 0, 255, 0, 100}, {200, 200, -0.2f, 0, 255, 0, 100}, {100, 200, -0.2f, 0, 255, 0, 100}});
            draw(g, 0x80, {{300, 100, -0.2f, 0, 255, 0, 200}, {400, 100, -0.2f, 0, 255, 0, 200}, {400, 200, -0.2f, 0, 255, 0, 200}, {300, 200, -0.2f, 0, 255, 0, 200}});
            g.BP(0x43, 0), g.BP(0xF3, (7u << 16) | (7u << 19));
            quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 0);
            const auto px = t.finish(g);
            check(near(at(px, 150, 150), early ? 0 : 255, 0, 0) && near(at(px, 350, 150), 0, 255, 0) && near(at(px, 500, 150), 255, 0, 0),
                  std::string("a pixel the alpha test drops, Z ") + (early ? "before" : "after") + " the TEV, " + std::to_string(samples) + "x: " + rgb(at(px, 150, 150)));
        }
    }
    t.renderer.set_msaa(before);
}

// As on a GPU without dual-source blending: what reads the depth and what draws with a constant alpha,
// once more, with the samples PUNCHOUT_MSAA says (the test of its own that runs it says 4).
int without_dual_source(const host::Gpu& gpu) {
    host::Gpu without = gpu;
    without.dual_source = false;
    Target t(without);
    Gx g;
    g.setup();
    planned_passes(t, g);
    depth_copy(t, g);
    constant_alpha_ways(t, g, false, "approximated");
    t.finish(g, false);
    Stream st;
    copy_depths(t, st);
    stream_begin(st), st.end_frame(), st.send();
    t.shown();
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}

}  // namespace

// The device lost (Renderer::lose_device stands in for the driver): at a frame's end, in the middle of one, and
// while pipelines are being made. It is thrown to a caller that asked for it, the renderer is taken down, the frames
// recorded with its textures are dropped, and one made after it draws the same picture: the textures decoded again and
// the kept vertices sent again. A picture copied from the EFB just before is what isn't: its place shows what memory
// holds until the game copies again. One copied a while before, once, is kept (gx::keep_copy) and is there at once.
void lost_device(host::Gpu& gpu) {
    constexpr uint32_t kPlaces = 0x006A0000u, kPicture = 0x006B0000u, kCopied = 0x006C0000u;
    const auto put = [](uint32_t at_, float v) {
        const uint32_t u = f2u(v);
        for (uint32_t b = 0; b < 4; ++b) rt::guest_ptr(0x80000000u | at_)[b] = uint8_t(u >> (24 - 8 * b));
    };
    // Four squares by an indexed array, a run that is kept.
    std::vector<uint8_t> list;
    for (uint32_t q = 0; q < 4; ++q) {
        const float x = 40.0f + 100.0f * float(q);
        const float xy[4][2] = {{x, 40}, {x + 60, 40}, {x + 60, 100}, {x, 100}};
        list.insert(list.end(), {0x80, 0, 4});
        for (uint32_t v = 0; v < 4; ++v) {
            put(kPlaces + 12 * (4 * q + v), xy[v][0]), put(kPlaces + 12 * (4 * q + v) + 4, xy[v][1]), put(kPlaces + 12 * (4 * q + v) + 8, -0.5f);
            list.insert(list.end(), {uint8_t(4 * q + v), 0, 0, 64, uint8_t(50 * (q + 1)), 100, 30, 255});
        }
    }
    for (uint32_t i = 0; i < 32 * 32; ++i) rt::guest_ptr(0x80000000u | kPicture)[i] = uint8_t(i * 7);
    std::memset(rt::guest_ptr(0x80000000u | kCopied), 0x20, 64 * 64);
    uint32_t serial = 500000, address = 0x006D0000u;
    bool kept = false;
    // `copying`: the frame makes its copy of the EFB (200 in the EFB, 0x20 in memory) too; else it only draws it.
    const auto scene = [&](Gx& g, bool copying) {
        g.setup();
        if (copying) {
            quad(g, 0, 0, 640, 528, -0.3f, 200, 200, 200);
            g.BP(0x4F, 0), g.BP(0x50, 0), g.BP(0x51, 0xFFFFFF);
            g.BP(0x49, 0), g.BP(0x4A, 63u | (63u << 10));
            g.BP(0x4B, kCopied >> 5), g.BP(0x4D, 64 / 32);
            const uint32_t cmd = 1u << 3;  // R8, sampled as I8
            g.BP(0x52, cmd);
            gx::record_copy(g.regs(), cmd);
            g.clear();
        }
        g.color_from(8, 4);
        g.texture(kPicture, 32, 32, 1), quad(g, 40, 200, 240, 400, -0.5f, 255, 255, 255, true);
        g.texture(kCopied, 64, 64, 1), quad(g, 300, 200, 500, 400, -0.5f, 255, 255, 255, true);
        g.no_texture(), g.color_from(10, 5);
        for (int i = 0; i < 6; ++i) quad(g, float(i) * 100, 420, float(i) * 100 + 90, 500, -0.5f, uint8_t(40 * i), uint8_t(255 - 40 * i), 90);
        g.CP(0x50, (2u << 9) | (1u << 11) | (1u << 13));                    // position by an 8-bit index, normal and colour direct
        g.CP(0x70, 1u | (4u << 1) | (1u << 10) | (1u << 13) | (5u << 14));  // xyz f32, a normal of s8, RGBA8
        g.CP(0xA0, kPlaces), g.CP(0xB0, 12);
        gx::RunDrawn run{};
        kept = gx::record_kept_run(g.regs(), list.data(), list.size(), address, ++serial, false, run);
        if (!kept)
            for (size_t at_ = 0; at_ < list.size(); at_ += 35) gx::record_primitive(g.regs(), list[at_], &list[at_ + 3], 4);
    };
    // The renderer's textures are gone: the frame being recorded, with those of before, is dropped.
    const auto textures_gone = [&](Gx& g) {
        gx::textures_lost();
        g.BP(0x52, 1u << 14);
        gx::record_copy(g.regs(), 1u << 14);
        int dropped = 0;
        for (; auto f = gx::next_frame(0); ++dropped) {
            check(f->textures_age != gx::textures_age(), "a frame with the textures of the renderer before says so");
            gx::recycle_frame(std::move(f));
        }
        check(dropped >= 1, "and is there to be dropped");
    };
    const char* const off = std::getenv("PUNCHOUT_KEEP_LISTS");
    const bool keeps = !(off && *off == '0') && !std::getenv("PUNCHOUT_FULL_VERTICES");
    using At = punchout::Renderer::LoseAt;
    Gx g;
    g.scratch = 0x00740000u;  // (its own: Gx's comment)
    take_over(g);
    std::vector<uint8_t> beside;  // the picture of a renderer that loses nothing
    {
        Target t(gpu);
        for (int i = 0; i < 6; ++i) scene(g, true), beside = t.finish(g, false);
        check(kept == keeps && near(at(beside, 70, 70), 50, 100, 30), "the scene's run is kept");
        check(near(at(beside, 400, 300), 200, 200, 200), "the scene shows its copy of the EFB: " + rgb(at(beside, 400, 300)));
    }
    textures_gone(g);
    for (const auto& [lose, when] : {std::pair{At::submit, "at a frame's end"}, std::pair{At::middle, "in the middle of a frame"},
                                     std::pair{At::pipeline, "while pipelines are made"}}) {
        const std::string said = std::string(", lost ") + when;
        {
            Target t(gpu);
            const bool before = host::throw_lost(true);
            bool thrown = false;
            try {
                if (lose != At::pipeline)
                    for (int i = 0; i < 3; ++i) scene(g, true), t.finish(g, false);
                t.renderer.lose_device(lose);  // (pipelines: at once, with its threads at those remembered)
                scene(g, true);
                t.finish(g, false);
                t.renderer.lose_device(At::submit);  // (what a thread met is said by the next call that draws)
                scene(g, true);
                t.finish(g, false);
            } catch (const host::DeviceLost&) {
                thrown = true;
            }
            check(thrown, "a lost device is thrown to a caller that asked for it" + said);
            host::throw_lost(before);
        }
        scene(g, true);  // (the game goes on, in a frame begun before)
        textures_gone(g);
        Target t(gpu);
        scene(g, false);  // (the copy made before the loss is gone)
        const auto without = t.finish(g, false);
        check(near(at(without, 400, 300), 0x20, 0x20, 0x20), "a copy of the EFB from before shows what memory holds" + said + ": " + rgb(at(without, 400, 300)));
        check(kept == keeps && near(at(without, 70, 70), 50, 100, 30), "the kept run is drawn at once" + said);
        scene(g, true);
        check(t.finish(g, false) == beside, "with the copy made again the picture is that of a renderer that lost nothing" + said);
        textures_gone(g);  // (this renderer's too)
    }
    std::vector<uint8_t> shown;
    for (int time = 0; time < 3; ++time) {  // (twice lost, the second time soon: what was handed over is still kept)
        Target t(gpu);
        if (time == 0) {
            scene(g, true), t.finish(g, false);
            for (int i = 0; i < 70; ++i) scene(g, false), shown = t.finish(g, false);
            check(near(at(shown, 400, 300), 200, 200, 200), "a copy made once is shown for long");
        } else {
            scene(g, false);
            check(t.finish(g, false) == shown, "and by a renderer made after a lost device, at once");
        }
        textures_gone(g);
    }
}

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--pack-test") == 0) {  // (no GPU needed)
        rt::init({kNoFunctions, {}});  // guest memory, for textures
        return pack_test();
    }
    if (!vulkan_13_device()) {
        std::puts("render_test: no Vulkan 1.3 device here: skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    rt::init({kNoFunctions, {}});  // guest memory, for textures
    host::Gpu gpu = host::Gpu::create({}, false);
    std::printf("device: %s (logic ops %s, wide lines %s, large points %s)\n", gpu.name.c_str(), gpu.logic_op ? "yes" : "no",
                gpu.wide_lines ? "yes" : "no", gpu.large_points ? "yes" : "no");
    gx::set_rendering(true);
    if (argc >= 2 && std::strcmp(argv[1], "--fsr3-test") == 0) {
        fsr3_release(gpu);
        gpu.destroy();
        return g_failures ? 1 : 0;
    }
    if (argc >= 2 && (std::strcmp(argv[1], "--short-of-memory") == 0 || std::strcmp(argv[1], "--short-of-memory-copies") == 0)) {
        short_of_memory(gpu, std::strcmp(argv[1], "--short-of-memory-copies") == 0);
        gpu.destroy();
        return g_failures ? 1 : 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "--lost-device") == 0) {
        lost_device(gpu);
        gpu.destroy();
        std::printf("%s\n", g_failures ? "FAILED" : "all passed");
        return g_failures ? 1 : 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "--no-dual-source-test") == 0) {
        const int code = without_dual_source(gpu);
        gpu.destroy();
        return code;
    }
    if (argc >= 2 && std::strcmp(argv[1], "--scaled-copy-test") == 0) {
        scaled_copy_filter(gpu);
        gpu.destroy();
        return g_failures ? 1 : 0;
    }
    // QILIN_STRANGE_MEMORY=1: all graphics memory is full of a strange value as it is given out.
    const char* const strange_wanted = std::getenv("QILIN_STRANGE_MEMORY");
    const bool strange = strange_wanted && *strange_wanted == '1';
    if (strange) host::strange::begin(gpu);
    {
        Target t(gpu);
        Gx g;
        g.setup();
        sanity(t, g);
        range_fog(t, g);
        indirect(t, g, "the ubershader");
        multisampling(t, g);
        copy_filter(t, g);
        if (gpu.logic_op) logic_ops(t, g, false, "the GPU's");
        lines_and_points(t, g, gpu.wide_lines, gpu.large_points, "the GPU's");
        clear_after_lines(t, g);
        planned_passes(t, g);
        wild_viewports(t, g);
        strips_and_lists(t, g);
        kept_runs(t, g);  // (before any vertex has a tangent: the ones after it carry it on, and none is kept)
        g.setup();
        frames_alone(t, g);
        g.setup();
        z_textures(t, g);
        lod_bias(t, g);
        many_textures(t, g);
        depth_copy(t, g);
        copy_memory_rewritten(t, g);
        rg8_gb8(t, g);
        g.setup();
        between_frames(t, g, true);
        between_frames(t, g, false);
        g.setup();
        replay_changes(t, g);
        g.setup();
        g.setup();
        // The arithmetic of the shaders and the recorder, case by case.
        Stream st;
        take_over(st.gx);
        recorded_places(t, st);
        konst_and_swap(t, st);
        lighting(t, st);
        tev_sums(t, st);
        tev_compares(t, st);
        stage_counts(t, st);
        texture_coordinates(t, st);
        indirect_cases(t, st);
        fog_curves(t, st);
        ztexture_cases(t, st);
        last_ztexture(t, st);
        pixel_output(t, st);
        fog_then_dither(t, st);
        copy_formats(t, st);
        reading_refused(t, st);
        many_copies(t, st);
        copies_as_textures(t, st);
        copy_intensity(t, st);
        copy_half_scale(t, st);
        copy_depths(t, st);
        copy_filters(t, st);
        copy_gamma(t, st);
        copy_true_color(t, st);
        pixel_formats(t, st);
        depth_ranges(t, st);
        picture_left_out(t, st);
        pixel_centre(t, st);
        clip_rounding(t, st);
        Gx plain;
        take_over(plain);
        plain.setup();
        cover_counts(t, plain);
        steep_cutout(t, plain);
        early_edge(t, plain);
        constant_alpha_ways(t, plain, gpu.dual_source, gpu.dual_source ? "dual-source" : "approximated");
        nothing_drawn(t, plain);
        early_depth(t, plain);
        motion_pass(gpu);
        take_over(g);
        g.setup();
        t.finish(g, false);  // everything this renderer's textures are in, drawn by it
    }
    {
        // As on a GPU without the optional features (Apple's, through MoltenVK).
        host::Gpu without = gpu;
        without.logic_op = without.wide_lines = without.large_points = without.dual_source = false;
        without.max_line_width = without.max_point_size = 1.0f;
        Target t(without);
        Gx g;
        g.scratch = 0x00700000u;
        g.setup();
        logic_ops(t, g, true, "approximated");
        constant_alpha_ways(t, g, false, "approximated");
        lines_and_points(t, g, false, false, "fallback");
        t.finish(g, false);
    }
    {
        // The specialised shaders (each draw's shape compiled in, gx.hpp's shape_of): the same indirect cases.
#if defined(_WIN32)
        _putenv_s("PUNCHOUT_SPECIALIZE_SYNC", "1");
#else
        setenv("PUNCHOUT_SPECIALIZE_SYNC", "1", 1);
#endif
        Target t(gpu);
        Gx g;
        g.scratch = 0x00780000u;
        g.setup();
        indirect(t, g, "specialised");
        t.finish(g, false);
#if defined(_WIN32)
        _putenv_s("PUNCHOUT_SPECIALIZE_SYNC", "");
#else
        unsetenv("PUNCHOUT_SPECIALIZE_SYNC");
#endif
    }
    if (strange) {
        host::strange::end(gpu);
        check(host::strange::state().filled > 20, "graphics memory was filled before use: " + std::to_string(host::strange::state().filled) + " pieces, " +
                                                      std::to_string(host::strange::state().left) + " couldn't be");
    }
    gpu.destroy();
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
