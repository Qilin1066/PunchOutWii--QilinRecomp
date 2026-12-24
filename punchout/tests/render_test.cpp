// The renderer end to end, without the game: GX register writes as a game
// makes them go through the real recorder (punchout/src/recorder.cpp) and
// renderer (renderer.cpp) on a Vulkan device, and the frame copied to the
// external frame buffer is read back and checked pixel by pixel.
//
// Covers what the game's boot screens don't reach: logic ops (with the GPU's
// own and with the blending approximation), line widths and point sizes (and
// their one-pixel fallbacks), Z textures (late and early Z), EFB copies of
// depth, and the RG8/GB8 copy formats; and pictures between two frames
// (Renderer::render_between, Mario Kart's cases). Exit 77 (skipped) without a
// Vulkan 1.3 device.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "gx.hpp"
#include "recorder.hpp"
#include "renderer.hpp"
#include "texture.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/vulkan.hpp"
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

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_failures;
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

// The Vulkan side: render each frame the recorder hands over, read the XFB back.
struct Target {
    host::Gpu& gpu;
    punchout::Renderer renderer;
    Target(host::Gpu& g, unsigned scale = 1) : gpu(g), renderer(g, scale, 1, env_msaa()) {}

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
        const host::Image* x = renderer.render_between(phase);
        return x ? read(x) : std::vector<uint8_t>{};
    }
    std::vector<uint8_t> read(const host::Image* x) {
        vkDeviceWaitIdle(gpu.device);
        if (!x) rt::fatal(nullptr, "render_test: no XFB image");
        const VkImage image = x->image;
        const uint32_t w = x->width, h = x->height;
        host::Buffer buf = host::Buffer::host_visible(gpu, VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = gpu.family;
        VkCommandPool pool;
        vkCreateCommandPool(gpu.device, &pci, nullptr, &pool);
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cmdbuf;
        vkAllocateCommandBuffers(gpu.device, &cai, &cmdbuf);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmdbuf, &bi);
        VkBufferImageCopy r{};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {w, h, 1};
        vkCmdCopyImageToBuffer(cmdbuf, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf.buffer, 1, &r);
        vkEndCommandBuffer(cmdbuf);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmdbuf;
        vkQueueSubmit(gpu.queue, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(gpu.queue);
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
        // ITF_5: the offset from the low 5 bits, bias +1: (0xE7 & 31) + 1 = 8, times 0.5 = 4 texels.
        {"ITF_5, bias +1, the bits above ignored", 0xE7, 128, {512, 0, 0}, {0, 0, 0}, 17, {1, 1, 0, 1}, 110, 72},
        {"ITF_3: the low 3 bits, (0xFE & 7) + 1 = 7, 3.5 texels", 0xFE, 128, {512, 0, 0}, {0, 0, 0}, 17, {3, 1, 0, 1}, 100, 64},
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
    // Bump alpha: the raster colour 5 (GX_ALPHA_BUMP) is the selected channel with the format's
    // offset bits cleared: ITF_8 keeps the top 5 (0xAB: 0xA8), ITF_5 the top 3 (0xAB: 0xA0).
    g.BP(0x00, 1u | (1u << 4) | (1u << 16));
    g.BP(0x28, (1u << 6) | (5u << 7));  // stage 0: map 0, coordinate 0, the bump alpha
    g.color_from(10, 5);
    int bump[2];
    for (uint32_t fmt = 0; fmt < 2; ++fmt) {
        ind_texture(0xAB, 128);
        g.BP(0x10, Ind{fmt, 0, 1}.word());
        bump[fmt] = read(110);
    }
    check(std::abs(bump[0] - 0xA8) <= 2 && std::abs(bump[1] - 0xA0) <= 2, std::string("indirect (") + how +
                                                                             "): the bump alpha from S, masked by the format (" +
                                                                             std::to_string(bump[0]) + " and " + std::to_string(bump[1]) +
                                                                             ", want 168 and 160)");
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
        // The approximation is exact for these (Dolphin's list), and for xor, and and or on 0/255.
        const bool exact = op == 0 || op == 3 || op == 5 || op == 10 || op == 12 || op == 15 || op == 1 || op == 6 || op == 7;
        if (exact_only && !exact) continue;
        quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 255);
        g.BP(0x41, (1u << 1) | (1u << 3) | (op << 12));  // logic op on, colour updates
        quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 0);
        g.BP(0x41, 1u << 3);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        const int r = logic(op, 255, 255), gg = logic(op, 255, 0), b = logic(op, 0, 255);
        check(near(p, r, gg, b), std::string("logic op ") + names[op] + " (" + how + "): " + rgb(p));
    }
}

void lines_and_points(Target& t, Gx& g, bool wide, const char* how) {
    g.BP(0x22, 36u | (60u << 8));                        // lines 6 pixels wide, points 10 pixels
    draw(g, 0xA8, {{100.0f, 200.0f, -0.5f, 255, 255, 255, 255}, {540.0f, 200.0f, -0.5f, 255, 255, 255, 255}});
    draw(g, 0xB8, {{320.0f, 400.0f, -0.5f, 255, 255, 255, 255}});
    g.BP(0x22, 6u | (6u << 8));
    const auto px = t.finish(g);
    const int line = lit(px, 320, 180, 321, 220);   // the line's thickness, down one column
    const int point = lit(px, 300, 380, 340, 420);  // the point's area
    if (wide) {
        check(std::abs(line - 6) <= 1, "a line 6 pixels wide is " + std::to_string(line) + " (" + how + ")");
        check(std::abs(point - 100) <= 21, "a point 10 pixels across covers " + std::to_string(point) + " pixels (" + how + ")");
    } else if (t.renderer.msaa() > 1) {
        // Multisampled, a pixel-wide line or point on the pixels' boundary is shared out between the
        // pixels each side (half to each, or a quarter to four): a pixel's worth of light all the same.
        const double line_light = light(px, 320, 180, 321, 220), point_light = light(px, 300, 380, 340, 420);
        check(std::abs(line_light - 1.0) <= 0.2 && std::abs(point_light - 1.0) <= 0.2,
              std::string("without wide lines and large points, multisampled: a pixel's light each (") + how + "), got " +
                  std::to_string(line_light) + " and " + std::to_string(point_light));
    } else {
        check(line == 1 && point == 1, std::string("without wide lines and large points: 1 pixel each (") + how + "), got " +
                                           std::to_string(line) + " and " + std::to_string(point));
    }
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
    check(std::abs(mover.x - 211.2) < 1.0 && mover.n > 800, "half way, a moving object is half way: x " + num(mover.x) + " (211.2)" + how);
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

// The phase of each picture presented between two frames (interp::phase), as main.cpp's loop
// asks for it.
void phases() {
    interp::set_frame_rate(punchout::FrameRate::display, 120.0);
    const double tick = 1e9 / 60.0;
    check(std::fabs(interp::phase(0, uint64_t(tick / 2)) - 0.5) < 1e-9 && interp::phase(0, uint64_t(tick)) == 1.0,
          "at 120 Hz, the pictures are at phases 1/2 and 1");
    check(interp::phase(0, uint64_t(3 * tick)) == 1.0 && interp::phase(1000, 0) == 1.0 / 64.0, "phases stay between 1/64 and 1");
    interp::set_frame_rate(punchout::FrameRate::display, 144.0);
    check(std::fabs(interp::phase(0, uint64_t(tick * 0.3)) - 0.3) < 1e-6, "at 144 Hz, where the time says");
    check(!interp::between_frames(), "without the tagged loader in the build, no pictures between are offered");
    interp::set_frame_rate(punchout::FrameRate::original, 0);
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

}  // namespace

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
    if (argc >= 2 && std::strcmp(argv[1], "--scaled-copy-test") == 0) {
        scaled_copy_filter(gpu);
        gpu.destroy();
        return g_failures ? 1 : 0;
    }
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
        lines_and_points(t, g, gpu.wide_lines && gpu.large_points, "the GPU's");
        clear_after_lines(t, g);
        wild_viewports(t, g);
        strips_and_lists(t, g);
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
        phases();
        t.finish(g, false);  // everything this renderer's textures are in, drawn by it
    }
    {
        // As on a GPU without the optional features (Apple's, through MoltenVK).
        host::Gpu without = gpu;
        without.logic_op = without.wide_lines = without.large_points = false;
        without.max_line_width = without.max_point_size = 1.0f;
        Target t(without);
        Gx g;
        g.scratch = 0x00700000u;
        g.setup();
        logic_ops(t, g, true, "approximated");
        lines_and_points(t, g, false, "fallback");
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
    gpu.destroy();
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
