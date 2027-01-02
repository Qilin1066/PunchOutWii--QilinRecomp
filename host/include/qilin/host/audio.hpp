// Sound out: interleaved 16-bit stereo through an SDL audio stream on the
// default playback device. push() may be called from any thread.
//
// The sound waits in a queue of our own (AudioQueue), which the device's
// thread empties as it plays (SDL asks for what it needs: the stream itself
// holds next to nothing), so what is queued is known exactly, and it stays
// bounded whatever happens on either side:
// - The guest makes sound by the host's clock and the sound card plays it by
//   its own crystal; the two differ by up to a few hundred parts per million,
//   so a plain queue slowly fills (latency creeps up) or drains (gaps).
//   push() keeps it near the target by playing up to 0.5% faster or slower (a
//   pitch change far below hearing), steered by the queue's smoothed length.
// - Whenever one side stops for a moment (the game for a long disc read, the
//   sound device for a dropout under load) the queue is left longer by that
//   much once both run again, and at 0.5% that takes minutes to play off: heard
//   as sound that lags the picture. Past the cap, the oldest sound is dropped
//   down to the target (crossfaded into what plays on): the time is already lost, and the lag isn't kept.
// - A queue that keeps running dry holds a little more for a while (audio_health.hpp).
// - Run dry, it plays nothing until the target's worth has gathered again,
//   one gap rather than many small ones.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <memory>
#include <type_traits>
#include <iterator>
#include <vector>

#include "qilin/host/audio_band_limit.hpp"
#include "qilin/host/playing_device.hpp"
#include "qilin/host/audio_health.hpp"

struct SDL_AudioStream;

namespace qilin::host {

// A sample worked out in floats, to the nearest (halves away from 0). Cut off towards 0 it was up to a
// whole step off, always inwards: a distortion that quiet sound at a low volume is loud enough to
// show. (No library call and no branch, so that a loop of these is done in vectors.)
inline int16_t nearest_sample(float v) {
    v = std::clamp(v, -32768.0f, 32767.0f);
    return static_cast<int16_t>(static_cast<int>(v + (v < 0.0f ? -0.5f : 0.5f)));
}

// The queue's rules, on their own (no device): frames are left/right pairs.
class AudioQueue {
public:
    AudioQueue(size_t target_frames, size_t cap_frames) { set_limits(target_frames, cap_frames); }

    size_t size() const { return queued_; }
    bool playing() const { return playing_; }
    // Returns true if sound was trimmed (the queue was over the new cap).
    bool set_limits(size_t target_frames, size_t cap_frames) {
        target_ = std::max(size_t{1}, target_frames);
        cap_ = std::max(cap_frames, target_);
        if (queued_ <= cap_) return false;
        const size_t dropped = queued_ - retain_frames();
        keep_next(nullptr, 0, dropped);
        advance(dropped);
        blend_head();
        return true;
    }
    // A drop of the oldest sound (over the cap, or a trim to a shorter one) goes from what would have
    // played next into what plays now over `frames` (AudioOut: 5 ms), the two crossfaded at equal
    // power. (It jumped from one place in the music to another, which the 2 ms bridge of the edges
    // only turned from a click into a thump.) 0: no crossfade, the jump is the caller's to bridge.
    // (AV-Flipper's.)
    void set_crossfade(size_t frames) { fade_ = frames; }
    // The last drop was crossfaded (no jump is left in the samples).
    bool crossfaded() const { return crossfaded_; }

    // Add sound. Over the cap, the oldest goes, down to the target.
    size_t push(const int16_t* lr, size_t frames) {
        if (!frames) return 0;
        size_t dropped = 0;
        if (frames > cap_ || queued_ > cap_ - frames) {
            const size_t retain = retain_frames();
            dropped = queued_ + frames - retain;
            keep_next(lr, frames, dropped);
            if (frames >= retain) {
                lr += (frames - retain) * 2;
                frames = retain;
                head_ = queued_ = 0;
            } else {
                advance(dropped);
            }
        }
        const size_t needed = queued_ + frames;
        if (needed > capacity()) {
            std::vector<int16_t> larger(std::min(cap_, std::max(needed, capacity() * 2)) * 2);
            size_t offset = 0;
            segments(queued_, [&](const int16_t* src, size_t n) {
                std::memcpy(larger.data() + offset * 2, src, n * 2 * sizeof(int16_t));
                offset += n;
            });
            data_.swap(larger);
            head_ = 0;
        }
        const size_t tail = wrap(head_ + queued_);
        const size_t first = std::min(frames, capacity() - tail);
        std::memcpy(data_.data() + tail * 2, lr, first * 2 * sizeof(int16_t));
        if (first < frames) std::memcpy(data_.data(), lr + first * 2, (frames - first) * 2 * sizeof(int16_t));
        queued_ = needed;
        if (dropped) blend_head();
        return dropped;
    }

    // Deliver up to two contiguous spans, oldest first. The sink consumes
    // the samples by return, without retaining pointers into the queue.
    template <class Sink>
    size_t drain(size_t frames, bool& ran_dry, Sink&& sink) {
        ran_dry = false;
        if (!frames) return 0;
        last_request_ = frames;
        if (!playing_) {
            // An oversized callback can exceed the queue's capacity after
            // a device change. Start with available audio in that case.
            const size_t minimum = frames <= cap_ ? std::max(target_, frames) : target_;
            if (queued_ < minimum) return 0;
            playing_ = true;
        }
        const size_t count = std::min(frames, queued_);
        segments(count, sink);
        advance(count);
        if (count < frames) playing_ = false, ran_dry = true;
        return count;
    }

    size_t pull(int16_t* out, size_t frames, bool& ran_dry) {
        return drain(frames, ran_dry, [&](const int16_t* src, size_t n) {
            std::memcpy(out, src, n * 2 * sizeof(int16_t));
            out += n * 2;
        });
    }

    void clear() { last_request_ = head_ = queued_ = 0, playing_ = false; }

    // The sound queued, made again at another rate (the game's audio DMA went from 32 to 48 kHz or
    // back): the same time's worth at the same pitch, by a cubic through each four samples (Catmull-
    // Rom). It was dropped, a gap of the whole queue at every change. Playing or not, as it was.
    // (AV-Flipper's.)
    void resample(unsigned from, unsigned to) {
        const size_t n = queued_;
        if (!from || !to || from == to) return;
        last_request_ = static_cast<size_t>(uint64_t(last_request_) * to / from);
        if (!n) return;
        const size_t m = std::max<size_t>(1, static_cast<size_t>((uint64_t(n) * to + from / 2) / from));
        std::vector<int16_t> out(m * 2);
        const auto at = [&](std::ptrdiff_t i, unsigned c) {
            return float(data_[2 * wrap(head_ + size_t(std::clamp<std::ptrdiff_t>(i, 0, std::ptrdiff_t(n) - 1))) + c]);
        };
        const double step = double(from) / double(to);
        for (size_t j = 0; j < m; ++j) {
            const double x = double(j) * step;
            const auto i = static_cast<std::ptrdiff_t>(x);
            const float t = float(x - double(i));
            for (unsigned c = 0; c < 2; ++c) {
                const float p0 = at(i - 1, c), p1 = at(i, c), p2 = at(i + 1, c), p3 = at(i + 2, c);
                const float v = p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
                out[2 * j + c] = static_cast<int16_t>(std::lround(std::clamp(v, -32768.0f, 32767.0f)));
            }
        }
        data_.swap(out);
        head_ = 0, queued_ = m;
    }

private:
    std::vector<int16_t> data_;
    size_t head_ = 0, queued_ = 0;  // in stereo frames
    size_t target_, cap_;
    size_t last_request_ = 0;
    size_t fade_ = 0, fading_ = 0;  // the crossfade's length; frames kept in next_ for the drop under way
    std::vector<int16_t> next_;
    bool crossfaded_ = false;

    // Before a drop of `dropped` frames: the frames that would have played next (the queue's, then
    // the batch `lr` being pushed), as many as the crossfade takes and the sound kept after it has.
    void keep_next(const int16_t* lr, size_t frames, size_t dropped) {
        crossfaded_ = false;
        const size_t available = queued_ + frames;
        fading_ = playing_ ? std::min(fade_, available - std::min(available, dropped)) : 0;  // (not yet playing: no sound to go on from)
        next_.resize(fading_ * 2);
        for (size_t j = 0; j < fading_; ++j) {
            const int16_t* from = j < queued_ ? &data_[2 * wrap(head_ + j)] : &lr[2 * (j - queued_)];
            next_[2 * j] = from[0], next_[2 * j + 1] = from[1];
        }
    }
    // After it: the kept frames' first ones faded in from those, which fade out (cos/sin: equal power,
    // for two pieces of music that don't line up; a linear crossfade dips 3 dB in the middle).
    void blend_head() {
        if (!fading_) return;
        constexpr double quarter_turn = 1.57079632679489661923;
        for (size_t j = 0; j < fading_; ++j) {
            const double t = (double(j) + 0.5) / double(fading_) * quarter_turn;
            const float in = float(std::sin(t)), out = float(std::cos(t));
            for (unsigned c = 0; c < 2; ++c) {
                int16_t& s = data_[2 * wrap(head_ + j) + c];
                s = static_cast<int16_t>(std::lround(std::clamp(float(s) * in + float(next_[2 * j + c]) * out, -32768.0f, 32767.0f)));
            }
        }
        crossfaded_ = true;
        fading_ = 0;
    }

    size_t retain_frames() const {
        // A trim must leave enough to start the most recent callback.
        return last_request_ <= cap_ ? std::max(target_, last_request_) : target_;
    }
    bool playing_ = false;

    size_t capacity() const { return data_.size() / 2; }
    size_t wrap(size_t at) const { return at < capacity() ? at : at - capacity(); }

    void advance(size_t frames) {
        queued_ -= frames;
        head_ = queued_ ? wrap(head_ + frames) : 0;
    }

    template <class Sink>
    void segments(size_t count, Sink&& sink) const {
        if (!count) return;
        const size_t first = std::min(count, capacity() - head_);
        sink(data_.data() + head_ * 2, first);
        if (first < count) sink(data_.data(), count - first);
    }
};

// A gap (the queue ran dry, or starts again) or a trim of the queue is a jump in the samples: a
// click. Just that boundary is bridged over 2 ms; continuous sound passes through bit for bit.
// Silence is input too, so that SDL's resampler moves on
// through a gap instead of keeping old sound until playing resumes. (From Mario Kart: Double
// Dash!! QilinRecomp.)
//
// Where the sound itself is there, its edges are faded rather than bridged: the queue running dry
// in the middle of a callback fades out the last 2 ms it has (it stopped mid-waveform and held its
// last value down to nothing: a tick, at every hitch of the game), and sound starting after silence
// fades in over 2 ms (it started at full level under a falling offset, its first waveform's edge
// intact: a tick on loud music).
class AudioTransitions {
public:
    void set_rate(unsigned rate) {
        ramp_ = std::max(1u, rate / 500);
        remaining_ = rising_ = 0;
        last_[0] = last_[1] = 0;
        sounding_ = false;
    }
    // The rate changed under sound that goes on (its queue made again at the new rate): the ramp's
    // length follows, the place and the last samples stay. (set_rate started again from silence,
    // so every change of rate ramped the sound down to nothing and up again: a 2 ms dip.) A ramp
    // under way keeps how far it has come (its frames left scaled to the new length: kept as they
    // were, the level stepped).
    void retime(unsigned rate) {
        const unsigned ramp = std::max(1u, rate / 500);
        const auto scaled = [&](unsigned left) { return static_cast<unsigned>((uint64_t(left) * ramp + ramp_ / 2) / ramp_); };
        remaining_ = std::min(scaled(remaining_), ramp);
        rising_ = std::min(scaled(rising_), ramp);
        ramp_ = ramp;
    }
    // `data` has room for `frames` stereo pairs, of which the first `valid` hold sound: the rest
    // become silence, the sound before it faded out.
    void process(int16_t* data, size_t valid, size_t frames, bool discontinuity = false) {
        // The sound ends in this callback: its last frames (up to the ramp's length) fade out.
        const size_t tail = valid < frames ? std::min(valid, size_t(ramp_)) : 0, tail_from = valid - tail;
        for (size_t i = 0; i < frames; ++i) {
            const bool sounding = i < valid;
            const int16_t raw[2] = {sounding ? data[2 * i] : int16_t{0}, sounding ? data[2 * i + 1] : int16_t{0}};
            if (sounding && !sounding_) rising_ = ramp_;  // (a start after silence)
            float gain = rising_ ? float(ramp_ - rising_) / float(ramp_) : 1.0f;
            if (i >= tail_from && sounding) gain *= float(valid - i) / float(tail + 1);
            // What is left of a jump (a trim; the end when there was nothing to fade; a start before
            // the last ramp down was over) is bridged from the last sample out.
            if ((i == 0 && discontinuity) || sounding != sounding_) {
                for (unsigned c = 0; c < 2; ++c) offset_[c] = float(last_[c]) - float(raw[c]) * gain;
                remaining_ = ramp_;
            }
            sounding_ = sounding;
            for (unsigned c = 0; c < 2; ++c) {
                const float v = float(raw[c]) * gain + (remaining_ ? offset_[c] * float(remaining_) / float(ramp_) : 0.0f);
                data[2 * i + c] = last_[c] = nearest_sample(v);
            }
            if (remaining_) --remaining_;
            if (rising_) --rising_;
        }
    }

private:
    unsigned ramp_ = 64, remaining_ = 0, rising_ = 0;
    int16_t last_[2] = {};
    float offset_[2] = {};
    bool sounding_ = false;
};

// The volume, and the mute while another window has the focus (settings), on the samples
// themselves, changed over 10 ms: SDL's stream gain jumps at once, and a jump in the middle of a
// waveform clicks as a gap's edge would (AudioTransitions). At full volume the samples pass as
// they are.
class AudioGain {
public:
    void set_rate(unsigned rate) { step_ = 1.0f / float(std::max(1u, rate / 100)); }
    void set(float gain) { target_ = std::clamp(gain, 0.0f, 1.0f); }  // reached over 10 ms
    void jump(float gain) { now_ = target_ = std::clamp(gain, 0.0f, 1.0f); }  // at once: nothing sounding yet
    float now() const { return now_; }
    // `frames` left/right pairs.
    void process(int16_t* data, size_t frames) {
        if (now_ == 1.0f && target_ == 1.0f) return;
        for (size_t i = 0; i < frames; ++i) {
            if (now_ != target_) now_ = now_ < target_ ? std::min(target_, now_ + step_) : std::max(target_, now_ - step_);
            for (unsigned c = 0; c < 2; ++c) data[2 * i + c] = nearest_sample(float(data[2 * i + c]) * now_);
        }
    }
private:
    float now_ = 1.0f, target_ = 1.0f, step_ = 1.0f / 480;
};

// What the player asked of the finished mix (settings): one channel for both ears (a single earbud, hearing on one
// side), the sides' balance, and a night mode that brings loud moments down and quiet ones up. As the game mixed it
// by default: the samples then pass untouched.
struct AudioShape {
    bool mono = false, night = false;
    int balance = 0;  // -100 (left only) to 100 (right only)
    bool operator==(const AudioShape&) const = default;
};

// AudioShape on the samples, a change taken over 10 ms as AudioGain's. Layouts: 1, 2, or 6 (FL FR FC LFE RL RR);
// in others only the first pair has sides.
class AudioShaper {
public:
    void set_rate(unsigned rate) {
        rate_ = std::max(rate, 1000u);
        step_ = 1.0f / float(rate_ / 100);
    }
    void set(const AudioShape& s) {
        const float b = float(std::clamp(s.balance, -100, 100)) / 100.0f;
        want_[kLeft] = std::min(1.0f, 1.0f - b);
        want_[kRight] = std::min(1.0f, 1.0f + b);
        want_[kMono] = s.mono ? 1.0f : 0.0f;
        want_[kNight] = s.night ? 1.0f : 0.0f;
    }
    void jump(const AudioShape& s) {
        set(s);
        std::copy(std::begin(want_), std::end(want_), std::begin(now_));
        level_ = 0;
        night_gain_ = 1;
    }
    bool idle() const {
        return now_[kLeft] == 1 && now_[kRight] == 1 && now_[kMono] == 0 && now_[kNight] == 0 &&
               std::equal(std::begin(want_), std::end(want_), std::begin(now_));
    }
    // T: int16_t, or float in the same units, as AudioGain's.
    template <class T>
    void process(T* data, size_t frames, unsigned channels = 2) {
        if (idle()) return;
        const unsigned ch = std::max(channels, 1u);
        const unsigned pairs = ch < 2 ? 0 : ch == 6 ? 2 : 1;
        for (size_t at = 0; at < frames; at += kBlock) {
            const size_t n = std::min(kBlock, frames - at);
            // The balance and mono move with every sample: block by block they went in steps of a fifteenth, a crackle
            // while the balance was moved.
            float was[kValues], by_sample[kValues];
            for (unsigned k = 0; k < kValues; ++k) {
                was[k] = now_[k];
                const float by = step_ * float(n);
                now_[k] = now_[k] < want_[k] ? std::min(want_[k], now_[k] + by) : std::max(want_[k], now_[k] - by);
                by_sample[k] = (now_[k] - was[k]) / float(n);
            }
            T* const block = data + at * ch;
            float from = night_gain_, to = 1.0f;
            if (now_[kNight] > 0) {
                // The level follows within 5 ms: a loud sound after a quiet moment went through them at twice its
                // height, cut off flat. The gain is down already where the sound (as far as it is known) would pass
                // full scale; only what is raised is held, not what the game made that loud.
                const float peak = peak_of(block, n * ch);
                to = 1.0f + (follow(peak, n) - 1.0f) * now_[kNight];
                const float next = at + n < frames ? peak_of(block + n * ch, std::min(kBlock, frames - at - n) * ch) : 0.0f;
                from = std::min(from, most_gain(peak));
                to = std::min(to, most_gain(std::max(peak, next)));
            }
            night_gain_ = to;
            for (size_t i = 0; i < n; ++i) {
                T* const f = block + i * ch;
                const float gain = from + (to - from) * float(i + 1) / float(n);
                const float done = float(i + 1);
                const float left = was[kLeft] + by_sample[kLeft] * done, right = was[kRight] + by_sample[kRight] * done,
                            mono = was[kMono] + by_sample[kMono] * done;
                float v[2 * 2] = {};  // (GCC 14 can't tell that `pairs` is the same in both loops)
                for (unsigned p = 0; p < pairs; ++p) {
                    const float l = f[p * 4], r = f[p * 4 + 1], middle = (l + r) * 0.5f;
                    v[p * 2] = (l + (middle - l) * mono) * left * gain;
                    v[p * 2 + 1] = (r + (middle - r) * mono) * right * gain;
                }
                if (gain != 1.0f)
                    for (unsigned c = 0; c < ch; ++c) f[c] = sample<T>(float(f[c]) * gain);
                for (unsigned p = 0; p < pairs; ++p) f[p * 4] = sample<T>(v[p * 2]), f[p * 4 + 1] = sample<T>(v[p * 2 + 1]);
            }
        }
    }
private:
    enum { kLeft, kRight, kMono, kNight, kValues };
    static constexpr size_t kBlock = 32;
    // Night mode: a third of the change in level over -20 dB, everything twice as loud. The level rises within 5 ms
    // and falls over half a second, so the gain doesn't pump with every note.
    static constexpr float kKnee = 0.1f, kMakeUp = 2.0f;
    template <class T>
    static T sample(float v) {
        v = std::clamp(v, -32768.0f, 32767.0f);
        if constexpr (std::is_same_v<T, float>) return v;
        else return static_cast<T>(v + (v < 0 ? -0.49f : 0.49f));
    }
    template <class T>
    static float peak_of(const T* data, size_t samples) {
        float peak = 0;
        for (size_t i = 0; i < samples; ++i) peak = std::max(peak, std::fabs(float(data[i])));
        return peak / 32768.0f;
    }
    static float most_gain(float peak) { return peak * kMakeUp > 0.99f ? std::max(0.99f / peak, 1.0f) : kMakeUp; }
    float follow(float now, size_t frames) {
        const float seconds = float(frames) / float(rate_);
        level_ += (now - level_) * std::min(1.0f, seconds / (now > level_ ? 0.005f : 0.5f));
        return level_ <= kKnee ? kMakeUp : kMakeUp * std::pow(level_ / kKnee, -2.0f / 3.0f);
    }
    unsigned rate_ = 48000;
    float step_ = 1.0f / 480, level_ = 0, night_gain_ = 1;
    float now_[kValues] = {1, 1, 0, 0}, want_[kValues] = {1, 1, 0, 0};
};

// The playback speed for a queue of `smoothed_ms` against `target_ms`: up to
// 0.5% faster when over, slower when under; 0.4% per target's worth of error,
// so 40 ms too much drains in about 10 s.
inline double audio_rate_ratio(double smoothed_ms, double target_ms) {
    if (!std::isfinite(smoothed_ms) || !std::isfinite(target_ms) || target_ms <= 0.0) return 1.0;
    const double err = (smoothed_ms - target_ms) / target_ms;
    return 1.0 + std::clamp(0.004 * err, -0.005, 0.005);
}

// That, and the device's own clock, learnt from what the error leaves: a few in ten thousand off on most, a few in a
// thousand on some (a Bluetooth headset, a USB dock). By the error alone such a device held the queue short, or long,
// for good: at 0.3% a 40 ms queue stood at 10, and ran dry at every hitch. Learnt at a quarter of the speed the error
// is taken back at (critically damped), and not while the whole correction is at its limit. (Billy Hatcher's.)
class AudioClock {
public:
    static constexpr double kMost = 0.005, kMostDevice = 0.004;
    // `pushed_ms`: how much sound came since the last call.
    double ratio(double smoothed_ms, double target_ms, double pushed_ms) {
        if (!std::isfinite(smoothed_ms) || !std::isfinite(target_ms) || target_ms <= 0.0) return 1.0;
        const double error = (smoothed_ms - target_ms) / target_ms, by_error = 0.004 * error;
        if (std::fabs(by_error + device_) < kMost)
            device_ = std::clamp(device_ + error * 0.004 / target_ms * pushed_ms / 1000.0, -kMostDevice, kMostDevice);
        return 1.0 + std::clamp(by_error + device_, -kMost, kMost);
    }
    double device() const { return device_; }  // how much faster than the game's it plays (0.001: 0.1%)
    void forget() { device_ = 0; }             // (another device)

private:
    double device_ = 0;
};

class AudioOut {
public:
    // The sound queued ahead of the device, the latency it adds (settings: sound_latency): 40 ms
    // unless asked otherwise, never under what the device can be kept fed with (audio_limits).
    // (Billy Hatcher's [sound] latency.)
    static constexpr unsigned kDefaultLatencyMs = 40, kLeastLatencyMs = 10, kMostLatencyMs = 200;
    // A drop of queued sound (over the cap, or a trim to a shorter one) crossfades this long (AudioQueue).
    static constexpr double kCrossfadeMs = 5.0;

    // Playback outages are reported and retried; the game keeps running. `device`: a playback
    // device by its name (Billy Hatcher's [sound] device); empty, one that isn't connected or
    // one that won't open: the system's default, which SDL follows when the system's changes.
    explicit AudioOut(std::string device = {}, unsigned latency_ms = kDefaultLatencyMs);
    // The playback devices' names, for the settings. Two of one name are listed apart, as "Name"
    // and "Name (2)" in the system's order (Grabbed by the Ghoulies').
    static std::vector<std::string> playback_devices();
    ~AudioOut();
    AudioOut(const AudioOut&) = delete;
    AudioOut& operator=(const AudioOut&) = delete;

    // Queue `frames` left/right pairs at `rate` Hz.
    void push(const int16_t* left_right, size_t frames, unsigned rate);

    void set_volume(unsigned percent, bool muted = false);
    // Mono, balance and night mode (any thread, never waits: the device's thread takes it at its next piece).
    void set_shape(const AudioShape& shape);

    // Another device, or another latency, while it plays (the settings menu): opened by a thread of its own, as one
    // that came back is. Nothing happens when both are as they were. True: it changes.
    bool choose(const std::string& device, unsigned latency_ms);
    unsigned latency_ms() const { return latency_ms_; }  // as last chosen (the thread that chooses)
    const std::string& device() const { return device_; }

    // The device stopped (true) or playing again (iPadOS: an app sent to the
    // background). A device opened again meanwhile stays as asked.
    void set_paused(bool paused);
    // SDL removed device `which` (its event watch, any thread): if the stream plays on it, the next
    // push opens the system's default.
    void device_removed(uint32_t which);
    // Tests: the stream's device, as SDL's removal event names it (0: none).
    uint32_t stream_device_for_test() const { return stream_device_.load(std::memory_order_acquire); }
    // Held ahead over the latency asked for, because the queue kept running dry (AudioCushion).
    int cushion_ms() const { const std::lock_guard lock(device_mutex_); return cushion_ms_; }
    // Tests: the device stops asking for sound, as an unplugged one does (the object isn't told).
    void stop_device_for_test();
    // Tests: playing on the device asked for by name (not the system's default).
    bool on_named_device_for_test() const { const std::lock_guard lock(device_mutex_); return stream_ && using_named_device_; }
    // Tests: the queue's limits set for a device that takes `period_ms` at a time, as after SDL moved
    // the stream to another device (push reads the device's own period again within half a second).
    void set_device_period_for_test(double period_ms);

    double target_ms() const { const std::lock_guard lock(device_mutex_); return target_ms_; }
    // The device's own buffer, played after the queue: a period, the sound it takes at a time (0: not known).
    double device_period_ms() const { const std::lock_guard lock(device_mutex_); return device_period_ms_; }
    // Asked for below what the device can be kept fed with: raised to target_ms() (for the log).
    bool latency_raised() const { const std::lock_guard lock(device_mutex_); return target_ms_ > double(latency_ms_); }

    // Since the last call (any thread): how much was queued on average and at
    // most, the playback speed, how often the queue ran dry, and how often and
    // how much of it was dropped for being over the cap.
    struct Stats {
        double average_ms = 0, max_ms = 0, ratio = 1, dropped_ms = 0;
        uint32_t pushes = 0, empty = 0, dropped = 0, callbacks = 0;
        uint32_t open_failures = 0, recoveries = 0;
        double outage_ms = 0;  // submitted sound discarded while no stream was available
    };
    Stats take_stats();

private:
    void feed(SDL_AudioStream* stream, int bytes);
    // A device being opened (audio.cpp): at the start in place, afterwards on a thread of its own,
    // which can take half a second (a Bluetooth headset waking up).
    struct Opening;
    std::unique_ptr<Opening> opening_;
    void run_opening(Opening& o);
    bool finish_opening(Opening& o);  // its stream taken over, or why there is none said; true: playing
    void open_aside(bool named_only);
    void collect_opening();           // the one under way, if it is done
    void look_for_preferred(uint64_t now);
    SDL_AudioStream* start_shared_stream(uint32_t device, unsigned channels, unsigned rate);
    void fade_out();  // device_mutex_ held: the sound brought to silence before the device stops
    void set_limits_for(double period_ms);
    void adopt_shared_stream(SDL_AudioStream* stream);  // construction or device_mutex_ held; no callback until resume
    void close();     // device_mutex_ held; destroy waits for the callback
    void unavailable(const char* reason, const std::string& detail);
    void mark_failed(const char* reason);
    void set_device_period(double period_ms);
    mutable std::mutex device_mutex_;  // pointer/lifecycle, then SDL stream lock
    std::string device_;                // asked for by name (empty: the default)
    unsigned latency_ms_ = kDefaultLatencyMs;  // asked for (kLeastLatencyMs to kMostLatencyMs)
    bool prefer_default_ = false;  // try the default once after a named device is lost
    bool using_named_device_ = false;
    bool audio_initialized_ = false, warned_ = false, paused_ = false;
    std::chrono::steady_clock::time_point retry_at_{};
    std::chrono::steady_clock::time_point stream_failed_at_{};  // the last stream that failed while playing
    // push's look for a device gone quiet: the callbacks seen, when they last moved, the last push.
    std::atomic<uint64_t> feeds_{0};
    uint64_t feeds_seen_ = 0;
    std::chrono::steady_clock::time_point fed_at_{}, pushed_at_{};
    std::chrono::steady_clock::time_point period_read_at_{};  // push's last look at the device's period
    std::atomic<bool> failed_{false};
    std::atomic<uint32_t> open_failures_{0}, recoveries_{0};
    std::atomic<uint64_t> outage_us_{0};

    SDL_AudioStream* stream_ = nullptr;
    PlayingDevice playing_on_;  // its device's format, as its callbacks last had it (feed)
    std::atomic<SDL_AudioStream*> callback_stream_{nullptr};
    uint64_t preferred_probe_ns_ = 0;
    // Times in a row a listed preferred device failed to open, or opened and then went quiet (push's
    // look): its next look waits 1 s doubled that often (up to 32 s). Cleared only once it has played
    // for kPreferredHealthy, or when it leaves the list, so one that opens but never asks for sound
    // isn't taken back every two seconds.
    unsigned preferred_backoff_ = 0;
    std::chrono::steady_clock::time_point opened_at_{};  // the stream's adoption
    static constexpr std::chrono::seconds kPreferredHealthy{5};
    unsigned rate_ = 0;
    // What the queue holds over the latency asked for while it keeps running dry (push).
    AudioCushion cushion_;
    int cushion_ms_ = 0;
    std::atomic<uint32_t> ran_dry_{0};
    uint32_t ran_dry_seen_ = 0;
    // The device the stream plays on (SDL's id; 0 with none). A device chosen by name and unplugged
    // goes on taking the sound and dropping it (SDL's zombie device), so its callback never stops:
    // SDL says so only by an event (audio.cpp's removal_watch).
    std::atomic<uint32_t> stream_device_{0};
    double target_ms_ = kDefaultLatencyMs, cap_ms_ = 2.0 * kDefaultLatencyMs, device_period_ms_ = 0;
    double smoothed_ms_ = kDefaultLatencyMs, ratio_ = 1.0;  // the pushing thread's own
    // SDL stream lock protects the queue, format and resampler state, including callbacks.
    float gain_ = 1.0f;
    AudioQueue queue_{0, 0};
    AudioTransitions transitions_;  // the gaps' edges ramped (feed)
    AudioClock clock_;              // the pushing thread's own
    // What a low-rate device can't play, taken out last (feed; under the stream's lock), and that device's rate.
    AudioBandLimit band_limit_;
    unsigned device_rate_ = 0;
    AudioGain gain_ramp_;           // gain_ on the samples (feed)
    // The fade at a pause (feed; 0 while paused), and whether feed has brought it to silence
    // (fade_out waits for that, then a period for it to be heard).
    AudioGain pause_ramp_;
    AudioShaper shaper_;                // (feed)
    std::atomic<uint32_t> shape_{100};  // set_shape's: the balance + 100, then a bit for mono and one for night
    uint32_t applied_shape_ = 100;      // as shaper_ has it (feed)
    std::atomic<bool> pause_faded_{false};
    bool discontinuity_ = false;    // the queue was trimmed: the next feed bridges it
    std::vector<int16_t> feeding_;  // the device thread's own
    std::atomic<uint64_t> sum_us_{0}, dropped_us_{0};
    std::atomic<uint32_t> max_us_{0}, pushes_{0}, empty_{0}, dropped_{0}, ratio_ppm_{1000000}, callbacks_{0};
};

// The queue's target and cap for the latency asked for and the device's period
// (0: not known). The device takes a period at a time, and the game's sound
// comes 5 ms at a time with the game thread's jitter on top, so the target is
// at least twice a period and 10 ms: less, and the queue runs dry before each
// read. The cap leaves room for a burst: twice the target, at least 20 ms over.
// (Billy Hatcher's.)
struct AudioLimits {
    double target_ms, cap_ms;
};
inline AudioLimits audio_limits(double latency_ms, double period_ms) {
    const double target = std::max(latency_ms, 2.0 * period_ms + 10.0);
    return {target, std::max(2.0 * target, target + 20.0)};
}

}  // namespace qilin::host
