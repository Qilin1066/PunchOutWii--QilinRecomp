// The sound mixer (src/ax.cpp) on made-up sounds, with results worked out by hand from the rules in its
// comments. No game, no other part of the project: build this file and src/ax.cpp alone, with src and the
// two include folders on the path; what the mixer calls is below. Written on 24 December 2026.
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "audio.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/rt/system.hpp"

namespace {
constexpr uint32_t kMem2 = 0x10000000u;
constexpr uint32_t kMem1Size = 0x01800000u, kMem2Size = 0x10000u;
std::vector<uint8_t> g_mem1(kMem1Size), g_mem2(kMem2Size);
std::vector<uint32_t> g_mails;
int g_resets = 0, g_logs = 0, g_failures = 0;
punchout::AudioStats g_stats;
alignas(16) unsigned char g_cpu_bytes[64];  // the mixer only passes the CPU on
qilin::rt::Cpu& cpu() { return *reinterpret_cast<qilin::rt::Cpu*>(g_cpu_bytes); }

struct Fatal : std::runtime_error {
    using std::runtime_error::runtime_error;
};
}  // namespace

// --- what the mixer calls ---

namespace qilin::rt {
void fatal(Cpu*, const char* format, ...) {
    char text[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    throw Fatal(text);
}
void log(const char*, ...) { ++g_logs; }
}  // namespace qilin::rt
namespace qilin::host {
std::filesystem::path user_folder() { return "ax_test-no-such-folder"; }  // so the built-in tables are used
}
namespace punchout::dsp {
void push_mail(uint32_t mail, bool) { g_mails.push_back(mail); }
void reset_to_rom() { ++g_resets; }
uint8_t* physical(qilin::rt::Cpu* c, uint32_t address, uint32_t size) {
    const uint32_t a = address & 0x1FFFFFFFu;
    if (a < kMem1Size && size <= kMem1Size - a) return g_mem1.data() + a;
    if (a >= kMem2 && a - kMem2 < kMem2Size && size <= kMem2Size - (a - kMem2)) return g_mem2.data() + (a - kMem2);
    qilin::rt::fatal(c, "outside memory: %08X", address);
}
AudioStats& stats() { return g_stats; }
}  // namespace punchout::dsp

namespace {

// --- guest memory, lists and voices ---

void put16(uint32_t a, unsigned v) {
    uint8_t* p = punchout::dsp::physical(nullptr, a, 2);
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}
void put32(uint32_t a, uint32_t v) {
    put16(a, v >> 16);
    put16(a + 2, v & 0xFFFF);
}
int get16(uint32_t a) {
    const uint8_t* p = punchout::dsp::physical(nullptr, a, 2);
    return static_cast<int16_t>(p[0] << 8 | p[1]);
}
int32_t get32(uint32_t a) { return static_cast<int32_t>(static_cast<uint32_t>(get16(a)) << 16 | (static_cast<uint32_t>(get16(a + 2)) & 0xFFFF)); }

constexpr uint32_t kList = 0x1000, kSetup = 0x1800, kVoice = 0x2000, kDelayLine = 0x2800, kSurround = 0x3000, kStereo = 0x4000,
                   kIn = 0x5000, kOut = 0x6000, kTable = 0x8000, kSound = 0x20000, kRemotes = 0x7000;

void check(const char* what, long long got, long long wanted) {
    if (got == wanted) return;
    ++g_failures;
    std::printf("FAILED: %s: %lld, expected %lld\n", what, got, wanted);
}

void start(uint32_t version = 0x4CC52064u) {
    g_mails.clear();
    punchout::ax::start(version);
}
void run(std::initializer_list<unsigned> words) {
    uint32_t a = kList;
    for (unsigned w : words) put16(a, w), a += 2;
    punchout::ax::mail(cpu(), 0xBABE0000u | static_cast<uint32_t>(words.size() * 2));
    punchout::ax::mail(cpu(), kList);
    punchout::ax::mail(cpu(), 0xCDD10003u);
}
template <class F>
void refuses(const char* what, const char* named, F&& f) {
    try {
        f();
    } catch (const Fatal& e) {
        if (std::string_view(e.what()).find(named) != std::string_view::npos) return;
        std::printf("the message was: %s\n", e.what());
    }
    ++g_failures;
    std::printf("FAILED: %s isn't refused by name\n", what);
}

// Bus `bus` of command 0's table. All the others are 0.
void set_bus(unsigned bus, int32_t value, int step = 0) {
    put32(kSetup + 6 * bus, static_cast<uint32_t>(value));
    put16(kSetup + 6 * bus + 4, static_cast<unsigned>(step) & 0xFFFF);
}
void clear_setup() {
    for (unsigned bus = 0; bus < 20; ++bus) set_bus(bus, 0);
}
int left(unsigned k) { return get16(kStereo + 4 * k + 2); }
int right(unsigned k) { return get16(kStereo + 4 * k); }
int surround(unsigned k) { return get32(kSurround + 4 * k); }

void word(unsigned i, unsigned v) { put16(kVoice + 2 * i, v); }
int word(unsigned i) { return get16(kVoice + 2 * i); }
void long_word(unsigned i, uint32_t v) { put32(kVoice + 2 * i, v); }
// A running voice of 16-bit samples from kSound on, no conversion, main left at volume 1.
void plain_voice() {
    for (unsigned i = 0; i < 160; ++i) word(i, 0);
    long_word(2, kVoice);
    word(4, 2);
    word(7, 1);
    word(8, 1);
    word(10, 0x8000);
    word(53, 0x8000);
    word(56, 0x000A);
    long_word(57, kSound / 2);
    long_word(59, kSound / 2 + 1000);
    long_word(61, kSound / 2);
    word(79, 0x0800);
    clear_setup();
}
void sound(unsigned k, int v) { put16(kSound + 2 * k, static_cast<unsigned>(v) & 0xFFFF); }
void constant_sound(int v) {
    for (unsigned k = 0; k <= 1000; ++k) sound(k, v);
}
// Clear buses, the voice, and out at master volume 1.
void run_voice() { run({0, 0, kSetup, 4, 0, kVoice, 11, 0x8000, 0, kSurround, 0, kStereo, 14}); }

// --- the tests ---

void protocol() {
    start();
    check("greeting", g_mails.at(0), 0xDCD10000u);
    check("known", punchout::ax::known(0x347112BAu) && punchout::ax::known(0x4CC52064u) && !punchout::ax::known(0x12345678u), 1);
    refuses("another microcode", "12345678", [] { punchout::ax::start(0x12345678u); });
    start();
    put16(kList, 14);
    punchout::ax::mail(cpu(), 0xBABE0080u);
    punchout::ax::mail(cpu(), 0x80000000u | kList);
    check("list done", g_mails.at(1), 0xDCD10002u);
    punchout::ax::mail(cpu(), 0xCDD10000u);
    check("resumed", g_mails.at(2), 0xDCD10001u);
    run({14});  // ends with a continue, which has no answer
    check("mails after a continue", static_cast<long long>(g_mails.size()), 4);
    punchout::ax::mail(cpu(), 0xBABE0002u);
    punchout::ax::mail(cpu(), kList);
    punchout::ax::mail(cpu(), 0xCDD10002u);
    check("back to the ROM", g_resets, 1);

    start();
    refuses("a wrong first mail", "CDD10000", [] { punchout::ax::mail(cpu(), 0xCDD10000u); });
    start();
    refuses("command 15", "15", [] { run({15, 14}); });
    start();
    refuses("a cut command", "command 13", [] { run({13, 0, 0}); });
    start();
    refuses("another task", "CDD10001", [] {
        punchout::ax::mail(cpu(), 0xBABE0002u);
        put16(kList, 14);
        punchout::ax::mail(cpu(), kList);
        punchout::ax::mail(cpu(), 0xCDD10001u);
    });
    start();
    refuses("a table outside memory", "outside memory", [] { run({0, 0x0180, 0, 14}); });
    start();
    refuses("a list of 64 KB", "65534", [] { punchout::ax::mail(cpu(), 0xBABEFFFEu); punchout::ax::mail(cpu(), kList); });
}

void buses_and_output() {
    clear_setup();
    set_bus(0, 100, 1);
    set_bus(1, -50);
    set_bus(2, 0, 5);  // 0 stays 0
    start();
    run({0, 0, kSetup, 11, 0x8000, 0, kSurround, 0, kStereo, 14});
    check("output's mail", g_mails.at(1), 0xDCD10004u);
    check("left at 0", left(0), 100);
    check("left at 95", left(95), 195);
    check("right", right(95), -50);
    check("a bus from 0", surround(95), 0);

    set_bus(0, 40000);
    set_bus(1, -40000);
    set_bus(2, -70000);
    set_bus(9, 123456);  // aux C left
    run({0, 0, kSetup, 12, 0x8000, 0, kSurround, 0, kStereo, 14});
    check("clamped", left(3), 32767);
    check("clamped below", right(3), -32768);
    check("surround isn't clamped", surround(95), -70000);
    check("aux C after it", surround(96), 123456);

    for (unsigned k = 0; k < 192; ++k) put32(kIn + 4 * k, k < 96 ? 10 : 20);
    set_bus(0, 100);
    set_bus(1, -50);
    const int wanted[3][2] = {{110, -40}, {90, -40}, {110, -70}};
    for (unsigned command = 1; command <= 3; ++command) {
        run({0, 0, kSetup, command, 0, kIn, 11, 0x8000, 0, kSurround, 0, kStereo, 14});
        check("surround into left", left(95), wanted[command - 1][0]);
        check("surround into right", right(95), wanted[command - 1][1]);
    }

    // Master volume from 1 to 0: the difference is -32768. After one sample 32768 + floor(-32768 * 683 / 65536)
    // = 32426, and 1000 * 32426 / 32768 = 989.6.
    set_bus(0, 1000);
    start();
    run({0, 0, kSetup, 11, 0, 0, kSurround, 0, kStereo, 14});
    check("volume down, first", left(0), 989);
    check("volume down, last", left(95), 0);
    // And back: the difference is -32768 again, so by way of 65536 - 342 = 65194, twice 1000 almost.
    run({0, 0, kSetup, 11, 0x8000, 0, kSurround, 0, kStereo, 14});
    check("volume up, first", left(0), 1989);
    check("volume up, last", left(95), 1000);

    set_bus(12, 40000, 1);
    set_bus(14, 7, 1);
    run({0, 0, kSetup, 13, 0, kRemotes, 0, kRemotes + 64, 0, kRemotes + 128, 0, kRemotes + 192, 14});
    check("remote 0, clamped", get16(kRemotes), 32767);
    check("remote 1", get16(kRemotes + 64 + 34), 24);
    check("remote 2", get16(kRemotes + 128), 0);
}

void aux_buses() {
    clear_setup();
    set_bus(3, 64);  // aux A left
    set_bus(11, 9);  // aux C surround
    set_bus(10, 8);  // aux C right
    for (unsigned k = 0; k < 288; ++k) put32(kIn + 4 * k, k < 96 ? 200 : 0);
    start();
    run({0, 0, kSetup, 5, 0x4000, 0, kOut, 0, kIn, 11, 0x8000, 0, kSurround, 0, kStereo, 14});
    check("aux A sent", get32(kOut + 4 * 95), 64);
    // Volume from 32768 to 16384: the first is 32768 - 171 = 32597; 200 * 32597 / 32768 = 198.96.
    check("aux A back, first", left(0), 198);
    check("aux A back, last", left(95), 100);
    run({0, 0, kSetup, 7, 0x8000, 0, kOut, 0, kIn, 12, 0x8000, 0, kSurround, 0, kStereo, 14});
    check("aux C holds what came back", surround(96 + 95), 200);

    for (unsigned k = 0; k < 384; ++k) put32(kIn + 4 * k, 1 + k / 96);
    for (unsigned command = 8; command <= 9; ++command) {
        start();
        run({0, 0, kSetup, command, 0x8000, 0, kOut, 0, kOut + 0x800, 0, kIn, 0, kIn + 384, 0, kIn + 768, 0, kIn + 1152,
             12, 0x8000, 0, kSurround, 0, kStereo, 14});
        check("first of four sent", get32(kOut), command == 8 ? 64 : 0);
        check("fourth channel sent", get32(kOut + 0x800), command == 8 ? 8 : 9);
        check("four back: left", left(5), 1);
        check("four back: right", right(5), 2);
        check("four back: surround", surround(5), 3);
        check("four back: aux C left", surround(96 + 5), 4);
    }
}

void compressor() {
    // Row r is the volume 0x100 * (r + 1): 256 * that / 32768 = 2 * (r + 1).
    for (unsigned k = 0; k < 40 * 96; ++k) put16(kTable + 2 * k, 0x100 * (k / 96 + 1));
    for (const uint32_t version : {0x347112BAu, 0x4CC52064u}) {
        start(version);
        const auto frame = [](int32_t l, unsigned threshold) {
            clear_setup();
            set_bus(0, 256);
            set_bus(1, l);
            run({0, 0, kSetup, 10, threshold, 3, 0, kTable, 11, 0x8000, 0, kSurround, 0, kStereo, 14});
            return left(50);
        };
        const bool resort = version == 0x4CC52064u;
        check("below, nothing to release", frame(-299, 300), 256);
        check("attack at the threshold: row 0", frame(-300, 300), 2);
        check("release: 3 becomes 2", frame(0, 300), resort ? 2 * (6 + 1) : 2 * (13 + 1));
        check("attack again: row 2", frame(300, 300), 2 * 3);
    }
}

void samples() {
    start();
    plain_voice();
    for (unsigned k = 0; k <= 1000; ++k) sound(k, static_cast<int>(k) - 5);
    const uint64_t voices = g_stats.voices;
    run_voice();
    check("voices counted", static_cast<long long>(g_stats.voices - voices), 1);
    check("16-bit sample 0", left(0), -5);
    check("16-bit sample 95", left(95), 90);
    check("address after", get32(kVoice + 2 * 61), kSound / 2 + 96);
    check("history", word(81), 90);
    check("history before", word(82), 89);
    check("last inputs", word(86), 87);
    check("last part of main left", word(41), 90);

    // Ends at sample 9, which is played: silence after it, and the voice stops.
    plain_voice();
    long_word(59, kSound / 2 + 9);
    run_voice();
    check("the last sample", left(9), 4);
    check("after the last", left(10), 0);
    check("stopped", word(8), 0);
    check("address back at the start", get32(kVoice + 2 * 61), kSound / 2);
    // The same, looping to sample 4 (-1): 10 samples, then rounds of 6.
    plain_voice();
    long_word(57, kSound / 2 + 4);
    long_word(59, kSound / 2 + 9);
    word(55, 1);
    run_voice();
    check("the loop's first", left(10), -1);
    check("the loop's second round", left(16), -1);
    check("still running", word(8), 1);

    // 8 bits, signed: 0x80 is -32768 at gain 0x100 and no shift. In MEM2.
    plain_voice();
    word(56, 0x0019);
    word(79, 0x0100);
    long_word(57, kMem2);
    long_word(59, kMem2 + 500);
    long_word(61, kMem2 + 1);
    put16(kMem2, 0x0080);
    put16(kMem2 + 2, 0x0300);
    run_voice();
    check("8 bits, negative", left(0), -32768);
    check("8 bits", left(1), 0x300);

    // PCM with a coefficient: x + floor(1024 * y / 2048), wrapping.
    plain_voice();
    word(63, 1024);
    word(81, 7);
    sound(0, 100);
    sound(1, 32767);
    run_voice();
    check("PCM with history", left(0), 103);
    check("PCM wraps", left(1), 32767 + 51 - 65536);

    // Outside memory: silence, and the game goes on.
    plain_voice();
    long_word(57, 0x01900000u / 2);
    long_word(59, 0x01900000u / 2 + 500);
    long_word(61, 0x01900000u / 2);
    run_voice();
    check("outside memory", left(0), 0);

    // Unit size 3, modes 1 and 3, and gain shift 3 don't exist: silence, one log line each, and the game goes on.
    for (const unsigned format : {0x0003u, 0x0006u, 0x000Eu, 0x003Au}) {
        plain_voice();
        word(56, format);
        g_logs = 0;
        g_mails.clear();
        run_voice();
        run_voice();
        int loudest = 0;
        for (unsigned k = 0; k < 96; ++k) loudest = std::max(loudest, std::abs(left(k)));
        check("an unknown format is silent", loudest, 0);
        check("an unknown format is reported once", g_logs, 1);
        check("the voice runs on", word(8), 1);
        check("the lists are answered", static_cast<long long>(g_mails.size()), 4);
    }
}

// ADPCM frames of 8 bytes: a header, whose low half is the scale and high half the coefficients' number.
void adpcm() {
    // Pair 1 is (2048, 0): each sample is the one before plus the nibble times 2 to the scale.
    const uint8_t frames[16] = {0x11, 0x12, 0xF0, 0, 0, 0, 0, 0x01, 0x12, 0x10, 0, 0, 0, 0, 0, 0};
    const auto set = [&](uint32_t end) {
        plain_voice();
        for (unsigned i = 0; i < 16; ++i) punchout::dsp::physical(nullptr, kSound + i, 1)[0] = frames[i];
        word(56, 0);
        long_word(57, kSound * 2 + 2);
        long_word(59, kSound * 2 + end);
        long_word(61, kSound * 2 + 2);
        word(65, 2048);
        word(80, 0x11);
    };
    set(31);
    run_voice();
    check("ADPCM 0", left(0), 2);
    check("ADPCM 1", left(1), 6);
    check("ADPCM 2", left(2), 4);
    check("ADPCM 13", left(13), 6);
    check("ADPCM, next frame's scale", left(14), 10);
    check("ADPCM, to the end", left(27), 10);
    check("ADPCM, past the end", left(28), 0);
    check("ADPCM stopped", word(8), 0);

    // A loop from the start with the end on a frame's last nibble: history from the block, or as it was.
    for (unsigned stream = 0; stream < 2; ++stream) {
        set(15);
        word(55, 1);
        word(9, stream);
        word(90, 0x11);
        word(91, 100);
        run_voice();
        check("ADPCM loop", left(14), stream ? 8 : 102);
    }
    // The end on a header: 16 loops to start + 1, 17 to the start, neither with the history loaded.
    set(16);
    run_voice();
    check("end on a header's first unit", left(14), 6 + 4);
    check("no end was told", word(8), 1);
    set(17);
    run_voice();
    check("end on its second unit", left(14), 6 + 2);
    check("no end was told either", word(8), 1);

    // Clamped, not wrapped: 7 * 4096 = 28672, twice.
    set(31);
    word(80, 0x1C);
    punchout::dsp::physical(nullptr, kSound + 1, 1)[0] = 0x77;
    run_voice();
    check("ADPCM", left(0), 28672);
    check("ADPCM clamps", left(1), 32767);
}

void conversion() {
    start();
    plain_voice();
    for (unsigned k = 0; k <= 1000; ++k) sound(k, 400 + 100 * static_cast<int>(k));
    word(4, 1);
    long_word(83, 0x8000);
    word(87, 100);
    word(88, 200);
    word(89, 300);  // the last inputs: 0, 100, 200, 300
    run_voice();
    check("linear, half way", left(0), 50);
    check("linear, on a sample", left(1), 100);
    check("linear, half way again", left(2), 150);
    check("inputs taken", get32(kVoice + 2 * 61), kSound / 2 + 48);
    check("last input", word(89), 400 + 4700);

    // Ratio 10: output k is the oldest of the four after 10 * (k + 1) inputs, input 10 * k + 6.
    plain_voice();
    word(4, 1);
    word(83, 10);
    run_voice();
    check("ratio 10", left(1), 400 + 1600);
    check("ratio 10, inputs taken", get32(kVoice + 2 * 61), kSound / 2 + 960);

    // Built-in table 2 at phase 0 is 0, 32767, 0, 0: the second oldest, a little less than 1 times.
    constant_sound(1000);
    plain_voice();
    word(4, 0);
    word(5, 2);
    word(83, 1);
    run_voice();
    check("polyphase, before the sound", left(1), 0);
    check("polyphase", left(2), 999);
}

void envelope_and_filters() {
    start();
    constant_sound(1000);
    plain_voice();
    word(53, 0x8000);
    word(54, 0xFF00);  // -256: 1000 * (32768 - 256 k) / 32768
    run_voice();
    check("envelope 1", left(1), 992);
    check("envelope 64", left(64), 500);
    check("envelope after", word(53), 32768 - 96 * 256);

    plain_voice();
    word(93, 1);
    word(95, 0x4000);
    word(96, 0x4000);
    run_voice();
    check("low-pass 0", left(0), 500);
    check("low-pass 1", left(1), 750);
    check("low-pass 2", left(2), 875);

    // b0 = 1/2: halves go to the even neighbour.
    plain_voice();
    word(97, 1);
    word(102, 0x2000);
    const int in[5] = {1, 3, 5, -1, -3}, wanted[5] = {0, 2, 2, 0, -2};
    for (unsigned k = 0; k < 5; ++k) sound(k, in[k]);
    run_voice();
    for (unsigned k = 0; k < 5; ++k) check("biquad's halves", left(k), wanted[k]);
    check("biquad's x1", word(98), 1000);
    check("biquad's y1", word(100), 500);
    // Feedback is added: y = x + y1 / 2.
    plain_voice();
    constant_sound(1000);
    word(97, 1);
    word(102, 0x4000);
    word(105, 0x2000);
    run_voice();
    check("biquad's feedback", left(1), 1500);
}

void mixing() {
    start();
    constant_sound(1000);
    // Bit 2 alone: both sides, ramped. Bit 4 alone: the surround, ramped.
    plain_voice();
    word(7, 4 | 16);
    word(10, 0x4000);
    word(11, 0x100);
    word(12, 0x8000);
    word(26, 0);
    word(27, 0x80);
    run_voice();
    check("ramped left 0", left(0), 500);
    check("ramped left 64", left(64), 1000);
    check("ramped right", right(64), 1000);
    check("ramped surround", surround(64), 250);
    check("left volume after", word(10), 0x4000 + 0x6000 - 65536);
    check("last part of right", word(45), 1000);
    // Bit 0 alone leaves the volume; the unmixed buses' last parts become 0.
    plain_voice();
    word(11, 0x100);
    word(45, 77);
    word(125, 77);
    run_voice();
    check("steady left", left(95), 1000);
    check("volume kept", word(10), -32768);
    check("last part of an unmixed bus", word(45), 0);
    check("last part of an unmixed remote", word(125), 0);
    // Above 1 the product isn't clamped, only the last part: 30000 * 65535 / 32768 = 59999, half of it 29999.
    constant_sound(30000);
    plain_voice();
    word(10, 0xFFFF);
    start();
    run({0, 0, kSetup, 4, 0, kVoice, 11, 0x4000, 0, kSurround, 0, kStereo, 14});
    check("loud", left(95), 29999);
    check("loud, last part", word(41), 32767);
    // Aux A's right is bit 17, its volume word 16 and its last part word 46.
    constant_sound(1000);
    plain_voice();
    word(6, 2);
    word(16, 0x2000);
    run({0, 0, kSetup, 4, 0, kVoice, 5, 0x8000, 0, kOut, 0, kIn, 14});
    check("aux A right", get32(kOut + 4 * (96 + 7)), 250);
    check("aux A right, last part", word(46), 250);

    // A list that loops, and a voice that doesn't run.
    plain_voice();
    long_word(0, kVoice);
    word(8, 2);
    g_logs = 0;
    run_voice();
    check("a looped list is reported", g_logs, 1);
    check("a voice in state 2 isn't mixed", left(0), 0);
}

void time_delay() {
    start();
    plain_voice();
    for (unsigned k = 0; k <= 1000; ++k) sound(k, 100 + static_cast<int>(k));
    for (unsigned k = 0; k < 32; ++k) put16(kDelayLine + 2 * k, 1000 + k);
    word(6, 0x8000 | 1 << 10);  // aux C left, undelayed by bit 31
    word(7, 1 | 2 | 8);
    word(12, 0x8000);
    word(22, 0x8000);
    word(26, 0x8000);
    word(34, 1);
    long_word(35, kDelayLine);
    word(37, 0);
    word(38, 31);
    word(39, 32);
    word(40, 30);
    run({0, 0, kSetup, 4, 0, kVoice, 12, 0x8000, 0, kSurround, 0, kStereo, 14});
    check("left, 32 late", left(0), 1000);
    check("left, then the voice", left(32), 100);
    check("right, 1 late", right(0), 1031);
    check("right, then the voice", right(1), 100);
    check("surround isn't late", surround(0), 100);
    check("aux C isn't late", surround(96), 100);
    check("left offset moves", word(37), 1);
    check("right offset moves", word(38), 30);
    check("the line kept", get16(kDelayLine), 100 + 64);
    check("the line's end", get16(kDelayLine + 62), 100 + 95);
}

void remotes() {
    start();
    constant_sound(1000);
    plain_voice();
    word(107, 1);
    word(108, 1 | 2 << 2 | 3 << 4);  // main 0 steady, aux 0 and main 1 ramped
    word(109, 0x8000);
    word(110, 0x100);
    word(112, 0x100);
    word(113, 0x4000);
    word(114, 0x100);
    for (unsigned i = 134; i < 138; ++i) word(i, 500);
    word(138, 1);  // low-pass, a half, no feedback: 500 all along
    word(140, 0x4000);
    run({0, 0, kSetup, 4, 0, kVoice, 11, 0x8000, 0, kSurround, 0, kStereo, 13, 0, kRemotes, 0, kRemotes + 64, 0, kRemotes + 128, 0,
         kRemotes + 192, 14});
    // The taps of a phase add up to 32767, give or take a unit or two: 499 or 500.
    check("remote 0", get16(kRemotes + 34) == 499 || get16(kRemotes + 34) == 500, 1);
    check("remote 0, last part", word(125), get16(kRemotes + 34));
    check("remote 0's volume kept", word(109), -32768);
    check("aux 0's volume moved", word(111), 18 * 0x100);
    check("remote 1's volume moved", word(113), 0x4000 + 18 * 0x100);
    check("the filter doesn't touch the main mix", left(50), 1000);
    check("the filter's memory", word(139), 500);
    check("fraction after 18", static_cast<uint16_t>(word(133)), 0xFFFA);  // 18 * 0x55555 = 0x5FFFFA
}

}  // namespace

int main() {
    try {
        protocol();
        buses_and_output();
        aux_buses();
        compressor();
        samples();
        adpcm();
        conversion();
        envelope_and_filters();
        mixing();
        time_delay();
        remotes();
    } catch (const Fatal& e) {
        std::printf("FAILED: stopped: %s\n", e.what());
        return 1;
    }
    if (g_failures) std::printf("%d checks failed\n", g_failures);
    else std::printf("the sound mixer: all checks passed\n");
    return g_failures ? 1 : 0;
}
