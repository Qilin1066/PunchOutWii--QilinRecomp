// Frames from the guest to the window (video.hpp).
//
// VI names an external frame buffer; the renderer's EFB copy to that address
// is shown (main.cpp). Without one (no renderer, or a frame buffer the CPU
// wrote), the frame buffer in guest memory is converted on the CPU: YUV
// 4:2:2 (Y0 U Y1 V per pair of pixels, BT.601 studio range).
#include "video.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

#include "gx.hpp"
#include "qilin/rt/system.hpp"

namespace punchout {
namespace rt = qilin::rt;

namespace {
std::mutex g_lock;
std::condition_variable g_cv;
uint64_t g_sequence = 0;
std::atomic<uint64_t> g_sequence_seen{0};  // g_sequence, for xfb_sequence
uint32_t g_xfb = 0, g_width = 0, g_height = 0;

uint8_t clamp(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }
}  // namespace

void show_frame(uint32_t xfb, uint32_t width, uint32_t height) {
    {
        std::lock_guard l(g_lock);
        g_xfb = xfb;
        g_width = width;
        g_height = height;
        ++g_sequence;
        g_sequence_seen.store(g_sequence, std::memory_order_release);
    }
    g_cv.notify_one();
    // The main thread may be waiting for the renderer's next frame, not for this (main.cpp): it
    // shows this picture now, not when a frame comes or its wait ends (up to 4 ms later).
    gx::wake_frame_waiter();
}

uint64_t xfb_sequence() { return g_sequence_seen.load(std::memory_order_acquire); }

bool take_xfb(uint64_t* sequence, unsigned timeout_ms, uint32_t& xfb, uint32_t& width, uint32_t& height) {
    std::unique_lock l(g_lock);
    if (!g_cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return g_sequence != *sequence; })) return false;
    *sequence = g_sequence;
    xfb = g_xfb;
    width = g_width;
    height = g_height;
    return true;
}

bool take_frame(uint64_t* sequence, unsigned timeout_ms, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    uint32_t xfb;
    {
        std::unique_lock l(g_lock);
        if (!g_cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return g_sequence != *sequence; })) return false;
        *sequence = g_sequence;
        xfb = g_xfb;
        width = g_width;
        height = g_height;
    }
    const uint32_t va = (xfb & 0x3FFFFFFFu) | 0x80000000u;  // physical or uncached: the cached view
    // The VI fetches each line at the frame buffer's stride, its width rounded up to 16 pixels (the
    // VI's HSW register counts 32-byte units): a width that isn't a multiple of 16 was read as packed
    // lines, slanting the picture.
    const uint32_t stride = ((width + 15) & ~15u) * 2;
    // (The size is the game's render mode's, up to 65535 each way: read only inside MEM1 or MEM2.)
    const uint64_t end = uint64_t{va} + uint64_t{stride} * (height ? height - 1 : 0) + uint64_t{width} * 2;
    const bool in_memory = end <= 0x81800000u || (va >= 0x90000000u && end <= 0x94000000u);
    if (xfb && width && height && !(width % 2) && !in_memory) {
        // (A frame buffer past the end of memory: shown black and said once, where it stopped the game.)
        static std::atomic<bool> said{false};
        if (!said.exchange(true))
            rt::log("VI shows a %ux%u frame buffer at %08X: it runs past the end of the console's memory (shown black)", width, height, xfb);
    }
    if (xfb == 0 || width == 0 || height == 0 || width % 2 || !in_memory) {  // black
        width = width ? width : 640;
        height = height ? height : 480;
        rgba.assign(size_t{width} * height * 4, 0);
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        return true;
    }
    rgba.resize(size_t{width} * height * 4);
    uint8_t* out = rgba.data();
    for (uint32_t line = 0; line < height; ++line) {
        const uint8_t* src = rt::guest_ptr(va + line * stride);
        for (uint32_t i = 0; i < width; i += 2, src += 4, out += 8) {
            const int u = src[1] - 128, v = src[3] - 128;
            for (int k = 0; k < 2; ++k) {
                const int y = 298 * (src[2 * k] - 16);  // 1.164 in 8.8
                out[4 * k] = clamp((y + 409 * v + 128) >> 8);
                out[4 * k + 1] = clamp((y - 100 * u - 208 * v + 128) >> 8);
                out[4 * k + 2] = clamp((y + 516 * u + 128) >> 8);
                out[4 * k + 3] = 255;
            }
        }
    }
    return true;
}

}  // namespace punchout
