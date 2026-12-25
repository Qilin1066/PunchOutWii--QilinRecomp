// The host layer's small rules that need no window, device or controller: which graphics card draws, what
// the log says of frames that don't arrive, how long a lost surface is tried again, whether a compute pass
// fits a device, the present mode, the first window's size, Linux's list of controllers, a sleep.
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "qilin/host/card_choice.hpp"
#include "qilin/host/compute_limits.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/linux_pads.hpp"
#include "qilin/host/show_watch.hpp"
#include "qilin/host/surface_losses.hpp"
#include "qilin/host/vulkan.hpp"
#include "qilin/host/sleep_watch.hpp"

namespace {
int failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++failures;
    std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)
}  // namespace

int main() {
    // Linux's list of input devices: a gamepad, and a keyboard that says it is a joystick too.
    {
        const auto pads = qilin::host::listed_pads(
            "I: Bus=0003 Vendor=045e Product=028e Version=0114\nN: Name=\"Microsoft X-Box 360 pad\"\nH: Handlers=event7 js0 \n"
            "B: EV=20000b\nB: KEY=7cdb000000000000 0 0 0 0\n\n"
            "I: Bus=0003 Vendor=1b1c Product=1b13 Version=0111\nN: Name=\"A \"gaming\" keyboard\"\nH: Handlers=sysrq kbd event3 js1 \n"
            "B: KEY=1000000000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n\n"
            "I: Bus=0003 Vendor=046d Product=c52b Version=0111\nN: Name=\"A mouse\"\nH: Handlers=mouse0 event5 \nB: KEY=ffff0000 0 0 0 0\n");
        CHECK(pads.size() == 1 && pads[0].name == "Microsoft X-Box 360 pad" && pads[0].event == "event7");
        CHECK(qilin::host::listed_pads("").empty());
    }
    // Frames that don't reach the window: said after three seconds, and when they do again.
    {
        using qilin::host::ShowWatch;
        const auto at = [](int ms) { return ShowWatch::Time{} + std::chrono::hours(1) + std::chrono::milliseconds(ms); };
        ShowWatch w;
        CHECK(w.shown(at(0)).empty() && w.missed(at(10), "x").empty() && w.shown(at(20)).empty());
        CHECK(w.missed(at(100), "x").empty() && !w.remake(at(2000)) && w.remake(at(2100)) && !w.remake(at(2200)));
        CHECK(!w.missed(at(3200), "x").empty() && w.missed(at(3300), "x").empty() && !w.remake(at(6000)) && w.remake(at(6100)));
        CHECK(w.shown(at(7100)) == "frames reach the window again, after 7.0 s");
        (void)w.missed(at(8000), "x"), w.idle();
        CHECK(w.missed(at(20000), "x").empty());  // minimised meanwhile: counted from here
        int said = 0;
        for (int i = 0; i < 60; ++i) said += !w.made_again(at(30000 + i * 16), "out of date").empty();
        for (int i = 0; i < 60; ++i) said += !w.made_again(at(60000 + i * 1000), "ok").empty();
        CHECK(said == 1);
    }
    {
        const auto pass = [](uint32_t x, uint32_t y, uint32_t z, uint32_t capability) {
            return std::vector<uint32_t>{0x07230203, 0x10300, 0, 9, 0, 2u << 16 | 17, 1, 2u << 16 | 17, capability, 6u << 16 | 16, 1, 17, x, y, z};
        };
        VkPhysicalDeviceLimits least{};
        least.maxPerStageDescriptorStorageImages = 4, least.maxComputeWorkGroupInvocations = 128;
        least.maxComputeWorkGroupSize[0] = least.maxComputeWorkGroupSize[1] = 128, least.maxComputeWorkGroupSize[2] = 64;
        CHECK(qilin::host::compute_lacks(pass(8, 8, 1, 1), 4, least, 0).empty());
        CHECK(!qilin::host::compute_lacks(pass(8, 8, 1, 1), 5, least, 0).empty());
        CHECK(!qilin::host::compute_lacks(pass(256, 1, 1, 1), 1, least, 0).empty());
        CHECK(!qilin::host::compute_lacks(pass(16, 16, 1, 1), 1, least, 0).empty());  // 256 in all
        CHECK(!qilin::host::compute_lacks(pass(8, 8, 1, 63), 1, least, VK_SUBGROUP_FEATURE_BASIC_BIT).empty());
        CHECK(qilin::host::compute_lacks(pass(8, 8, 1, 63), 1, least, VK_SUBGROUP_FEATURE_ARITHMETIC_BIT).empty());
        least.maxPerStageDescriptorStorageImages = 12, least.maxComputeWorkGroupInvocations = least.maxComputeWorkGroupSize[0] = 256;
        CHECK(qilin::host::compute_lacks(pass(256, 1, 1, 1), 12, least, 0).empty());
    }
    // The graphics card: the best, two of one make told apart, one that won't start left out.
    {
        using qilin::host::Card;
        std::vector<Card> cards(4);
        cards[0].name = "llvmpipe", cards[0].software = true, cards[0].score = 1, cards[0].id[0] = 1;
        cards[1].name = "Built-in", cards[1].score = 3, cards[1].id[0] = 2;
        cards[2].name = "Big", cards[2].score = 4, cards[2].id[0] = 3;
        cards[3].name = "Big", cards[3].score = 4, cards[3].id[0] = 4;
        qilin::host::label_cards(cards);
        CHECK(cards[0].label == "llvmpipe" && cards[2].label == "Big" && cards[3].label == "Big (2)");
        CHECK(qilin::host::choose_card(cards, "") == 2 && qilin::host::choose_card(cards, "Big (2)") == 3);
        CHECK(qilin::host::choose_card(cards, "gone") == 2 && qilin::host::choose_card(cards, "llvmpipe") == 0);
        cards[2].score = cards[3].score = 0;  // (their driver won't start)
        CHECK(qilin::host::choose_card(cards, "Big") == 1);
        cards[1].score = 0;
        CHECK(qilin::host::choose_card(cards, "") == 0);
        cards[0].score = 0;
        CHECK(qilin::host::choose_card(cards, "") == -1);
    }
    // The driver refusing something: how long, without a break in the asking.
    {
        using qilin::host::FailingFor;
        const auto when = [](int ms) { return FailingFor::Time{} + std::chrono::hours(1) + std::chrono::milliseconds(ms); };
        FailingFor f;
        CHECK(f.failed(when(0)).count() == 0 && f.failed(when(1500)) == std::chrono::milliseconds(1500));
        CHECK(f.failed(when(3400)) == std::chrono::milliseconds(3400));
        CHECK(f.failed(when(60000)).count() == 0);  // (a minute away from the game isn't a minute of refusals)
        CHECK(f.failed(when(61000)) == std::chrono::seconds(1));
        f.worked();
        CHECK(f.failed(when(61500)).count() == 0);
    }
    // A surface lost again and again: at once five times, then with pauses, for half a minute.
    {
        using qilin::host::SurfaceLosses;
        const auto at = [](int ms) { return SurfaceLosses::Time{} + std::chrono::hours(1) + std::chrono::milliseconds(ms); };
        SurfaceLosses s;
        for (int i = 0; i < 5; ++i) CHECK(s.lost(at(i)) == SurfaceLosses::Next::again);
        CHECK(s.lost(at(10)) == SurfaceLosses::Next::wait && s.lost(at(4000)) == SurfaceLosses::Next::wait);
        for (int ms = 8000; ms <= 30000; ms += 4000) CHECK(s.lost(at(ms)) == SurfaceLosses::Next::wait);
        CHECK(s.lost(at(31000)) == SurfaceLosses::Next::give_up);
        SurfaceLosses slept;
        for (int i = 0; i < 6; ++i) (void)slept.lost(at(i));
        CHECK(slept.lost(at(3600000)) == SurfaceLosses::Next::again);  // (the PC slept in between)
        s.shown();
        CHECK(s.lost(at(31001)) == SurfaceLosses::Next::again);
    }
    // The present mode: FIFO with vsync; without, immediate on a variable-refresh display (mailbox turns it off).
    {
        using qilin::host::present_mode;
        constexpr VkPresentModeKHR fifo = VK_PRESENT_MODE_FIFO_KHR, mailbox = VK_PRESENT_MODE_MAILBOX_KHR, immediate = VK_PRESENT_MODE_IMMEDIATE_KHR;
        CHECK(present_mode({fifo, mailbox, immediate}, true, false) == fifo && present_mode({fifo, mailbox, immediate}, true, true) == fifo);
        CHECK(present_mode({fifo, mailbox, immediate}, false, false) == mailbox && present_mode({fifo, mailbox, immediate}, false, true) == immediate);
        CHECK(present_mode({fifo, mailbox}, false, true) == mailbox && present_mode({fifo, immediate}, false, false) == immediate);
        CHECK(present_mode({fifo}, false, false) == fifo);
    }
    // The first window: as asked where it fits, else at most nine tenths of the free area, its shape kept.
    {
        const auto same = [](qilin::host::WindowSize s, uint32_t w, uint32_t h) { return s.width == w && s.height == h; };
        CHECK(same(qilin::host::first_window(1280, 720, 1920, 1040), 1280, 720) && same(qilin::host::first_window(1280, 720, 0, 0), 1280, 720));
        const auto small = qilin::host::first_window(1280, 720, 911, 472);
        CHECK(small.width <= 819 && small.height <= 424 && small.height >= 420);
        CHECK(same(qilin::host::first_window(1280, 720, 200, 100), 320, 240));
    }
    // A turned surface (Android): the window's way round, where the surface allows it.
    {
        const auto turned = [](VkExtent2D e, int w, int h, VkSurfaceTransformFlagBitsKHR t, VkExtent2D most = {4096, 4096}) {
            return qilin::host::turned_extent(e, w, h, t, most);
        };
        const VkExtent2D a = turned({1080, 2400}, 2400, 1080, VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR);
        const VkExtent2D b = turned({2400, 1080}, 2400, 1080, VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR);
        const VkExtent2D c = turned({1080, 2400}, 2400, 1080, VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
        const VkExtent2D d = turned({1080, 2400}, 2400, 1080, VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR, {1080, 2400});
        CHECK(a.width == 2400 && a.height == 1080 && b.width == 2400 && b.height == 1080 && c.width == 1080 && d.width == 1080);
    }
    // Other programs' overlay layers, by name.
    CHECK(qilin::host::Gpu::overlay_layer("VK_LAYER_VALVE_steam_overlay") && !qilin::host::Gpu::overlay_layer("VK_LAYER_KHRONOS_validation"));
    // The computer slept: from the two clocks' difference.
    {
        qilin::host::SleepWatch w;
        CHECK(!w.woke(5000) && !w.woke(5016) && w.woke(65000) && !w.woke(65010) && !w.woke(-1) && !w.woke(200000));
        const int64_t a = qilin::host::slept_ms(), b = qilin::host::slept_ms();
        CHECK(a >= -1000 && b - a < 1000);
    }
    if (!failures) std::puts("host rules test: passed");
    return failures ? 1 : 0;
}
