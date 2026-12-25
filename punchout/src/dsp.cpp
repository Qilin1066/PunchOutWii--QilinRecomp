// The DSP and the audio interface, as registers.
//
// DSP (0xCC005000, 16-bit registers; a 32-bit access is two of them, high
// half first):
//   00/02 mail to the DSP (writing the low half sends it), 04/06 mail from
//   the DSP (bit 31 set while unread; reading the low half takes it),
//   0A control: 0 reset, 1 assert, 2 halt, 3/4 AI DMA flag/enable,
//   5/6 ARAM flag/enable, 7/8 DSP flag/enable, 9 ARAM DMA busy, 10 init code,
//   11 init. Writing 1 to a flag clears it. The PI's DSP line is raised while
//   any flag is set with its enable.
//   30/32 audio DMA source, 36 bit 15 enable and bits 0-14 its length in
//   32-byte blocks, 3A blocks left.
// The DSP's own program is not run: ax.cpp does what it does, from the mails.
//
// The audio DMA plays 32-byte blocks (8 stereo samples, right then left,
// big-endian) at the AI's DMA rate (on the Wii exactly 32 kHz or 48 kHz: 54 MHz
// over 1687.5 and 1125, unlike the GameCube's 32029 and 48043 Hz); when the
// last block of a buffer has played it reloads from the source registers and
// raises the AI DMA flag. The AX library answers that flag by queueing the
// next 3 ms buffer and sending the DSP its command list, so this clock drives
// all of the sound. A buffer goes to the host as it starts to play: AX mixed it
// a frame before and leaves it alone while it plays (sent as it ended, it came
// a buffer's length later than it needed to).
//
// AI (0xCD006C00, 32-bit): 00 control (0 counter run, 1 stream rate,
// 2 interrupt enable, 3 interrupt flag, 4 interrupt valid, 5 counter reset,
// 6 DMA rate: 1 32 kHz, 0 48 kHz), 04 volume, 08 sample counter, 0C
// interrupt timing.
//
// The mailboxes, the ROM's loader and the control register were written anew
// on 24 December 2026 (docs/prior-art.md, section 8). The rest of the register
// map is facts from Dolphin's DSP.cpp and AudioInterface.cpp; no code is.
#include <algorithm>
#include <deque>
#include <utility>
#include <vector>

#include "audio.hpp"
#include "speaker.hpp"
#include "hw.hpp"
#include "os.hpp"

namespace punchout {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint16_t kReset = 1u << 0, kHalt = 1u << 2, kAid = 1u << 3, kAram = 1u << 5, kDspFlag = 1u << 7;
constexpr uint16_t kFlags = kAid | kAram | kDspFlag;

AudioStats g_stats;
AudioSink g_sink = nullptr;
void* g_sink_user = nullptr;

// The DSP's side. Its own program is not run: this file is the ROM's loader (what the CPU sees of
// it, after libogc's dsp.c and system.c) and the mailboxes, and ax.cpp is the microcode it boots.
enum class DspProgram { Rom, Init, Ax };  // the ROM's loader, the OS's 128-byte test program, AX
constexpr uint32_t kRomGreeting = 0x8071FEEDu, kInitGreeting = 0x80544348u;  // the first mail of each of the first two
constexpr uint16_t kInitCode = 1u << 10, kInit = 1u << 11;
struct DspMail {
    uint32_t mail;
    bool interrupt;  // the CPU's DSP interrupt comes with it, once the mail before it has been read
};
DspProgram g_dsp_program = DspProgram::Rom;
std::deque<DspMail> g_dsp_mails{{kRomGreeting, false}};
uint32_t g_dsp_mail_read = 0;             // the last mail read, bit 31 clear: what the mailbox shows without a new one
uint32_t g_cpu_mail = 0;                  // the CPU's mailbox as written
uint16_t g_dsp_bits = kHalt | kInit;      // control bits 0-2, 10 and 11, as after power-on
// How long the init code bit reads set. The OS and libogc only wait for it to clear, with no bound
// either way, so any short time does: a microsecond, long enough for the set bit to be seen.
constexpr uint64_t kInitCodeTicks = kTimerHz / 1000000;
uint64_t g_init_code_end = 0;  // the time base at which it clears
// What the ROM's loader has been told of the image to boot.
struct Loader {
    uint32_t parameter = 0;  // the name mailed last, whose value comes next; 0: a name comes next
    uint32_t image = 0;      // in main memory
    uint32_t bytes = 0;
};
Loader g_loader;

// The CPU's side.
uint16_t g_control = 0;
bool g_line_posted = false;
uint16_t g_ar[16] = {};  // AR registers 0x5012..0x502A: kept, the Wii has no ARAM

// Audio DMA.
uint32_t g_dma_source = 0;
uint16_t g_dma_control = 0;  // bit 15 enable, bits 0-14 blocks
uint32_t g_dma_current = 0, g_dma_blocks = 0;
uint64_t g_dma_t0 = 0;       // time base at the last rate change or buffer start
uint64_t g_dma_progress = 0; // progress at g_dma_t0 in units of kTimerHz per frame
uint32_t g_dma_emitted = 0;  // frames already sent to the host from this buffer
uint32_t g_dma_rate = 32000, g_dma_active_rate = 32000;

// AI.
uint32_t g_ai_control = 0, g_ai_volume = 0, g_ai_counter = 0, g_ai_timing = 0;
uint64_t g_ai_counter_t0 = 0;
uint32_t g_ai_seen = 0;  // the counter as the interrupt timing was last compared with it (ai_poll)
constexpr uint32_t kAiRun = 1u << 0, kAiIntEnable = 1u << 2, kAiInt = 1u << 3, kAiIntValid = 1u << 4;
constexpr uint32_t kAiInterrupt = 8;  // __OS_INTERRUPT_AI_AI

constexpr uint64_t kDmaStall = kTimerHz / 10;

uint64_t dma_length() { return uint64_t(g_dma_blocks) * 8 * kTimerHz; }
uint64_t dma_end() {
    const uint64_t remaining = dma_length() - g_dma_progress;
    return g_dma_t0 + (remaining + g_dma_active_rate - 1) / g_dma_active_rate;
}

uint64_t dma_progress_at(uint64_t now) {
    if (now <= g_dma_t0) return g_dma_progress;
    if (now >= dma_end()) return dma_length();
    return g_dma_progress + (now - g_dma_t0) * g_dma_active_rate;
}

void start_dma_clock(uint64_t now, uint64_t progress = 0) {
    g_dma_t0 = now;
    g_dma_progress = progress;
    g_dma_emitted = 0;
    g_dma_active_rate = g_dma_rate;
}
unsigned ai_stream_rate() { return (g_ai_control & 2) ? 48000 : 32000; }
uint32_t ai_counter();

// --- the AI's interrupt ---
// The running sample counter reaching the interrupt timing raises the AI's flag (control bit 3,
// cleared by writing it 1) unless "valid" (bit 4) holds it as it is; the flag with its enable (bit
// 2) is OS interrupt 8, the SDK's stream trigger (AISetStreamTrigger). Every count passed since the
// last look is compared, as the hardware compares at each step: a look that comes late still sees
// it. (Enabling it stopped the game.)
bool ai_compares() { return (g_ai_control & kAiRun) && !(g_ai_control & kAiIntValid); }
void ai_raise() {
    if (g_ai_control & kAiInt) return;  // (one interrupt until the flag is cleared)
    g_ai_control |= kAiInt;
    if (g_ai_control & kAiIntEnable) raise_interrupt(kAiInterrupt);
}
void ai_poll() {
    if (!ai_compares() || (g_ai_control & kAiInt)) return;
    const uint32_t now = ai_counter();
    if (now == g_ai_seen) return;
    const uint32_t from = g_ai_seen + 1;
    g_ai_seen = now;
    if (uint32_t(g_ai_timing - from) <= uint32_t(now - from)) ai_raise();
}
// When the counter next reaches the timing (UINT64_MAX: not while it can't).
uint64_t ai_deadline() {
    if (!ai_compares() || (g_ai_control & kAiInt)) return UINT64_MAX;
    const uint32_t ahead = g_ai_timing - g_ai_seen;  // counts after the last look (0: a whole turn away)
    if (ahead == 0) return UINT64_MAX;
    const uint64_t rate = ai_stream_rate();
    // The counter is g_ai_counter + elapsed * rate / kTimerHz: the first tick at which it has counted
    // to the timing. (Counted on from the last look in 64 bits: wrapped to 32, a timing passed while
    // "valid" held it came out as a deadline already gone, and the timer spun on it.)
    const uint64_t needed = uint64_t{uint32_t(g_ai_seen - g_ai_counter)} + ahead;
    return g_ai_counter_t0 + (needed * kTimerHz + rate - 1) / rate;
}

// --- interrupts ---

uint32_t os_interrupt_for(uint16_t flag) { return flag == kAid ? 5 : flag == kAram ? 6 : 7; }
uint16_t active() { return (g_control >> 1) & g_control & kFlags; }

void service(Cpu& c) {
    for (int round = 0; round < 64; ++round) {
        const uint16_t a = active();
        if (!a) break;
        bool ran = false;
        for (uint16_t flag : {kAid, kAram, kDspFlag})
            if ((a & flag) && call_interrupt_handler(c, os_interrupt_for(flag))) {
                ran = true;
                break;
            }
        if (!ran) break;  // masked by the OS: poll() posts it again when that changes
        if (round == 63) rt::fatal(&c, "the DSP interrupt (control %04X) is still raised after its handler ran 64 times", g_control);
    }
    g_line_posted = false;
}
void update_line() {
    if (g_line_posted || !active()) return;
    g_line_posted = true;
    post_interrupt(service);
}
void raise_flag(uint16_t flag) {
    g_control |= flag;
    update_line();
}

// --- the DSP's mailboxes, its ROM's loader and its control bits ---

void queue_dsp_mail(uint32_t mail, bool interrupt) {
    g_dsp_mails.push_back({mail | 0x80000000u, interrupt});
    if (interrupt && g_dsp_mails.size() == 1) raise_flag(kDspFlag);
}
// The mailbox as the CPU sees it: bit 31 is set while a mail waits. A halted DSP sends nothing (the
// OS checks that none waits after a reset), so what is queued shows once it runs.
bool dsp_mail_waits() { return !(g_dsp_bits & kHalt) && !g_dsp_mails.empty(); }
uint32_t dsp_mailbox() { return dsp_mail_waits() ? g_dsp_mails.front().mail : g_dsp_mail_read; }
uint16_t read_dsp_mail_low() {  // (reading the low half takes the mail)
    const uint32_t mail = dsp_mailbox();
    if (dsp_mail_waits()) {
        ++g_stats.mails_out;
        g_dsp_mail_read = mail & 0x7FFFFFFFu;
        g_dsp_mails.pop_front();
        if (!g_dsp_mails.empty() && g_dsp_mails.front().interrupt) raise_flag(kDspFlag);
    }
    return static_cast<uint16_t>(mail);
}

// Another program takes over: nothing of the one before stays, its mails neither.
void set_dsp_program(DspProgram program) {
    g_dsp_program = program;
    g_dsp_mails.clear();
    g_dsp_mail_read = 0;
    g_loader = {};
    if (program == DspProgram::Rom) queue_dsp_mail(kRomGreeting, false);  // (no interrupt: the CPU polls for it)
    if (program == DspProgram::Init) queue_dsp_mail(kInitGreeting, false);
}

// A microcode's hash, as ax::known has them: xor each byte in, rotate left 3.
uint32_t microcode_hash(const uint8_t* p, uint32_t bytes) {
    uint32_t h = 0;
    for (uint32_t i = 0; i < bytes; ++i) {
        h ^= p[i];
        h = (h << 3) | (h >> 29);
    }
    return h;
}

// A mail to the ROM's loader. They come in pairs, a parameter's name and then its value (libogc's
// dsp.c sends these five, the start address last); the loader takes each at once.
void rom_mail(Cpu& c, uint32_t mail) {
    if (!g_loader.parameter) {
        if ((mail & 0xFFFF0000u) != 0x80F30000u) rt::fatal(&c, "the DSP's loader was sent mail %08X: not the name of a parameter", mail);
        g_loader.parameter = mail;
        return;
    }
    switch (const uint32_t name = std::exchange(g_loader.parameter, 0)) {
        case 0x80F3A001u: g_loader.image = mail; return;
        case 0x80F3A002u: g_loader.bytes = mail & 0xFFFF; return;
        case 0x80F3C002u:  // (libogc always sends 0 for these two)
            if (mail) rt::fatal(&c, "the DSP's loader was told to put a microcode at %08X in instruction memory: only 0 is handled", mail);
            return;
        case 0x80F3B002u:
            if (mail) rt::fatal(&c, "the DSP's loader was told to load %08X bytes of data memory: only 0 is handled", mail);
            return;
        case 0x80F3D001u: break;
        default: rt::fatal(&c, "the DSP's loader was sent parameter %08X (value %08X): not known", name, mail);
    }
    const Loader image = g_loader;
    const uint32_t hash = microcode_hash(dsp::physical(&c, image.image, image.bytes), image.bytes);
    if (!ax::known(hash))
        rt::fatal(&c, "the game starts DSP microcode %08X (%u bytes at %08X): not an AX version known here", hash, image.bytes, image.image);
    g_stats.ucode_crc = hash;
    rt::log("dsp: AX microcode %08X starts at %04X", hash, mail & 0xFFFF);
    set_dsp_program(DspProgram::Ax);
    ax::start(hash);  // (it sends the microcode's first mail)
}
void mail_to_dsp(Cpu& c, uint32_t mail) {
    ++g_stats.mails_in;
    switch (g_dsp_program) {
        case DspProgram::Rom: rom_mail(c, mail); break;
        case DspProgram::Init: break;  // (the test program listens to nothing)
        case DspProgram::Ax: ax::mail(c, mail); break;
    }
}

// The DSP's own bits of the control register. Reset reads 0: it is over at once.
uint16_t read_dsp_bits() {
    if ((g_dsp_bits & kInitCode) && time_base() >= g_init_code_end) g_dsp_bits &= static_cast<uint16_t>(~kInitCode);
    return g_dsp_bits;
}
void write_dsp_bits(uint16_t v) {
    const bool init_falls = (g_dsp_bits & kInit) && !(v & kInit);
    if (v & kReset) set_dsp_program(DspProgram::Rom);
    // (Bit 1, the interrupt to the DSP, only reads as written: AX is not sent one.)
    g_dsp_bits = v & (kInitCode | kInit | kHalt | 1u << 1);
    if (init_falls) {  // the OS's test program starts; only its greeting matters
        set_dsp_program(DspProgram::Init);
        g_dsp_bits |= kInitCode;
    }
    if (g_dsp_bits & kInitCode) g_init_code_end = time_base() + kInitCodeTicks;
}

// --- audio DMA ---

void discard_speaker_audio() {
    for (Speaker& speaker : g_speakers) speaker.discard_playback();
}

void play_dma_to(uint32_t played) {
    // (A buffer goes whole as it starts, so a stop or rate change partway through has nothing more
    // to send: played behind what went counted ~4 billion frames to mix.)
    if (played <= g_dma_emitted) return;
    const uint32_t frames = played - g_dma_emitted;
    const uint32_t first = g_dma_emitted;
    g_dma_emitted = played;
    g_stats.frames += frames;
    if (!g_sink) {
        discard_speaker_audio();
        return;
    }
    const uint8_t* p = dsp::physical(nullptr, g_dma_current, g_dma_blocks * 32) + first * 4;
    static thread_local std::vector<int32_t> mono;
    static thread_local std::vector<int16_t> out;
    mono.assign(frames, 0);
    out.resize(size_t(frames) * 2);

    const bool speakers = g_speakers_on.load(std::memory_order_relaxed);
    for (Speaker& speaker : g_speakers) speaker.mix(mono.data(), frames, g_dma_active_rate, speakers);
    for (uint32_t i = 0; i < frames; ++i) {  // right, left in the buffer
        const auto sample = [&](uint32_t k) {
            const auto dma = static_cast<int16_t>((p[k] << 8) | p[k + 1]);
            return static_cast<int16_t>(std::clamp(int32_t{dma} + mono[i], -32768, 32767));
        };
        out[2 * i] = sample(4 * i + 2);
        out[2 * i + 1] = sample(4 * i);
    }
    g_sink(out.data(), frames, g_dma_active_rate, g_sink_user);
}

bool dma_on() { return (g_dma_control & 0x8000) != 0; }

void stop_dma() {
    if (!dma_on()) return;
    const uint64_t now = time_base(), end = dma_end();
    if (now < end || now - end < kDmaStall)
        play_dma_to(static_cast<uint32_t>(dma_progress_at(now) / kTimerHz));
    else
        discard_speaker_audio();
}

void change_dma_rate(unsigned rate) {
    if (dma_on()) {
        const uint64_t now = time_base();
        // Leave an overdue buffer on its old clock until the completion poll.
        if (now < dma_end()) {
            const uint64_t progress = dma_progress_at(now);
            play_dma_to(static_cast<uint32_t>(progress / kTimerHz));
            g_dma_t0 = now;
            g_dma_progress = progress;
            g_dma_active_rate = rate;
        }
    }
    g_dma_rate = rate;
}

void poll() {
    ai_poll();
    if (active() && !g_line_posted) {  // raised while the OS had it masked
        const uint32_t mask = interrupt_mask();
        for (uint16_t flag : {kAid, kAram, kDspFlag})
            if ((active() & flag) && !(mask & (0x80000000u >> os_interrupt_for(flag)))) {
                update_line();
                break;
            }
    }
    if (!dma_on()) return;
    const uint64_t now = time_base();
    const uint64_t end = dma_end();
    if (now < end) return;
    // 100 ms or more behind (a stall): the next period starts now rather than when it was due (the
    // time is lost; the buffer that ended late went to the host as it started), and the DMA still
    // reloads and asks AX for a fresh one now. (Leaving without either put off the interrupt that
    // queues the next.)
    const bool stalled = now - end >= kDmaStall;
    if (stalled) {
        rt::log("audio: %llu ms behind, skipping ahead", static_cast<unsigned long long>((now - end) * 1000 / kTimerHz));
        discard_speaker_audio();
    } else {
        ++g_stats.dma_periods;
    }
    // The deadline rounds up to a timer tick. Carry the sub-tick overshoot
    // into the next buffer so successive DMA periods stay on the sample clock.
    const uint64_t overshoot = (end - g_dma_t0) * g_dma_active_rate - (dma_length() - g_dma_progress);
    const uint64_t next_progress = stalled ? 0 : overshoot * g_dma_rate / g_dma_active_rate;
    g_dma_current = g_dma_source;
    g_dma_blocks = g_dma_control & 0x7FFF;
    if (!g_dma_blocks) rt::fatal(nullptr, "the audio DMA reloaded a buffer of 0 blocks");
    start_dma_clock(stalled ? now : end, next_progress);
    play_dma_to(g_dma_blocks * 8);  // (as it starts)
    raise_flag(kAid);
}
uint64_t deadline() {
    uint64_t t = ai_deadline();
    if (dma_on()) t = std::min(t, dma_end());
    return t;
}

// --- registers ---

uint16_t dsp_read16(Cpu& c, uint32_t off) {
    switch (off) {
        case 0x00: return static_cast<uint16_t>(g_cpu_mail >> 16) & 0x7FFF;  // (a mail is taken at once: bit 15 never shows)
        case 0x02: return static_cast<uint16_t>(g_cpu_mail);
        case 0x04: return static_cast<uint16_t>(dsp_mailbox() >> 16);
        case 0x06: return read_dsp_mail_low();
        case 0x0A: return g_control | read_dsp_bits();
        case 0x30: return static_cast<uint16_t>(g_dma_source >> 16);
        case 0x32: return static_cast<uint16_t>(g_dma_source);
        case 0x36: return g_dma_control;
        case 0x3A: {
            if (!dma_on()) return 0;
            const uint64_t played = dma_progress_at(time_base()) / (8 * kTimerHz);
            const uint64_t left = played >= g_dma_blocks ? 0 : g_dma_blocks - played;
            return static_cast<uint16_t>(left > 0 ? left - 1 : 0);
        }
        default:
            if (off >= 0x12 && off < 0x2C) return g_ar[(off - 0x12) / 2];
            rt::fatal(&c, "load from DSP register %04X: not handled", off);
    }
}
void dsp_write16(Cpu& c, uint32_t off, uint16_t v) {
    switch (off) {
        case 0x00: g_cpu_mail = (g_cpu_mail & 0xFFFF) | (uint32_t{v} << 16); return;
        case 0x02:
            g_cpu_mail = (g_cpu_mail & 0xFFFF0000u) | v;
            mail_to_dsp(c, g_cpu_mail);
            return;
        case 0x04: case 0x06: {
            // The mailbox from the DSP is the DSP's to write: the CPU's stores to it go nowhere and the
            // mail waiting stays as it is, as on the console (this stopped the game). Said once.
            static bool said = false;
            if (!std::exchange(said, true)) rt::log("dsp: the CPU wrote %04X to the DSP's outgoing mailbox (%02X): ignored", v, off);
            return;
        }
        case 0x0A: {
            // Bits 12-15 have nothing behind them: written, they do nothing (this stopped the game). Said once.
            static bool said_top = false;
            if ((v & 0xF000) && !std::exchange(said_top, true)) rt::log("dsp: DSP control written with %04X: its top four bits do nothing", v);
            v &= 0x0FFF;
            // A flag written 1 is cleared; the enables are as written.
            g_control = static_cast<uint16_t>((v & (kFlags << 1)) | (g_control & kFlags & ~v));
            if (v & kReset) {  // (a reset stops the audio DMA as well)
                stop_dma();
                g_dma_control = 0;
            }
            write_dsp_bits(v);
            update_line();
            return;
        }
        case 0x30: g_dma_source = (g_dma_source & 0xFFFF) | (uint32_t(v & 0x1FFF) << 16); return;
        case 0x32: g_dma_source = (g_dma_source & 0xFFFF0000u) | (v & 0xFFE0); return;
        case 0x36: {
            const bool was = dma_on();
            if (was && !(v & 0x8000)) stop_dma();
            g_dma_control = v;
            if (!was && dma_on()) {  // starts with the source as it is now; asks for the next at once
                g_dma_current = g_dma_source;
                g_dma_blocks = v & 0x7FFF;
                if (!g_dma_blocks) rt::fatal(&c, "the audio DMA was started with 0 blocks");
                start_dma_clock(time_base());
                play_dma_to(g_dma_blocks * 8);  // (as it starts)
                raise_flag(kAid);
            }
            return;
        }
        default:
            if (off >= 0x12 && off < 0x2C) {
                if (off == 0x2A)
                    rt::fatal(&c, "an ARAM DMA was started (the Wii has no ARAM): not handled");
                g_ar[(off - 0x12) / 2] = v;
                return;
            }
            rt::fatal(&c, "store of %04X to DSP register %04X: not handled", v, off);
    }
}
uint32_t dsp_read(Cpu& c, uint32_t a, unsigned size) {
    const uint32_t off = a & 0x1FF;
    if (size == 2) return dsp_read16(c, off);
    if (size == 4) {
        const uint32_t hi = dsp_read16(c, off);
        return (hi << 16) | dsp_read16(c, off + 2);
    }
    rt::fatal(&c, "load of %u bytes from DSP register %04X", size, off);
}
void dsp_write(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    const uint32_t off = a & 0x1FF;
    if (size == 2) return dsp_write16(c, off, static_cast<uint16_t>(v));
    if (size == 4) {
        dsp_write16(c, off, static_cast<uint16_t>(v >> 16));
        return dsp_write16(c, off + 2, static_cast<uint16_t>(v));
    }
    rt::fatal(&c, "store of %u bytes to DSP register %04X", size, off);
}

uint32_t ai_counter() {
    uint32_t n = g_ai_counter;
    if (g_ai_control & 1) n += static_cast<uint32_t>((time_base() - g_ai_counter_t0) * ai_stream_rate() / kTimerHz);
    return n;
}
// When the running counter next moves on (note_register_change: a loop may be timing it).
uint64_t ai_counter_next_step() {
    const uint64_t rate = ai_stream_rate();
    const uint64_t steps = (time_base() - g_ai_counter_t0) * rate / kTimerHz + 1;
    return g_ai_counter_t0 + (steps * kTimerHz + rate - 1) / rate;
}
void ai_counter_restart(uint32_t value) {
    g_ai_counter = value;
    g_ai_counter_t0 = time_base();
}
uint32_t ai_read(Cpu& c, uint32_t a, unsigned size) {
    if (size != 4) rt::fatal(&c, "load of %u bytes from AI register %08X", size, a);
    switch (a & 0x1F) {
        case 0x00: return g_ai_control;
        case 0x04: return g_ai_volume;
        case 0x08:
            if (g_ai_control & 1) note_register_change(ai_counter_next_step());
            return ai_counter();
        case 0x0C: return g_ai_timing;
        default: rt::fatal(&c, "load from AI register %08X: not handled", a);
    }
}
void ai_write(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    if (size != 4) rt::fatal(&c, "store of %u bytes to AI register %08X", size, a);
    switch (a & 0x1F) {
        case 0x00: {
            ai_poll();  // (counts reached before this write, under the old setting)
            const uint32_t counter = ai_counter();
            if ((v ^ g_ai_control) & 3) ai_counter_restart(counter);  // run, stop or stream-rate change, keeping the count
            const bool was_enabled = (g_ai_control & kAiIntEnable) != 0;
            // The flag stays unless written 1 (it was cleared by every write).
            const uint32_t flag = (v & kAiInt) ? 0 : (g_ai_control & kAiInt);
            g_ai_control = (v & 0x57 & ~kAiInt) | flag;
            if (v & 0x20) ai_counter_restart(0);
            g_ai_seen = ai_counter();
            note_deadline(ai_deadline());  // (a loop asleep until the next event wakes for it)
            // Enabled while raised: the line is up at once (a level, as the PI sees it).
            if (!was_enabled && (g_ai_control & kAiIntEnable) && (g_ai_control & kAiInt)) raise_interrupt(kAiInterrupt);
            const unsigned rate = (v & 0x40) ? 32000 : 48000;
            if (rate != g_dma_rate) {
                change_dma_rate(rate);
                rt::log("audio: DMA rate %u Hz", rate);
            }
            return;
        }
        case 0x04: g_ai_volume = v; return;
        case 0x08: ai_poll(); ai_counter_restart(v); g_ai_seen = v; note_deadline(ai_deadline()); return;
        case 0x0C: ai_poll(); g_ai_timing = v; note_deadline(ai_deadline()); return;
        default: rt::fatal(&c, "store of %08X to AI register %08X: not handled", v, a);
    }
}

}  // namespace

namespace dsp {
void push_mail(uint32_t mail, bool interrupt) { queue_dsp_mail(mail, interrupt); }
void reset_to_rom() { set_dsp_program(DspProgram::Rom); }
uint8_t* physical(Cpu* c, uint32_t address, uint32_t size) {
    const uint32_t a = address & 0x1FFFFFFFu;  // the DSP's DMA ignores the cached/uncached segment bits
    // (The size against what is left: address and size added could wrap past 4 GB and pass.)
    if (a < 0x01800000u && size <= 0x01800000u - a) return rt::guest_ptr(0x80000000u | a);
    if (a >= 0x10000000u && a < 0x14000000u && size <= 0x14000000u - a) return rt::guest_ptr(0x80000000u | a);
    rt::fatal(c, "the DSP reached %u bytes at %08X: outside MEM1 and MEM2", size, address);
}
AudioStats& stats() { return g_stats; }
}  // namespace dsp

void init_audio() {
    map_mmio({0xCC005000u, 0xCC005200u, "the DSP", dsp_read, dsp_write});
    map_mmio({0xCD006C00u, 0xCD006C20u, "the audio interface", ai_read, ai_write});
    add_timer_source(poll, deadline);
}
void dsp_interrupt_enables(uint32_t os_mask) {
    uint16_t enables = 0;
    if (!(os_mask & (0x80000000u >> 5))) enables |= kAid << 1;
    if (!(os_mask & (0x80000000u >> 6))) enables |= kAram << 1;
    if (!(os_mask & (0x80000000u >> 7))) enables |= kDspFlag << 1;
    g_control = static_cast<uint16_t>((g_control & ~0x0150u) | enables);
    update_line();
}
void set_audio_sink(AudioSink sink, void* user) {
    g_sink = sink;
    g_sink_user = user;
}
const AudioStats& audio_stats() { return g_stats; }

}  // namespace punchout
