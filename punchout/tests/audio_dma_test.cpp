// The real DSP and AI registers and the audio DMA's clock, with synthetic
// stereo data and a clock the test moves (after Mario Kart's audio_dma_test):
// each buffer goes to the host as it starts, a stall asks for fresh sound at
// once without repeating any, a stream-rate change keeps the sample counter's
// place, and the counter reaching the interrupt timing raises the AI's
// interrupt once, held by "valid".
#include <algorithm>
#include <cstdio>
#include <functional>
#include <utility>
#include <vector>

#include "audio.hpp"
#include "hw.hpp"
#include "os.hpp"

namespace rt = qilin::rt;
namespace {
std::vector<punchout::MmioRange> ranges;
std::vector<std::function<void(rt::Cpu&)>> pending;
std::vector<std::pair<std::function<void()>, std::function<uint64_t()>>> sources;
std::vector<int16_t> played;
uint64_t now = 1000;
unsigned interrupts = 0;
std::vector<uint32_t> raised;  // raise_interrupt's (the AI's)
int failures = 0;

// DSP control as the test keeps it: halted, not reset (the microcode's side isn't under test).
constexpr uint32_t kIdle = 0x0804, kAidEnable = 0x10, kAid = 0x08;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
void deliver(rt::Cpu& c) {  // what is due now
    for (bool again = true; again;) {
        for (auto& s : sources) s.first();
        again = !pending.empty();
        auto work = std::move(pending);
        pending.clear();
        for (auto& w : work) w(c);
    }
}
uint64_t next_deadline() {
    uint64_t t = UINT64_MAX;
    for (auto& s : sources) t = std::min(t, s.second());
    return t;
}
void advance(rt::Cpu& c, uint64_t ticks) {  // each event at its own time
    const uint64_t end = now + ticks;
    deliver(c);
    for (uint64_t t; (t = next_deadline()) <= end;) {
        now = std::max(now, t);
        deliver(c);
    }
    now = end;
}
uint64_t ms(uint64_t n) { return n * punchout::kTimerHz / 1000; }
}  // namespace

namespace punchout {
void map_mmio(const MmioRange& range) { ranges.push_back(range); }
void post_interrupt(std::function<void(rt::Cpu&)> work) { pending.push_back(std::move(work)); }
void add_timer_source(std::function<void()> poll, std::function<uint64_t()> deadline, bool) {
    sources.emplace_back(std::move(poll), std::move(deadline));
}
uint64_t time_base() { return now; }
uint64_t register_change = UINT64_MAX;  // the soonest note_register_change since the test cleared it
void note_register_change(uint64_t t) { register_change = std::min(register_change, t); }
void note_deadline(uint64_t) {}
uint32_t interrupt_mask() { return 0; }
void raise_interrupt(uint32_t n) { raised.push_back(n); }
bool call_interrupt_handler(rt::Cpu& c, uint32_t n) {
    check(n == 5, "audio DMA uses interrupt 5");
    ++interrupts;
    ranges[0].write(c, 0xCC00500A, kIdle | kAidEnable | kAid, 2);  // acknowledge AID, keep its enable
    return true;
}
namespace ax {  // the microcode is not booted here
bool known(uint32_t) { return false; }
void start(uint32_t) {}
void mail(rt::Cpu&, uint32_t) {}
}  // namespace ax
}  // namespace punchout

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // (each check's line kept if a later one crashes)
    rt::init({{}, {}});
    auto c = rt::new_cpu();
    punchout::init_audio();
    punchout::set_audio_sink([](const int16_t* lr, size_t frames, unsigned rate, void*) {
        check(rate == 32000 && frames == 160, "DMA delivers a 5 ms stereo buffer at 32 kHz");
        played.insert(played.end(), lr, lr + 2 * frames);
    }, nullptr);
    const auto write = [&](uint32_t offset, uint32_t v) { ranges[0].write(c, 0xCC005000 + offset, v, 2); };
    constexpr uint32_t a = 0x00100000, b = 0x00101000;
    for (uint32_t i = 0; i < 160; ++i) {  // right, then left
        rt::poke16(0x80000000 + a + i * 4, 200);
        rt::poke16(0x80000000 + a + i * 4 + 2, 100);
        rt::poke16(0x80000000 + b + i * 4, 400);
        rt::poke16(0x80000000 + b + i * 4 + 2, 300);
    }
    write(0x0A, kIdle | kAidEnable);
    write(0x30, a >> 16); write(0x32, a & 0xFFFF);
    write(0x36, 0x8000 | 20);
    deliver(c);
    check(interrupts == 1, "starting DMA requests the next buffer immediately");
    check(played.size() == 320 && played[0] == 100 && played[1] == 200, "a buffer goes to the host as it starts, left/right in order");
    write(0x30, b >> 16); write(0x32, b & 0xFFFF);
    advance(c, ms(5) - 1);
    check(played.size() == 320, "the next buffer waits for the one playing to end");
    advance(c, 1);
    check(played.size() == 640 && played[320] == 300 && played[321] == 400, "the reloaded buffer goes as it starts");
    check(interrupts == 2, "a completed buffer requests fresh sound");
    write(0x30, a >> 16); write(0x32, a & 0xFFFF);
    // A shader compilation or disc stall keeps the guest from polling for 150 ms.
    // Poll once on return: request fresh sound now, without replaying old buffers.
    now += ms(150);
    deliver(c);
    check(interrupts == 3, "a long stall immediately requests fresh sound");
    check(next_deadline() == now + ms(5), "the next DMA period starts at the recovery time");
    const auto recovered = played.size();
    check(recovered == 960 && played[640] == 100, "recovery sends the fresh buffer once, the late one not again");
    advance(c, ms(5));
    check(interrupts == 4 && played.size() == recovered + 320 && played[recovered] == 100 && played[recovered + 1] == 200,
          "the reloaded buffer plays normally after recovery");
    write(0x36, 0);
    advance(c, ms(20));
    check(interrupts == 4, "stopping DMA stops its clock");

    const auto ai_write = [&](uint32_t v) { ranges[1].write(c, 0xCD006C00, v, 4); };
    const auto counter = [&] { return ranges[1].read(c, 0xCD006C08, 4); };
    ai_write(0x41);  // running, stream at 32 kHz, DMA at 32 kHz
    const uint64_t started = now;
    advance(c, ms(10));
    punchout::register_change = UINT64_MAX;
    check(counter() == 320, "the AI stream counter advances at 32 kHz");
    // (A loop waiting for the next step mustn't sleep past it: the SDK's AIInit times one.)
    check(punchout::register_change == started + (321 * punchout::kTimerHz + 31999) / 32000,
          "reading the running counter says when it next moves on");
    ai_write(0x43);  // stream changes to 48 kHz while still running
    check(counter() == 320, "changing stream rate preserves the current sample count");
    advance(c, ms(10));
    check(counter() == 800, "only subsequent time is counted at the new stream rate");
    ai_write(0x42);  // stop, retain the stream rate
    advance(c, ms(10));
    punchout::register_change = UINT64_MAX;
    check(counter() == 800, "a stopped stream counter keeps its count");
    check(punchout::register_change == UINT64_MAX, "a stopped counter says no change is coming");
    ai_write(0x63);  // restart and reset
    advance(c, ms(3));
    check(counter() == 144, "counter reset starts counting anew at the selected rate");

    // The interrupt timing: 96 counts on (2 ms at 48 kHz), the interrupt enabled.
    const auto control = [&] { return ranges[1].read(c, 0xCD006C00, 4); };
    ranges[1].write(c, 0xCD006C0C, 144 + 96, 4);
    ai_write(0x47);  // running, stream 48 kHz, interrupt enabled
    advance(c, ms(1));
    check(raised.empty() && !(control() & 8), "no AI interrupt before the counter reaches the timing");
    check(next_deadline() <= now + ms(1), "the timer wakes for the counter reaching the timing");
    advance(c, ms(1));
    check(raised.size() == 1 && raised[0] == 8 && (control() & 8), "the counter reaching the timing raises OS interrupt 8 and the flag");
    advance(c, ms(5));
    check(raised.size() == 1, "one interrupt until the flag is cleared");
    ai_write(0x4F);  // the flag written 1: cleared
    check(!(control() & 8) && (control() & 4), "writing the flag 1 clears it, the enable kept");
    ai_write(0x47);
    check(!(control() & 8), "writing the flag 0 leaves it as it is");
    ranges[1].write(c, 0xCD006C0C, counter() + 48, 4);
    ai_write(0x57);  // "valid": the flag holds
    advance(c, ms(3));
    check(raised.size() == 1 && !(control() & 8), "with valid set the timing raises nothing");
    ai_write(0x47);  // compares again from here: the timing passed while held isn't seen
    advance(c, ms(3));
    check(raised.size() == 1, "a timing passed while held raises nothing later");
    if (failures) std::printf("%d failed\n", failures);
    else std::printf("all passed\n");
    return failures ? 1 : 0;
}
