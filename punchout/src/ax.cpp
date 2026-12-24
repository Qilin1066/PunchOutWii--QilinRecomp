// The DSP's AX microcode, done natively: the sound mixer of Nintendo's Wii library.
//
// This file was written on 24 December 2026 from a specification in words, without sight of the
// earlier one. The specification's grounds are the behaviour of the games' own microcode, run on
// made-up sounds and lists, the games' code that talks to it, and public documents: Nintendo's US
// patents 7,369,665 (the mixer: main and aux buses, volume ramps, time delay, surround) and
// 6,643,744 (the accelerator that reads samples: a ring from start to end address, in 4, 8 or 16
// bit units), and libogc's DSP task mails. Where a rule is this project's own choice and not the
// console's, the comment says so.
//
// Every 3 ms the game sends a command list. A frame is 96 samples at 32 kHz in 32-bit buses, and 18
// samples at 6 kHz in the buses of the Wii Remotes' speakers. Guest memory is big-endian; "word"
// is 16 bits here and "long" 32, as in the DSP's own documents.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <numbers>

#include "audio.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/rt/system.hpp"

namespace punchout {
namespace {

namespace rt = qilin::rt;

// The two versions met. They differ only in the compressor's release (see compress()).
constexpr uint32_t kSportsVersion = 0x347112BAu;  // Wii Sports, Wii Play, Wii Fit
constexpr uint32_t kResortVersion = 0x4CC52064u;  // Wii Sports Resort, Wii Party, Wii Fit Plus, Punch-Out!!

constexpr unsigned kFrame = 96;
constexpr unsigned kRemoteFrame = 18;
constexpr uint16_t kUnity = 0x8000;       // a volume of 1
constexpr unsigned kMaxListWords = 512;   // our bound; the games send 64
constexpr unsigned kMaxVoices = 256;      // our bound; the games link 96

// --- numbers ---

constexpr int32_t clamp16(int64_t v) { return static_cast<int32_t>(std::clamp<int64_t>(v, -32768, 32767)); }
constexpr int32_t clamp16(int32_t v) { return std::clamp<int32_t>(v, -32768, 32767); }
// Sums in the buses wrap instead of overflowing.
constexpr int32_t add(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); }
constexpr int32_t subtract(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b)); }
// A long times a volume, rounded down.
constexpr int64_t scale(int32_t v, uint16_t volume) { return (int64_t{v} * volume) >> 15; }

uint16_t load16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}
uint32_t load32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}
void store16(uint8_t* p, uint16_t v) {
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    std::memcpy(p, &v, 2);
}
void store32(uint8_t* p, uint32_t v) {
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    std::memcpy(p, &v, 4);
}

// --- state ---

enum Channel : unsigned { kLeft, kRight, kSurround };
enum Group : unsigned { kMain, kAuxA, kAuxB, kAuxC };

struct Buses {
    alignas(64) int32_t mix[4][3][kFrame];           // by Group, then Channel
    alignas(64) int32_t remote[4][2][kRemoteFrame];  // by Wii Remote, then main and aux
};
Buses g_buses;

enum class Waiting { List, Address, Task };

struct State {
    uint32_t version = 0;
    Waiting waiting = Waiting::List;
    uint32_t list_bytes = 0;
    uint16_t master_volume = kUnity;                         // the last frame's
    std::array<uint16_t, 3> aux_volume = {kUnity, kUnity, kUnity};  // the last frame's, aux A, B, C
    uint16_t compressor_counter = 0;
};
State g_state;

// --- guest memory ---

// Whether the DSP can read these bytes: MEM1 and MEM2.
bool in_memory(uint32_t a, uint32_t size) {
    return (a < 0x01800000u && size <= 0x01800000u - a) || (a >= 0x10000000u && a < 0x14000000u && size <= 0x14000000u - a);
}

void load_longs(rt::Cpu* c, uint32_t address, int32_t* out, unsigned count) {
    const uint8_t* p = dsp::physical(c, address, count * 4);
    for (unsigned k = 0; k < count; ++k) out[k] = static_cast<int32_t>(load32(p + 4 * k));
}
void store_longs(rt::Cpu* c, uint32_t address, const int32_t* in, unsigned count) {
    uint8_t* p = dsp::physical(c, address, count * 4);
    for (unsigned k = 0; k < count; ++k) store32(p + 4 * k, static_cast<uint32_t>(in[k]));
}

// --- the resampling tables ---

// Three tables of 128 phases of four taps, signed, 32768 being 1, the oldest sample's tap first.
// On the console they are in the DSP's coefficient ROM, which no disc holds.
using Taps = std::array<int16_t, 4>;
std::array<std::array<Taps, 128>, 3> g_tables;

// The project's own tables, for players without a dump of the ROM: a sinc cut off at a half, three
// quarters and all of the band, under a squared-cosine window four samples wide.
void compute_tables() {
    constexpr double kPi = std::numbers::pi;
    constexpr double kCutoff[3] = {0.5, 0.75, 1.0};
    for (unsigned t = 0; t < 3; ++t)
        for (unsigned phase = 0; phase < 128; ++phase) {
            double h[4], sum = 0;
            for (unsigned k = 0; k < 4; ++k) {
                const double x = double(k) - 1.0 - phase / 128.0;
                const double angle = kPi * kCutoff[t] * x;
                const double window = std::cos(kPi * x / 4);
                h[k] = (x == 0 ? 1.0 : std::sin(angle) / angle) * window * window;
                sum += h[k];
            }
            for (unsigned k = 0; k < 4; ++k) g_tables[t][phase][k] = static_cast<int16_t>(std::lround(h[k] / sum * 32767));
        }
}

// Once: the player's own dump of the ROM if there is one, else our tables.
void prepare_tables() {
    static bool ready = false;
    if (ready) return;
    ready = true;
    std::ifstream file(qilin::host::user_folder() / "dsp_coef.bin", std::ios::binary);
    if (file) {
        std::array<char, 4097> bytes;  // one more than the ROM has, to see a longer file
        file.read(bytes.data(), bytes.size());
        if (file.gcount() == 4096) {
            for (unsigned i = 0; i < 3 * 128 * 4; ++i) {
                uint8_t word[2];
                std::memcpy(word, bytes.data() + 2 * i, 2);
                g_tables[i / 512][i / 4 % 128][i % 4] = static_cast<int16_t>(load16(word));
            }
            rt::log("sound: resampling with the player's dsp_coef.bin");
            return;
        }
        rt::log("sound: dsp_coef.bin isn't 4096 bytes long: resampling with the built-in tables");
    } else {
        rt::log("sound: no dsp_coef.bin in the user folder: resampling with the built-in tables");
    }
    compute_tables();
}

// --- a voice's block ---

// Offsets in words. The block is 160 words long; the last 12 mean nothing.
constexpr unsigned kBlockWords = 160;
constexpr unsigned kUsedWords = 148;
enum Word : unsigned {
    kNext = 0,
    kConverter = 4,
    kTable = 5,
    kMixerControl = 6,
    kRunning = 8,
    kType = 9,
    kVolumes = 10,  // twelve pairs of volume and step
    kDelayOn = 34,
    kDelayBuffer = 35,
    kDelayOffsets = 37,  // left, right
    kDelayTargets = 39,  // left, right
    kLast = 41,          // the last sample's part in each bus
    kEnvelope = 53,      // volume, step
    kLoop = 55,
    kFormat = 56,
    kStart = 57,
    kEnd = 59,
    kCurrent = 61,
    kCoefficients = 63,
    kGain = 79,
    kPredictor = 80,
    kHistory = 81,
    kRatio = 83,
    kFraction = 85,
    kLastInputs = 86,
    kLoopPredictor = 90,
    kLoopHistory = 91,
    kLowPassOn = 93,
    kLowPass = 94,
    kBiquadOn = 97,
    kBiquad = 98,
    kRemoteOn = 107,
    kRemoteControl = 108,
    kRemoteVolumes = 109,  // eight pairs of volume and step
    kRemoteLast = 125,
    kRemoteFraction = 133,
    kRemoteInputs = 134,
    kRemoteFilterKind = 138,
    kRemoteFilter = 139,
};

struct Block {
    std::array<uint16_t, kUsedWords> words;
    int32_t number(unsigned i) const { return static_cast<int16_t>(words[i]); }
    uint32_t address(unsigned i) const { return uint32_t{words[i]} << 16 | words[i + 1]; }
    void set(unsigned i, int32_t v) { words[i] = static_cast<uint16_t>(v); }
};

// --- the accelerator ---

// The DSP's hardware that reads a sample at a time and decodes it (US patent 6,643,744), with what the
// microcode does at the end of the sound. Addresses count units of 4, 8 or 16 bits.
class Accelerator {
public:
    Accelerator(rt::Cpu* c, const Block& block)
        : cpu_(c),
          block_(block),
          start_(block.address(kStart) & 0x3FFFFFFFu),
          end_(block.address(kEnd) & 0x3FFFFFFFu),
          current_(block.address(kCurrent) & kCurrentBits),
          predictor_(block.words[kPredictor]),
          y1_(block.number(kHistory)),
          y2_(block.number(kHistory + 1)) {
        const unsigned format = block.words[kFormat];
        const unsigned unit = format & 3, mode = format >> 2 & 3, gain = format >> 4 & 3;
        if (mode == 0 && unit == 0) {
            kind_ = Kind::Adpcm;
        } else if (mode == 2 && (unit == 1 || unit == 2) && gain != 3) {
            kind_ = unit == 1 ? Kind::Pcm8 : Kind::Pcm16;
            shift_ = gain == 0 ? 11 : gain == 1 ? 0 : 16;
        } else {
            // Our choice, for formats no game uses: silence, said once for each, and the game goes on. The voice
            // stays where it is in its sound.
            kind_ = Kind::Silent;
            static uint64_t logged = 0;  // a bit for each of the 64 formats
            const uint64_t bit = uint64_t{1} << (format & 63);
            if (!(logged & bit)) rt::log("AX: a voice has sample format %04X, which isn't known: silence", format);
            logged |= bit;
        }
    }

    // The next `count` samples.
    void read(int16_t* out, unsigned count) {
        while (count && !ended_ && kind_ != Kind::Silent) {
            const unsigned done = kind_ == Kind::Adpcm ? read_adpcm(out, count) : read_pcm(out, count);
            out += done;
            count -= done;
        }
        std::fill_n(out, count, int16_t{0});  // past the end of a sound that doesn't loop, or an unknown format
    }

    void save(Block& block) const {
        block.words[kCurrent] = static_cast<uint16_t>(current_ >> 16);
        block.words[kCurrent + 1] = static_cast<uint16_t>(current_);
        block.words[kPredictor] = predictor_;
        block.set(kHistory, y1_);
        block.set(kHistory + 1, y2_);
        if (ended_) block.words[kRunning] = 0;
    }

private:
    enum class Kind { Adpcm, Pcm8, Pcm16, Silent };
    static constexpr uint32_t kCurrentBits = ~0x40000000u;
    static constexpr uint32_t kByteBits = 0x13FFFFFFu;
    static constexpr uint32_t kPage = 4096;

    // The bytes at `address`, and how many follow in one piece: to the end of the page, or at the edge of
    // memory to the next multiple of 8. Outside memory they are 0 (our choice; the game goes on).
    const uint8_t* bytes(uint32_t address, uint32_t& available) {
        const uint32_t page = address & ~(kPage - 1), offset = address & (kPage - 1);
        if (page != page_) {
            if (!in_memory(page, kPage)) {
                static constexpr uint8_t kNothing[8] = {};
                available = 8 - (address & 7);
                const uint32_t eight = address & ~7u;
                if (in_memory(eight, 8)) return dsp::physical(cpu_, eight, 8) + (address & 7);
                static bool logged = false;
                if (!logged) rt::log("AX: a voice reads samples at %08X, outside memory: silence", address);
                logged = true;
                return kNothing + (address & 7);
            }
            page_bytes_ = dsp::physical(cpu_, page, kPage);
            page_ = page;
        }
        available = kPage - offset;
        return page_bytes_ + offset;
    }

    // At most `count` units from the current one, not past the end address.
    unsigned up_to_end(unsigned count) const {
        return end_ >= current_ && end_ - current_ < count ? end_ - current_ + 1 : count;
    }

    // The coefficients the predictor chooses.
    int32_t coefficient(unsigned i) const { return block_.number(kCoefficients + (predictor_ >> 4 & 7) * 2 + i); }

    // Nintendo's DSP-ADPCM: frames of 16 nibbles, two of header and 14 samples. Reads to the end of
    // the frame at most: only there or at the end address can anything but +1 happen to the address.
    unsigned read_adpcm(int16_t* out, unsigned count) {
        const unsigned first = current_ & 15;
        const unsigned run = up_to_end(std::min(count, 16 - first));
        uint32_t available;
        const uint8_t* frame = bytes(current_ / 2 & kByteBits & ~7u, available);  // 8 bytes at least
        const int64_t c1 = coefficient(0), c2 = coefficient(1);
        const int32_t step = 1 << (predictor_ & 15);
        int32_t y1 = y1_, y2 = y2_;
        for (unsigned k = 0; k < run; ++k) {
            const unsigned at = first + k;
            const int32_t nibble = (at & 1 ? frame[at / 2] & 15 : frame[at / 2] >> 4);
            const int32_t signed_nibble = (nibble ^ 8) - 8;
            const int32_t y = clamp16(signed_nibble * step + static_cast<int32_t>((1024 + c1 * y1 + c2 * y2) >> 11));
            y2 = y1;
            y1 = y;
            out[k] = static_cast<int16_t>(y);
        }
        y1_ = y1;
        y2_ = y2;
        current_ = (current_ + run) & kCurrentBits;

        // The first two cases are how the hardware behaves with an end address on a header: known from
        // behaviour only. They loop without telling the microcode.
        if (current_ % 16 == 0 && current_ == end_) {
            current_ = (start_ + 1) & kCurrentBits;
        } else if (current_ % 16 == 0 && current_ + 1 == end_) {
            current_ = start_;
        } else if (current_ % 16 == 0) {
            predictor_ = *bytes(current_ / 2 & kByteBits, available) & 0x7F;
            current_ = (current_ + 2) & kCurrentBits;
            if (current_ == end_ + 3) at_end();
        } else if (current_ == end_ + 1) {
            at_end();
        }
        return run;
    }

    unsigned read_pcm(int16_t* out, unsigned count) {
        const bool wide = kind_ == Kind::Pcm16;
        uint32_t available;
        const uint8_t* in = bytes((wide ? current_ * 2 : current_) & kByteBits, available);
        const unsigned run = up_to_end(std::min<unsigned>(count, wide ? available / 2 : available));
        const int32_t gain = block_.number(kGain), c1 = coefficient(0), c2 = coefficient(1);
        if (c1 == 0 && c2 == 0 && (wide ? gain == 0x0800 && shift_ == 11 : gain == 0x0100 && shift_ == 0)) {
            // What the library asks for: the sample itself, a byte becoming a word's high half.
            if (wide)
                for (unsigned k = 0; k < run; ++k) out[k] = static_cast<int16_t>(load16(in + 2 * k));
            else
                for (unsigned k = 0; k < run; ++k) out[k] = static_cast<int16_t>(in[k] << 8);
            y2_ = run > 1 ? out[run - 2] : y1_;
            y1_ = out[run - 1];
        } else {
            for (unsigned k = 0; k < run; ++k) {
                const int32_t x = wide ? static_cast<int16_t>(load16(in + 2 * k)) : static_cast<int8_t>(in[k]);
                const int64_t y = int64_t{(gain * x) >> shift_} + ((c1 * y1_) >> shift_) + ((c2 * y2_) >> shift_);
                out[k] = static_cast<int16_t>(y);  // wraps, unlike ADPCM
                y2_ = y1_;
                y1_ = out[k];
            }
        }
        current_ = (current_ + run) & kCurrentBits;
        if (current_ == end_ + 1) at_end();
        return run;
    }

    // The sample at the end address has been read: back to the start, and the microcode's interrupt.
    void at_end() {
        current_ = start_;
        if (block_.words[kLoop] != 1) {
            ended_ = true;
            return;
        }
        predictor_ = block_.words[kLoopPredictor];
        if (block_.words[kType] == 1) return;  // a stream goes on from what was just played
        y1_ = block_.number(kLoopHistory);
        y2_ = block_.number(kLoopHistory + 1);
    }

    rt::Cpu* cpu_;
    const Block& block_;
    Kind kind_ = Kind::Adpcm;
    unsigned shift_ = 0;
    uint32_t start_, end_, current_;
    uint16_t predictor_;
    int32_t y1_, y2_;  // the last output and the one before it
    bool ended_ = false;
    uint32_t page_ = ~0u;
    const uint8_t* page_bytes_ = nullptr;
};

// --- rate conversion ---

// Output k is the four inputs at inputs + first[k] times the four taps of its phase, the sum divided by 32768,
// rounded down and clamped. Four products can pass 32 bits, so the bits below 32768 are added up apart from
// those above: the result is the same and everything stays in 32-bit lanes.
template <unsigned count>
void polyphase(const std::array<Taps, 128>& table, const uint16_t* fractions, const uint16_t* first, const int16_t* inputs, int16_t* out) {
    alignas(32) int16_t taps[4 * count], s[4 * count];
    for (unsigned k = 0; k < count; ++k) {
        std::memcpy(taps + 4 * k, table[fractions[k] >> 9].data(), 8);
        std::memcpy(s + 4 * k, inputs + first[k], 8);
    }
    alignas(32) int32_t products[4 * count];
    for (unsigned i = 0; i < 4 * count; ++i) products[i] = taps[i] * s[i];
    for (unsigned k = 0; k < count; ++k) {
        const int32_t* p = products + 4 * k;
        const int32_t above = (p[0] >> 15) + (p[1] >> 15) + (p[2] >> 15) + (p[3] >> 15);
        const int32_t below = (p[0] & 0x7FFF) + (p[1] & 0x7FFF) + (p[2] & 0x7FFF) + (p[3] & 0x7FFF);
        out[k] = static_cast<int16_t>(clamp16(above + (below >> 15)));
    }
}

// A frame of the voice at 32 kHz. For each output sample the position goes up by the ratio, as many new
// inputs come in as its whole part says, and the output is made from the last four.
void convert(Accelerator& in, Block& block, int16_t (&out)[kFrame]) {
    const unsigned converter = block.words[kConverter];
    if (converter >= 2) {  // 2 is none; the microcode has no higher number, taken as none (our choice)
        in.read(out, kFrame);
        for (unsigned i = 0; i < 4; ++i) block.set(kLastInputs + i, out[kFrame - 4 + i]);
        return;
    }
    const uint32_t ratio = block.address(kRatio);
    uint32_t fraction = block.words[kFraction];

    constexpr unsigned kRoom = 8 * kFrame;  // new inputs read in one go: ratios to 8
    alignas(32) int16_t inputs[4 + kRoom];
    for (unsigned i = 0; i < 4; ++i) inputs[i] = static_cast<int16_t>(block.words[kLastInputs + i]);
    // For each output its fraction and where its four inputs, oldest first, are.
    uint16_t fractions[kFrame];
    uint16_t first[kFrame];
    const uint64_t total = (uint64_t{fraction} + uint64_t{ratio} * kFrame) >> 16;
    const int16_t* last_four;
    if (total <= kRoom) {
        in.read(inputs + 4, static_cast<unsigned>(total));
        uint32_t taken = 0;
        for (unsigned k = 0; k < kFrame; ++k) {
            const uint64_t position = uint64_t{fraction} + ratio;
            fraction = static_cast<uint16_t>(position);
            taken += static_cast<uint32_t>(position >> 16);
            fractions[k] = static_cast<uint16_t>(fraction);
            first[k] = static_cast<uint16_t>(taken);
        }
        last_four = inputs + total;
    } else {
        // Faster than any real voice: keep each output's four, drop the rest.
        int16_t four[4], skipped[256];
        std::copy_n(inputs, 4, four);
        for (unsigned k = 0; k < kFrame; ++k) {
            const uint64_t position = uint64_t{fraction} + ratio;
            fraction = static_cast<uint16_t>(position);
            uint32_t wanted = static_cast<uint32_t>(position >> 16);
            while (wanted > 4) {
                const uint32_t part = std::min<uint32_t>(wanted - 4, 256);
                in.read(skipped, part);
                wanted -= part;
            }
            std::copy(four + wanted, four + 4, four);
            in.read(four + 4 - wanted, wanted);
            fractions[k] = static_cast<uint16_t>(fraction);
            first[k] = static_cast<uint16_t>(4 * k);
            std::copy_n(four, 4, inputs + 4 * k);
        }
        last_four = inputs + 4 * (kFrame - 1);
    }

    const unsigned table = block.words[kTable];
    if (converter == 0 && table <= 2) {
        polyphase<kFrame>(g_tables[table], fractions, first, inputs, out);
    } else {
        // Linear, between the two oldest of the four, as the microcode has it. A table above 2, which the
        // ROM doesn't have, comes here too (our choice).
        for (unsigned k = 0; k < kFrame; ++k) {
            const int32_t f = fractions[k];
            const int16_t* s = inputs + first[k];
            out[k] = static_cast<int16_t>((s[0] * (65536 - f) + s[1] * f) >> 16);
        }
    }
    block.words[kFraction] = static_cast<uint16_t>(fraction);
    for (unsigned i = 0; i < 4; ++i) block.set(kLastInputs + i, last_four[i]);
}

// --- envelope and filters ---

void envelope(Block& block, int16_t (&s)[kFrame]) {
    const uint16_t volume = block.words[kEnvelope], step = block.words[kEnvelope + 1];
    if (volume == kUnity && step == 0) return;
    for (unsigned k = 0; k < kFrame; ++k) {
        const uint16_t v = static_cast<uint16_t>(volume + k * step);
        s[k] = static_cast<int16_t>(clamp16((int32_t{s[k]} * v) >> 15));
    }
    block.words[kEnvelope] = static_cast<uint16_t>(volume + kFrame * step);
}

// `state`: the word that holds the previous output, then a0 and b0, both unsigned.
void low_pass(Block& block, unsigned state, int16_t (&s)[kFrame]) {
    const int64_t a0 = block.words[state + 1], b0 = block.words[state + 2];
    int32_t y = block.number(state);
    for (int16_t& x : s) {
        y = clamp16(static_cast<int32_t>((a0 * x + b0 * y) >> 15));
        x = static_cast<int16_t>(y);
    }
    block.set(state, y);
}

// `state`: the first of x1, x2, y1, y2, b0, b1, b2, a1, a2. 0x4000 is 1, and the feedback is added.
void biquad(Block& block, unsigned state, int16_t (&s)[kFrame]) {
    int32_t x1 = block.number(state), x2 = block.number(state + 1);
    int32_t y1 = block.number(state + 2), y2 = block.number(state + 3);
    const int64_t b0 = block.number(state + 4), b1 = block.number(state + 5), b2 = block.number(state + 6);
    const int64_t a1 = block.number(state + 7), a2 = block.number(state + 8);
    for (int16_t& sample : s) {
        const int32_t x = sample;
        const int64_t t = b0 * x + b1 * x1 + b2 * x2 + a1 * y1 + a2 * y2;
        const int32_t y = clamp16(static_cast<int32_t>((t + 8191 + (t >> 14 & 1)) >> 14));  // to the nearest, halves to even
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        sample = static_cast<int16_t>(y);
    }
    block.set(state, x1);
    block.set(state + 1, x2);
    block.set(state + 2, y1);
    block.set(state + 3, y2);
}

// --- mixing a voice into the buses ---

// floor(s * v / 32768) for a volume v from 0 to 65535. With w the same 16 bits read as signed, s * v is
// s * w, plus s * 65536 if w is negative: this way both factors have 16 bits, which vector units multiply fast.
inline int32_t part(int32_t s, int32_t w) { return ((s * w) >> 15) + ((s * 2) & (w >> 15)); }

// Adds `count` samples times the volume at words[pair] to the bus, the step beside it added for each
// sample if `ramped`. Returns the last sample's part, as the block keeps it.
template <unsigned count>
uint16_t mix(int32_t* bus, const int16_t* s, Block& block, unsigned pair, bool ramped) {
    const uint16_t volume = block.words[pair], step = block.words[pair + 1];
    int32_t last;
    if (ramped && step) {
        for (unsigned k = 0; k < count; ++k) bus[k] = add(bus[k], part(s[k], static_cast<int16_t>(volume + k * step)));
        last = part(s[count - 1], static_cast<int16_t>(volume + (count - 1) * step));
        block.words[pair] = static_cast<uint16_t>(volume + count * step);
    } else {
        if (volume == 0) return 0;
        const int32_t w = static_cast<int16_t>(volume);
        for (unsigned k = 0; k < count; ++k) bus[k] = add(bus[k], part(s[k], w));
        last = part(s[count - 1], w);
    }
    return static_cast<uint16_t>(clamp16(last));
}

// The ear nearer to a sound hears it up to 1 ms earlier: a line of the last 32 samples in guest memory.
struct Delay {
    alignas(32) int16_t line[32 + kFrame];  // the 32 before the frame, then the frame
    uint8_t* memory;

    Delay(rt::Cpu* c, const Block& block, const int16_t (&s)[kFrame]) : memory(dsp::physical(c, block.address(kDelayBuffer), 64)) {
        for (unsigned k = 0; k < 32; ++k) line[k] = static_cast<int16_t>(load16(memory + 2 * k));
        std::copy_n(s, kFrame, line + 32);
    }
    // The frame as the left (0) or right (1) hears it. An offset above 32 is taken as 32 (our choice).
    const int16_t* side(const Block& block, unsigned i) const { return line + std::min<unsigned>(block.words[kDelayOffsets + i], 32); }
    void finish(Block& block) {
        for (unsigned i = 0; i < 2; ++i) {
            uint16_t& offset = block.words[kDelayOffsets + i];
            const uint16_t target = block.words[kDelayTargets + i];
            if (offset < target) ++offset;
            else if (offset > target) --offset;
        }
        for (unsigned k = 0; k < 32; ++k) store16(memory + 2 * k, static_cast<uint16_t>(line[kFrame + k]));
    }
};

void mix_groups(Block& block, const int16_t* plain, const int16_t* left, const int16_t* right) {
    // Where each group's bits are in the mixer control, and its volumes left, right and surround in the block.
    struct Place { unsigned bits, left, right, surround; };
    static constexpr Place kPlaces[4] = {{0, 0, 1, 8}, {16, 2, 3, 9}, {21, 4, 5, 10}, {26, 6, 7, 11}};
    const uint32_t control = block.address(kMixerControl);
    for (unsigned g = 0; g < 4; ++g) {
        const Place& place = kPlaces[g];
        const uint32_t bits = control >> place.bits & 31;
        if (!bits) continue;
        // Bit 2 is both sides ramped and bit 4 the surround ramped, each by itself.
        const bool sides_ramped = bits & 4, surround_ramped = bits & 16;
        const bool undelayed = g == kAuxC && control >> 31;
        if (bits & (1 | 4))
            block.words[kLast + g] =
                mix<kFrame>(g_buses.mix[g][kLeft], undelayed ? plain : left, block, kVolumes + 2 * place.left, sides_ramped);
        if (bits & (2 | 4))
            block.words[kLast + 4 + g] =
                mix<kFrame>(g_buses.mix[g][kRight], undelayed ? plain : right, block, kVolumes + 2 * place.right, sides_ramped);
        if (bits & (8 | 16))
            block.words[kLast + 8 + g] =
                mix<kFrame>(g_buses.mix[g][kSurround], plain, block, kVolumes + 2 * place.surround, surround_ramped);
    }
}

// The voice for the Wii Remotes' speakers: a filter of its own, 6 kHz, and eight buses. Changes `s`.
void mix_remotes(Block& block, int16_t (&s)[kFrame]) {
    if (block.words[kRemoteFilterKind] == 2) biquad(block, kRemoteFilter, s);
    else if (block.words[kRemoteFilterKind] != 0) low_pass(block, kRemoteFilter, s);

    int16_t inputs[4 + kFrame];
    for (unsigned i = 0; i < 4; ++i) inputs[i] = static_cast<int16_t>(block.words[kRemoteInputs + i]);
    std::copy_n(s, kFrame, inputs + 4);
    uint16_t fractions[kRemoteFrame], first[kRemoteFrame];
    // 96 / 18 in 16.16, a little less: 95 or 96 inputs are taken. Always the first table.
    uint32_t position = block.words[kRemoteFraction];
    for (unsigned k = 0; k < kRemoteFrame; ++k) {
        position += 0x00055555;
        fractions[k] = static_cast<uint16_t>(position);
        first[k] = static_cast<uint16_t>(position >> 16);
    }
    int16_t out[kRemoteFrame];
    polyphase<kRemoteFrame>(g_tables[0], fractions, first, inputs, out);
    block.words[kRemoteFraction] = static_cast<uint16_t>(position);
    for (unsigned i = 0; i < 4; ++i) block.set(kRemoteInputs + i, inputs[(position >> 16) + i]);

    const unsigned control = block.words[kRemoteControl];
    for (unsigned i = 0; i < 8; ++i) {
        const unsigned bits = control >> (2 * i) & 3;
        if (!bits) continue;
        const unsigned remote = i / 2, aux = i % 2;
        block.words[kRemoteLast + 4 * aux + remote] =
            mix<kRemoteFrame>(g_buses.remote[remote][aux], out, block, kRemoteVolumes + 2 * i, bits & 2);
    }
}

void run_voice(rt::Cpu* c, uint8_t* memory) {
    Block block;
    for (unsigned i = 0; i < kUsedWords; ++i) block.words[i] = load16(memory + 2 * i);

    alignas(32) int16_t s[kFrame];
    Accelerator accelerator(c, block);
    convert(accelerator, block, s);
    accelerator.save(block);
    envelope(block, s);
    if (block.words[kLowPassOn]) low_pass(block, kLowPass, s);
    if (block.words[kBiquadOn]) biquad(block, kBiquad, s);

    std::fill_n(block.words.begin() + kLast, 12, uint16_t{0});
    std::fill_n(block.words.begin() + kRemoteLast, 8, uint16_t{0});
    if (block.words[kDelayOn]) {
        Delay delay(c, block, s);
        mix_groups(block, s, delay.side(block, 0), delay.side(block, 1));
        delay.finish(block);
    } else {
        mix_groups(block, s, s, s);
    }
    if (block.words[kRemoteOn]) mix_remotes(block, s);

    for (unsigned i = kConverter; i < kUsedWords; ++i) store16(memory + 2 * i, block.words[i]);
}

void run_voices(rt::Cpu* c, uint32_t address) {
    for (unsigned count = 0; address != 0; ++count) {
        if (count == kMaxVoices) {  // a list that loops must not hang the game
            static bool logged = false;
            if (!logged) rt::log("AX: the voice list goes on past %u blocks: the rest is left out", kMaxVoices);
            logged = true;
            return;
        }
        uint8_t* memory = dsp::physical(c, address, kBlockWords * 2);
        address = load32(memory + 2 * kNext);
        if (load16(memory + 2 * kRunning) != 1) continue;
        ++dsp::stats().voices;
        run_voice(c, memory);
    }
}

// --- the frame's commands ---

// Command 0: every bus starts as a value and a step per sample, which fade out what a stopped voice left.
void set_up_buses(rt::Cpu* c, uint32_t address) {
    const uint8_t* p = dsp::physical(c, address, 20 * 6);
    for (unsigned bus = 0; bus < 20; ++bus, p += 6) {
        const uint32_t value = load32(p);
        // A bus that starts at 0 stays there, whatever its step.
        const uint32_t step = value ? static_cast<uint32_t>(int32_t{static_cast<int16_t>(load16(p + 4))}) : 0;
        const bool remote = bus >= 12;
        int32_t* out = remote ? g_buses.remote[(bus - 12) / 2][bus % 2] : g_buses.mix[bus / 3][bus % 3];
        const unsigned count = remote ? kRemoteFrame : kFrame;
        for (unsigned k = 0; k < count; ++k) out[k] = static_cast<int32_t>(value + k * step);
    }
}

// Commands 1 to 3: the surround of the frame before goes into left and right.
void add_surround(rt::Cpu* c, unsigned command, uint32_t address) {
    int32_t in[2 * kFrame];
    load_longs(c, address, in, command == 3 ? 2 * kFrame : kFrame);
    int32_t* left = g_buses.mix[kMain][kLeft];
    int32_t* right = g_buses.mix[kMain][kRight];
    for (unsigned k = 0; k < kFrame; ++k) {
        switch (command) {
            case 1:  // stereo
                left[k] = add(left[k], in[k]);
                right[k] = add(right[k], in[k]);
                break;
            case 2:  // Dolby Surround: in opposite phase
                left[k] = subtract(left[k], in[k]);
                right[k] = add(right[k], in[k]);
                break;
            default:  // Pro Logic II: a channel for each side
                left[k] = add(left[k], in[k]);
                right[k] = subtract(right[k], in[kFrame + k]);
                break;
        }
    }
}

// The volume of each sample on the way from the last frame's volume to this one's, which becomes the last.
// The difference is a signed word: a change of 0x8000 or more goes the long way round, as on the console.
using VolumeRamp = std::array<uint16_t, kFrame>;
VolumeRamp ramp_volume(uint16_t& last, uint16_t now) {
    const int32_t difference = static_cast<int16_t>(now - last);
    VolumeRamp ramp;
    for (unsigned k = 0; k < kFrame; ++k) {
        // 1/96 in 65536ths is 683, 683, 682, again and again.
        const int32_t reached = static_cast<int32_t>((k + 1) / 3 * 2048 + (k + 1) % 3 * 683);
        ramp[k] = static_cast<uint16_t>(last + ((difference * reached) >> 16));
    }
    last = now;
    return ramp;
}

void add_scaled(int32_t (&bus)[kFrame], const int32_t* in, const VolumeRamp& volume) {
    for (unsigned k = 0; k < kFrame; ++k) bus[k] = add(bus[k], static_cast<int32_t>(scale(in[k], volume[k])));
}

// Out to the game's effects. No game sends address 0; if one did, low memory is spared (our choice).
void send(rt::Cpu* c, uint32_t address, const int32_t* in, unsigned count) {
    if (address) store_longs(c, address, in, count);
}

// Commands 5 to 7: an aux bus goes to the game's effects, and what they made of an earlier frame comes back.
void send_and_return(rt::Cpu* c, unsigned group, uint16_t volume, uint32_t to, uint32_t from) {
    int32_t(&bus)[3][kFrame] = g_buses.mix[group];
    send(c, to, bus[0], 3 * kFrame);
    load_longs(c, from, bus[0], 3 * kFrame);
    const VolumeRamp ramp = ramp_volume(g_state.aux_volume[group - kAuxA], volume);
    for (unsigned channel = 0; channel < 3; ++channel) add_scaled(g_buses.mix[kMain][channel], bus[channel], ramp);
}

// Commands 8 and 9: the same with four channels, for Pro Logic II. A channel of aux C is the fourth of aux A
// (its right) or aux B (its surround), and the fourth returned goes to aux C's left.
void send_and_return_four(rt::Cpu* c, unsigned group, uint16_t volume, const std::array<uint32_t, 6>& addresses) {
    int32_t(&aux_c)[3][kFrame] = g_buses.mix[kAuxC];
    send(c, addresses[0], g_buses.mix[group][0], 3 * kFrame);
    send(c, addresses[1], aux_c[group == kAuxA ? kRight : kSurround], kFrame);
    const VolumeRamp ramp = ramp_volume(g_state.aux_volume[group - kAuxA], volume);
    int32_t in[kFrame];
    for (unsigned channel = 0; channel < 4; ++channel) {
        load_longs(c, addresses[2 + channel], in, kFrame);
        add_scaled(channel < 3 ? g_buses.mix[kMain][channel] : aux_c[kLeft], in, ramp);
    }
}

// Command 10: a frame that reaches the threshold is turned down by a row of the table, and those after it by
// the rows of the release.
void compress(rt::Cpu* c, uint16_t threshold, uint16_t release, uint32_t table) {
    int32_t(&left)[kFrame] = g_buses.mix[kMain][kLeft];
    int32_t(&right)[kFrame] = g_buses.mix[kMain][kRight];
    const auto magnitude = [](int32_t v) { return v < 0 ? 0u - static_cast<uint32_t>(v) : static_cast<uint32_t>(v); };
    uint32_t peak = 0;
    for (unsigned k = 0; k < kFrame; ++k) peak = std::max(peak, std::max(magnitude(left[k]), magnitude(right[k])));

    uint16_t& counter = g_state.compressor_counter;
    uint32_t row;
    if (peak >= threshold) {
        row = counter;
        counter = release;
    } else if (counter) {
        --counter;
        // The only difference between the two versions. The games' count is 10, so it makes none for them.
        row = (g_state.version == kSportsVersion ? 11u : release + 1u) + counter;
    } else {
        return;
    }
    const uint8_t* p = dsp::physical(c, table + row * (kFrame * 2), kFrame * 2);
    for (unsigned k = 0; k < kFrame; ++k) {
        const uint16_t volume = load16(p + 2 * k);
        left[k] = static_cast<int32_t>(scale(left[k], volume));
        right[k] = static_cast<int32_t>(scale(right[k], volume));
    }
}

// Commands 11 and 12: the frame for the audio interface, right before left, and the surround for the next frame.
void output(rt::Cpu* c, uint16_t volume, uint32_t surround, uint32_t stereo, bool four_channels) {
    const int32_t(&mixed)[3][kFrame] = g_buses.mix[kMain];
    // One range, so that the second half's address is checked too.
    uint8_t* p = dsp::physical(c, surround, kFrame * (four_channels ? 8 : 4));
    for (unsigned k = 0; k < kFrame; ++k) store32(p + 4 * k, static_cast<uint32_t>(mixed[kSurround][k]));
    if (four_channels)
        for (unsigned k = 0; k < kFrame; ++k) store32(p + 4 * (kFrame + k), static_cast<uint32_t>(g_buses.mix[kAuxC][kLeft][k]));

    const VolumeRamp ramp = ramp_volume(g_state.master_volume, volume);
    uint8_t* out = dsp::physical(c, stereo, kFrame * 4);
    for (unsigned k = 0; k < kFrame; ++k) {
        store16(out + 4 * k, static_cast<uint16_t>(clamp16(scale(mixed[kRight][k], ramp[k]))));
        store16(out + 4 * k + 2, static_cast<uint16_t>(clamp16(scale(mixed[kLeft][k], ramp[k]))));
    }
    dsp::push_mail(0xDCD10004u, true);  // the console waits here until the CPU has read it
}

// Command 13: the four Wii Remotes' main buses. Their aux buses go nowhere.
void output_remotes(rt::Cpu* c, const std::array<uint32_t, 4>& addresses) {
    for (unsigned remote = 0; remote < 4; ++remote) {
        uint8_t* p = dsp::physical(c, addresses[remote], kRemoteFrame * 2);
        for (unsigned k = 0; k < kRemoteFrame; ++k) store16(p + 2 * k, static_cast<uint16_t>(clamp16(g_buses.remote[remote][0][k])));
    }
}

// --- the command list ---

class List {
public:
    List(rt::Cpu* c, uint32_t address, uint32_t bytes) : cpu_(c), count_(bytes / 2) {
        if (count_ > kMaxListWords) rt::fatal(c, "AX: a command list of %u bytes: more than %u", bytes, kMaxListWords * 2);
        if (!count_) return;
        const uint8_t* p = dsp::physical(c, address, count_ * 2);
        for (unsigned i = 0; i < count_; ++i) words_[i] = load16(p + 2 * i);
    }
    bool more() const { return at_ < count_; }
    unsigned command() { return command_ = words_[at_++]; }
    uint16_t word() {
        if (!more()) rt::fatal(cpu_, "AX: command %u runs past the end of its list of %u words", command_, count_);
        return words_[at_++];
    }
    uint32_t address() {
        const uint32_t high = word();
        return high << 16 | word();
    }
    template <size_t n>
    std::array<uint32_t, n> addresses() {
        std::array<uint32_t, n> all;
        for (uint32_t& a : all) a = address();
        return all;
    }

private:
    rt::Cpu* cpu_;
    unsigned count_, at_ = 0, command_ = 0;
    std::array<uint16_t, kMaxListWords> words_{};
};

void run_list(rt::Cpu* c, uint32_t address, uint32_t bytes) {
    ++dsp::stats().command_lists;
    List list(c, address, bytes);
    while (list.more()) {
        const unsigned command = list.command();
        switch (command) {
            case 0: set_up_buses(c, list.address()); break;
            case 1:
            case 2:
            case 3: add_surround(c, command, list.address()); break;
            case 4: run_voices(c, list.address()); break;
            case 5:
            case 6:
            case 7: {
                const uint16_t volume = list.word();
                const uint32_t to = list.address(), from = list.address();
                send_and_return(c, kAuxA + (command - 5), volume, to, from);
                break;
            }
            case 8:
            case 9: {
                const uint16_t volume = list.word();
                send_and_return_four(c, kAuxA + (command - 8), volume, list.addresses<6>());
                break;
            }
            case 10: {
                const uint16_t threshold = list.word(), release = list.word();
                compress(c, threshold, release, list.address());
                break;
            }
            case 11:
            case 12: {
                const uint16_t volume = list.word();
                const uint32_t surround = list.address(), stereo = list.address();
                output(c, volume, surround, stereo, command == 12);
                break;
            }
            case 13: output_remotes(c, list.addresses<4>()); break;
            case 14: return;
            default: rt::fatal(c, "AX: unknown command %u in the list at %08X", command, address);
        }
    }
    static bool logged = false;
    if (!logged) rt::log("AX: the command list at %08X has no end command", address);
    logged = true;
}

}  // namespace

namespace ax {

bool known(uint32_t crc) { return crc == kSportsVersion || crc == kResortVersion; }

void start(uint32_t crc) {
    if (!known(crc)) rt::fatal(nullptr, "AX: unknown microcode %08X", crc);
    prepare_tables();
    g_state = State{};
    g_state.version = crc;
    g_buses = Buses{};
    dsp::push_mail(0xDCD10000u, true);
}

void mail(rt::Cpu& c, uint32_t mail) {
    switch (g_state.waiting) {
        case Waiting::List:
            // The microcode would go on waiting; a wrong mail here is a fault worth hearing of (our choice).
            if (mail >> 16 != 0xBABEu) rt::fatal(&c, "AX: mail %08X where a command list's length was expected", mail);
            g_state.list_bytes = mail & 0xFFFF;
            g_state.waiting = Waiting::Address;
            return;
        case Waiting::Address:
            g_state.waiting = Waiting::Task;
            run_list(&c, mail & 0x7FFFFFFFu, g_state.list_bytes);
            dsp::push_mail(0xDCD10002u, true);
            return;
        case Waiting::Task:
            // The high word isn't looked at, as on the console.
            g_state.waiting = Waiting::List;
            switch (mail & 0xFFFF) {
                case 0: dsp::push_mail(0xDCD10001u, true); return;  // resume
                case 1: rt::fatal(&c, "AX: mail %08X asks for another microcode: not handled", mail);
                case 2: dsp::reset_to_rom(); return;
                case 3: return;  // continue
                default: rt::fatal(&c, "AX: unknown task mail %08X", mail);
            }
    }
}

}  // namespace ax
}  // namespace punchout
