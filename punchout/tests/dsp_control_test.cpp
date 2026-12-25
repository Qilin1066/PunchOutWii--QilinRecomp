// The DSP's boot and control in a Wii project's dsp.cpp, as the console's OS and DSP library drive
// them: the control register, the mailboxes and the ROM's loader. One text for the four projects:
// DSP_TEST_GAME is the project's namespace (fit, party, rp, punchout). AX is this test's own (ax.cpp is
// not linked). No game data, no host device.
//
// With an argument it does one thing that must stop with a message, and exits with 1 if it did not
// stop by itself: name (not a parameter's name), parameter (an unknown one), place (instruction memory other
// than 0), data (data memory to load), program (a microcode AX does not know).
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "audio.hpp"
#include "hw.hpp"
#include "os.hpp"

#ifndef DSP_TEST_GAME
#define DSP_TEST_GAME punchout
#endif
namespace game = DSP_TEST_GAME;
namespace rt = qilin::rt;

namespace {
uint64_t now = 1000;
std::vector<game::MmioRange> ranges;
std::vector<std::function<void(rt::Cpu&)>> pending;
std::vector<uint32_t> ax_mails;
int dsp_interrupts = 0, failures = 0;
constexpr uint32_t kImage = 0x00100000, kBytes = 64;
constexpr uint16_t kReset = 1, kHalt = 4, kDspFlag = 0x80, kDspEnable = 0x100, kInitCode = 0x400, kInit = 0x800;

uint32_t image_hash() {  // of the bytes 1, 4, 7, ...
    uint32_t h = 0;
    for (uint32_t i = 0; i < kBytes; ++i) h ^= (3 * i + 1) & 0xFF, h = (h << 3) | (h >> 29);
    return h;
}
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
void deliver(rt::Cpu& c) {
    const auto work = std::exchange(pending, {});
    for (const auto& w : work) w(c);
}
}  // namespace

namespace DSP_TEST_GAME {
void map_mmio(const MmioRange& range) { ranges.push_back(range); }
void post_interrupt(std::function<void(rt::Cpu&)> work) { pending.push_back(std::move(work)); }
void add_timer_source(std::function<void()>, std::function<uint64_t()>, bool) {}
uint64_t time_base() { return now; }
void note_register_change(uint64_t) {}
void note_deadline(uint64_t) {}
uint32_t interrupt_mask() { return 0; }
void raise_interrupt(uint32_t) {}  // (the audio interface's: not under test)
bool call_interrupt_handler(rt::Cpu& c, uint32_t n) {
    if (n == 7) ++dsp_interrupts;
    ranges[0].write(c, 0xCC00500A, kInit | kDspEnable | kDspFlag, 2);  // acknowledged
    return true;
}
namespace ax {
bool known(uint32_t hash) { return hash == image_hash(); }
void start(uint32_t) { dsp::push_mail(0xDCD10000, true); }
void mail(rt::Cpu&, uint32_t mail) {
    ax_mails.push_back(mail);
    if (mail == 0xCDD10002) dsp::reset_to_rom();
    if (mail == 0xCDD10003) dsp::push_mail(0xDCD10002, false), dsp::push_mail(0xDCD10003, true);
}
}  // namespace ax
}  // namespace DSP_TEST_GAME

int main(int argc, char** argv) {
    rt::init({{}, {}});
    auto c = rt::new_cpu();
    game::init_audio();
    const auto write = [&](uint32_t offset, uint32_t v) { ranges[0].write(c, 0xCC005000 + offset, v, 2); };
    const auto read = [&](uint32_t offset) { return ranges[0].read(c, 0xCC005000 + offset, 2); };
    const auto control = [&](uint32_t v) { write(0x0A, v); };
    const auto mail_waits = [&] { return (read(0x04) & 0x8000) != 0; };
    const auto take_mail = [&] {
        const uint32_t high = read(0x04);
        return (high << 16) | read(0x06);
    };
    const auto send = [&](uint32_t mail) { write(0x00, mail >> 16), write(0x02, mail & 0xFFFF); };
    const auto pair = [&](uint32_t name, uint32_t value) { send(name), send(value); };
    const auto tell_image = [&](uint32_t bytes) {
        pair(0x80F3A001, kImage), pair(0x80F3C002, 0), pair(0x80F3A002, bytes), pair(0x80F3B002, 0);
    };
    for (uint32_t i = 0; i < kBytes; i += 2)
        rt::poke16(0x80000000 + kImage + i, static_cast<uint16_t>((((3 * i + 1) & 0xFF) << 8) | ((3 * i + 4) & 0xFF)));

    if (argc > 1) {
        const std::string what = argv[1];
        control(kInit);
        if (what == "name") send(0x12345678);                                           // "12345678"
        if (what == "parameter") pair(0x80F3D002, 5);                                   // "80F3D002"
        if (what == "place") pair(0x80F3C002, 0x0123);                                  // "00000123"
        if (what == "data") pair(0x80F3B002, 0x0456);                                   // "00000456"
        if (what == "program") tell_image(kBytes - 2), pair(0x80F3D001, 0x0010);  // "62 bytes at 00100000"
        std::printf("FAIL %s did not stop\n", what.c_str());
        return 1;
    }

    // The OS's start, as libogc's system.c has it (without the copies into ARAM, which the Wii lacks).
    control(0x8AC), control(0x8AC | kReset);
    check(read(0x0A) == (kInit | kHalt), "a reset is over at once; the DSP stays halted");
    write(0x00, 0);
    check(!mail_waits(), "a halted DSP has sent no mail");
    (void)read(0x06);
    control(read(0x0A) & ~uint32_t{kInit});
    check((read(0x0A) & (kInitCode | kInit)) == kInitCode, "init falling sets the init code bit");
    now += game::kTimerHz / 1000;
    check(!(read(0x0A) & kInitCode), "which clears by itself");
    check(!mail_waits(), "the test program is still halted");
    control(read(0x0A) & ~uint32_t{kHalt});
    check(mail_waits() && take_mail() == 0x80544348, "let go, it has sent its mail by the next read");
    check(!mail_waits() && take_mail() == 0x00544348, "a mail taken waits no more; the box still shows it");
    control(read(0x0A) | kHalt), control(0x8AC), control(0x8AC | kReset);
    check(!(read(0x0A) & kReset), "the reset at the end of the start is over at once");

    // The OS's stop.
    control(kInit | kHalt), write(0x36, 0);
    now += game::kTimerHz / 1000;
    check(!(read(0x0A) & (kInitCode | 0x200)), "nothing for the stop to wait for");
    control(0x8AC), write(0x00, 0);
    check(!mail_waits(), "no mail at the stop");
    control(0x8AC | kReset);
    check(!(read(0x0A) & kReset), "the reset at the stop is over at once");

    // The loader's greeting, and its mails.
    control(kInit);
    check(mail_waits() && take_mail() == 0x8071FEED, "the loader greets when it is let go");
    control(kInit);
    check(!mail_waits(), "it greets once");
    control(kInit | kReset);
    check(mail_waits(), "a reset with the DSP running greets again");
    control(kInit | kHalt | kReset);
    check(!mail_waits(), "a reset takes a waiting greeting away, and halted there is no other");
    control(kInit);
    check(take_mail() == 0x8071FEED, "the greeting after that reset");
    tell_image(kBytes);
    check(!mail_waits() && !(read(0x00) & 0x8000), "the loader takes its parameters and answers nothing");
    send(0x80F3A001);
    control(kInit | kReset | kDspEnable);
    check(take_mail() == 0x8071FEED, "reset between a parameter's name and its value");
    tell_image(kBytes);  // (a half left over would take the first name for its value)
    check(!mail_waits() && pending.empty(), "the reset forgot the half; none of this interrupts");

    // The boot, AX's mails and their interrupts, and back to the loader.
    pair(0x80F3D001, 0x0010);
    check(game::audio_stats().ucode_crc == image_hash(), "the microcode's hash is the one asked of AX");
    deliver(c);
    check(dsp_interrupts == 1 && take_mail() == 0xDCD10000, "AX has started: an interrupt, and its mail");
    send(0xCDD10003);
    check(ax_mails.size() == 1 && ax_mails[0] == 0xCDD10003 && pending.empty(), "a mail reaches AX; its answer without an interrupt");
    check(take_mail() == 0xDCD10002, "the first of two mails");
    deliver(c);
    check(dsp_interrupts == 2 && take_mail() == 0xDCD10003, "the second interrupts once the first has been read");
    send(0xCDD10002);
    check(take_mail() == 0x8071FEED && pending.empty(), "back in the loader, it greets, without an interrupt");

    if (failures) {
        std::printf("%d checks failed\n", failures);
        return 1;
    }
    std::printf("the DSP's boot and control: all passed\n");
    return 0;
}
