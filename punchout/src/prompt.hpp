// From the button to the picture sooner (vi.cpp): without the clock or the game, for the tests.
//
// The game reads the remote, works and draws within a few milliseconds of one retrace, waits for the next, hands the
// picture to the VI there, and the VI shows it at the one after: two retraces from the button's reading to the
// screen, the work being a fifth of one. Two things shorten that and change nothing the game sees:
//   ShowAtOnce  the picture is shown as the game hands it over, not at the retrace after
//   LateRead    the game's reading of the remote waits within the frame, so the picture is done just before it is shown
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace punchout {

class ShowAtOnce {
public:
    // VIFlush with a frame buffer (0: a black screen): whether it is to be shown now.
    bool flushed(uint32_t fb) {
        if (!fb || fb == shown_) return false;  // (black, and what is there already, at the retrace as ever)
        shown_ = fb, still_ = 0;
        return true;
    }
    // A retrace, with what the VI shows from it on: whether that is to be handed on. Not the picture shown already,
    // but now and then (what lies over it is drawn with it).
    bool retrace(uint32_t fb) {
        if (fb && fb == shown_ && ++still_ <= kStill) return false;
        shown_ = fb, still_ = 0;
        return true;
    }

private:
    static constexpr unsigned kStill = 3;
    uint32_t shown_ = 0;
    unsigned still_ = 0;
};

class LateRead {
public:
    // How far into the frame the reading may wait, in ns. 0 until a second of frames is known.
    uint64_t wait() const { return wait_; }
    // At a retrace after a frame: from the reading to its picture drawn, in ns, and the retraces' distance;
    // `in_time` false: it wasn't done yet.
    void frame(bool in_time, uint64_t work_ns, uint64_t period_ns) {
        if (!in_time || work_ns >= period_ns) {
            // A picture too late for its retrace. The waiting's fault or not, none for a while, longer each time it
            // comes back soon.
            if (wait_) hold_ = std::min(hold_ * 2, kLongest), good_ = 0;
            wait_ = 0, count_ = 0, held_ = hold_;
            return;
        }
        if (held_) {
            --held_;
            return;
        }
        if (++good_ >= 3600) hold_ = kShortest, good_ = 0;  // (a minute without one)
        work_[count_++ % work_.size()] = work_ns;
        if (count_ < work_.size()) return;
        const uint64_t most = *std::max_element(work_.begin(), work_.end());
        const uint64_t room = period_ns > most + kMargin ? std::min(period_ns - most - kMargin, period_ns * 7 / 10) : 0;
        // Less at once; more bit by bit, so the game's steps stay even.
        wait_ = room < wait_ ? room : std::min(room, wait_ + kStep);
    }
    // The menu, a load, another rate of pictures: from the start again.
    void forget() { wait_ = 0, count_ = 0; }

private:
    static constexpr uint64_t kMargin = 4'000'000, kStep = 50'000;
    static constexpr unsigned kShortest = 300, kLongest = 7200;
    std::array<uint64_t, 60> work_{};
    size_t count_ = 0;
    uint64_t wait_ = 0;
    unsigned held_ = 0, hold_ = kShortest, good_ = 0;
};

// PUNCHOUT_PROMPT=<sum>: 1 pictures shown as the game hands them over, 2 the remote read late, 4 the window's input looked
// at every millisecond; all of them without it, 0 none (to measure what each saves).
unsigned prompt_ways();

}  // namespace punchout
