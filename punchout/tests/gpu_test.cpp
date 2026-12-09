// The GPU's front end (punchout/src/gpu.cpp) without the game: commands written to the
// write-gather pipe and the command processor's registers as GX writes them, decoded
// on the GPU thread as in a game.
//
// A display list begun in the memory of one the GPU thread hasn't reached yet: the
// GPU thread is held up behind full frames (the renderer hasn't taken them), the
// guest calls a list, then builds another in the same memory at once. The GPU thread
// must still decode the list that was called (on the console the GPU has read it
// long before), not the new one: RFL (linked by this game) rebuilds Miis' shape lists
// this way, and in Wii Sports Resort the decoder read a half-built list and lost its place.
//
// punchout_gpu_test --call-past-memory: a call whose end lies past 4 GB stops naming it.
//
// punchout_gpu_test --bench-dff <file.dff> [times]: punchout --bench-record without the game (the
// recorder's cost on a captured frame; PUNCHOUT_PROFILE=<file> samples it as in the game).
// punchout_gpu_test --render-dff <file.dff> <out.ppm> [loops]: punchout --render-dff without the game
// (main.cpp's steps), for checking that a recorder change leaves the pictures as they were.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

#include "gpu.hpp"
#include "boot.hpp"
#include "gx.hpp"
#include "hw.hpp"
#include "os.hpp"
#include "profile.hpp"
#include "recorder.hpp"
#include "renderer.hpp"
#include "video.hpp"
#include "qilin/host/display.hpp"
#include "qilin/rt/cpu.hpp"
#include "qilin/rt/system.hpp"

namespace rt = qilin::rt;

// The pixel engine's interrupt handler the test installs, as GX's: it reads the token register and
// acknowledges its interrupt.
constexpr uint32_t kPeHandler = 0x80001000u;
std::vector<uint32_t> g_handled, g_tokens;  // the interrupts the handler ran for; the token it read each time
void pe_handler(qilin::rt::Cpu& c) {
    const uint32_t n = c.r[3];
    g_handled.push_back(n);
    g_tokens.push_back(qilin::rt::read16(c, 0xCC00100Eu));
    qilin::rt::write16(c, 0xCC00100Au, 3u | (n == 18 ? 4u : 8u));
}

namespace qilin::gen {  // no lifted code but the handler
extern const ::qilin::rt::FunctionEntry kFunctions[] = {{kPeHandler, pe_handler}};
extern const unsigned kFunctionCount = 1;
extern const ::qilin::rt::ReplacedEntry kReplaced[] = {{0, nullptr, false}};
extern const unsigned kReplacedCount = 0;
}  // namespace qilin::gen

namespace {

constexpr uint32_t kPipe = 0xCC008000u, kCpControl = 0xCC000002u;
constexpr uint32_t kList = 0x80300000u, kPositions = 0x80310000u, kNormals = 0x80311000u;

int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

void byte(rt::Cpu& c, uint32_t v) { rt::write8(c, kPipe, v); }
void word(rt::Cpu& c, uint32_t v) { rt::write32(c, kPipe, v); }
void cp(rt::Cpu& c, uint32_t reg, uint32_t value) { byte(c, 0x08), byte(c, reg), word(c, value); }
void bp(rt::Cpu& c, uint32_t reg, uint32_t value) { byte(c, 0x61), word(c, reg << 24 | (value & 0xFFFFFF)); }
void flush(rt::Cpu& c) { for (int i = 0; i < 32; ++i) byte(c, 0); }  // as GXFlush: a burst of NOPs

// A display list of one triangle strip of `count` vertices (a position and a normal index each), in 32 bytes.
void write_list(uint32_t at, unsigned count) {
    uint8_t list[32] = {0x98, 0, uint8_t(count)};
    for (unsigned i = 0; i < count; ++i) list[3 + 2 * i] = list[4 + 2 * i] = uint8_t(i);
    std::memcpy(rt::guest_ptr(at), list, sizeof list);
}

// --render-dff: the frame replayed through the recorder, drawn, shown a pixel for a pixel (in the
// middle of the 1280x720 read back) and written.
int render_dff(const char* path, const char* out, unsigned loops) {
    qilin::host::Display::Options o;
    o.title = "punchout_gpu_test";
    o.headless = true;
    o.picture.scaling = qilin::host::Scaling::integer;
    o.picture.smooth = false;
    qilin::host::Display display(o);
    unsigned scale = 1;
    if (const char* e = std::getenv("PUNCHOUT_SCALE")) scale = static_cast<unsigned>(std::clamp(std::atoi(e), 1, 8));
    punchout::Renderer renderer(display.gpu(), scale, 1);
    renderer.set_true_color(std::getenv("PUNCHOUT_TRUE_COLOR") != nullptr);
    uint32_t shown_w = 0, shown_h = 0;
    punchout::replay_dff(path, loops, [&](punchout::gx::Frame& f) {
        f.captured = true;
        renderer.render(f);
        for (const auto& copy : f.copies)
            if (const qilin::host::Image* x = copy.to_xfb ? renderer.xfb(copy.dest) : nullptr) {
                shown_w = x->width / scale, shown_h = x->height / scale;
                display.present_image(x->image, x->view, x->width, x->height, float(shown_w) / float(shown_h), shown_h);
            }
    });
    if (!shown_w || shown_w > 1280 || shown_h > 720) {
        std::printf("FAIL --render-dff: %s has no picture that fits\n", path);
        return 1;
    }
    const std::vector<uint8_t> px = display.read_back();
    FILE* fp = std::fopen(out, "wb");
    if (!fp) {
        std::printf("FAIL --render-dff: %s can't be written\n", out);
        return 1;
    }
    std::fprintf(fp, "P6\n%u %u\n255\n", shown_w, shown_h);
    const uint32_t x0 = (1280 - shown_w) / 2, y0 = (720 - shown_h) / 2;
    for (uint32_t y = 0; y < shown_h; ++y)
        for (uint32_t x = 0; x < shown_w; ++x) std::fwrite(&px[(size_t(y0 + y) * 1280 + x0 + x) * 4], 1, 3, fp);
    std::fclose(fp);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    rt::init({std::span(qilin::gen::kFunctions, qilin::gen::kFunctionCount),
              std::span(qilin::gen::kReplaced, qilin::gen::kReplacedCount)});
    punchout::init_hardware();
    punchout::gx::set_rendering(true);  // frames are queued for a renderer, two at most
    if (argc >= 3 && (std::strcmp(argv[1], "--bench-dff") == 0 || std::strcmp(argv[1], "--render-dff") == 0)) {
        punchout::start_profiler();  // (PUNCHOUT_PROFILE)
        const int code = std::strcmp(argv[1], "--bench-dff") == 0
                             ? punchout::bench_recording(argv[2], argc >= 4 ? unsigned(std::max(1, std::atoi(argv[3]))) : 200)
                         : argc >= 4 ? render_dff(argv[2], argv[3], argc >= 5 ? unsigned(std::max(1, std::atoi(argv[4]))) : 1)
                                     : 2;
        std::fflush(nullptr);
        std::_Exit(code);  // (the GPU thread is waiting, and exit's destructors would wait for it)
    }
    rt::Cpu c = rt::new_cpu();
    rt::write16(c, kCpControl, 0x10);  // the command processor reads the CPU's FIFO

    // punchout_gpu_test --call-past-memory: a display list call whose end lies past 4 GB (a stream the
    // decoder has lost its place in) stops naming it (CMake expects the message), where the bounds'
    // sum wrapped to a small number and the decoder read on past MEM2.
    if (argc >= 2 && std::strcmp(argv[1], "--call-past-memory") == 0) {
        byte(c, 0x40), word(c, 0x10000000u), word(c, 0x70000000u);  // MEM2's start, 1.75 GB
        flush(c);
        punchout::catch_up_gpu();
        std::printf("FAIL the call was decoded\n");
        return 1;
    }

    // Vertices: a position and a normal index (CP 50), floats (VAT 0); their arrays.
    cp(c, 0x50, 0x1400), cp(c, 0x60, 0), cp(c, 0x70, 0x1009), cp(c, 0x80, 0), cp(c, 0x90, 0);
    cp(c, 0xA0, kPositions & 0x1FFFFFFFu), cp(c, 0xB0, 12), cp(c, 0xA1, kNormals & 0x1FFFFFFFu), cp(c, 0xB1, 12);
    bp(c, 0x49, 0), bp(c, 0x4A, (15u << 10) | 15u);  // a 16x16 copy source
    // Three frames: the renderer takes none for now, so the GPU thread waits at the third.
    for (int i = 0; i < 3; ++i) bp(c, 0x52, 1u << 14);
    std::atomic<bool> renderer_on{false}, stop{false};
    std::thread renderer([&] {
        while (!renderer_on.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        while (!stop.load())
            if (auto f = punchout::gx::next_frame(5)) punchout::gx::recycle_frame(std::move(f));
    });

    write_list(kList, 3);
    const punchout::Stats before = punchout::gpu_stats();
    byte(c, 0x40), word(c, kList & 0x1FFFFFFFu), word(c, 32);  // GXCallDisplayList
    flush(c);
    // The renderer takes the frames a while later: until then the GPU thread hasn't reached the call.
    std::thread later([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        renderer_on.store(true);
    });
    // GXBeginDisplayList at the list's memory: the command processor no longer reads the CPU's
    // FIFO, and the new list is written over the old one.
    rt::write16(c, kCpControl, 0x00);
    write_list(kList, 5);
    rt::write16(c, kCpControl, 0x10);  // GXEndDisplayList
    punchout::catch_up_gpu();
    const punchout::Stats after = punchout::gpu_stats();
    check(after.display_lists - before.display_lists == 1, "the display list called is decoded once");
    check(after.vertices - before.vertices == 3, "and as it was when it was called (3 vertices, not the new list's 5)");

    // A vertex colour in format 6 or 7, which GX doesn't define: four bytes, as the recorder reads it
    // (as RGBA8). The decoder took none, and lost its place in the vertices after the first.
    cp(c, 0x50, (1u << 9) | (1u << 13));  // position and colour 0, inline
    for (uint32_t format = 6; format < 8; ++format) {
        cp(c, 0x71, 1u | (4u << 1) | (format << 14));  // VAT 1: xyz floats, the colour in `format`
        byte(c, 0x91), byte(c, 0), byte(c, 3);         // triangles in VAT 1, three vertices
        for (int v = 0; v < 3; ++v) word(c, 0x3F800000u), word(c, 0x3F800000u), word(c, 0xBF000000u), word(c, 0xFF8040FFu);
    }
    flush(c);
    punchout::catch_up_gpu();
    const punchout::Stats colors = punchout::gpu_stats();
    check(colors.draws - after.draws == 2 && colors.vertices - after.vertices == 6,
          "vertex colours in the undefined formats 6 and 7 take four bytes (two primitives of 3 vertices)");

    // The pixel engine's interrupts are levels until GX acknowledges them, as on the console: two
    // tokens and two draw-dones that arrive before one poll make one token and one finish interrupt
    // (the handler reads the later token once), not one each; after the acknowledgement the next
    // token raises again.
    const auto native = [](const char* name) {
        for (const rt::Provided& p : punchout::os_replacements())
            if (std::strcmp(p.name, name) == 0) return p.fn;
        std::printf("FAIL no %s\n", name);
        std::exit(1);
    };
    c.r[1] = 0x80200000u;  // a stack for the handler
    for (uint32_t n : {18u, 19u}) c.r[3] = n, c.r[4] = kPeHandler, native("__OSSetInterruptHandler")(c);
    c.r[3] = (0x80000000u >> 18) | (0x80000000u >> 19), native("__OSUnmaskInterrupts")(c);
    rt::write16(c, 0xCC00100Au, 0xF);  // both interrupts on, both acknowledged (as GXInit)
    const auto pe_round = [&](std::initializer_list<std::pair<uint32_t, uint32_t>> writes) {
        for (const auto& [reg, value] : writes) bp(c, reg, value);
        flush(c);
        punchout::catch_up_gpu();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));  // (past the GPU's latency)
        punchout::deliver_interrupts_idle(c);
    };
    pe_round({{0x48, 0x1111}, {0x48, 0x2222}, {0x45, 2}, {0x45, 2}});
    check(g_handled == std::vector<uint32_t>{18, 19} && g_tokens[0] == 0x2222,
          "two tokens and two draw-dones in one poll: one token interrupt (reading the later token) and one finish interrupt");
    pe_round({{0x48, 0x3333}});
    check(g_handled.size() == 3 && g_handled[2] == 18 && g_tokens[2] == 0x3333, "after the acknowledgement the next token raises again");

    // The video interface as the SDK's shadow registers: VISetNextFrameBuffer, VISetBlack and
    // VIConfigure reach the screen at the retrace after VIFlush, not before (VIFlush copies them
    // and sets its flush flag, the retrace interrupt applies them).
    const auto vi = [](const char* name) {
        for (const rt::Provided& p : punchout::vi_replacements())
            if (std::strcmp(p.name, name) == 0) return p.fn;
        std::printf("FAIL no %s\n", name);
        std::exit(1);
    };
    uint64_t sequence = 0;
    uint32_t xfb = 0, width = 0, height = 0;
    const auto shown = [&] {  // the frame buffer the next retrace shows
        std::this_thread::sleep_for(std::chrono::milliseconds(20));  // past a retrace's time
        punchout::deliver_interrupts_idle(c);
        return punchout::take_xfb(&sequence, 1000, xfb, width, height) ? xfb : 0xFFFFFFFFu;
    };
    constexpr uint32_t kMode = 0x80320000u, kFbA = 0x80400000u, kFbB = 0x80500000u;
    rt::poke16(kMode + 4, 640), rt::poke16(kMode + 8, 480);  // fbWidth, xfbHeight
    vi("VIInit")(c);
    c.r[3] = kMode, vi("VIConfigure")(c);
    c.r[3] = kFbA, vi("VISetNextFrameBuffer")(c);
    c.r[3] = 0, vi("VISetBlack")(c);
    check(shown() == 0, "before VIFlush the picture stays black");
    vi("VIFlush")(c);
    check(shown() == kFbA && width == 640 && height == 480, "the retrace after VIFlush shows the frame buffer, at the mode's size");
    c.r[3] = kFbB, vi("VISetNextFrameBuffer")(c);
    check(shown() == kFbA, "a frame buffer set without VIFlush isn't shown");
    vi("VIFlush")(c);
    check(shown() == kFbB, "until it is flushed");

    stop.store(true);
    later.join();
    renderer.join();
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
