// From the button to the picture sooner (vi.cpp): without the clock or the game, for the tests.
//
// The game's loop draws a picture, reads the remote, works out the next step, hands the picture over, and then sleeps
// out the rest of a sixtieth by its own clock. So a button read waits through that sleep and is on the screen a whole
// frame later; and as the sleep is a little longer than the display's frame (16.8 ms to 16.7), the loop drifts against
// the retraces and a picture falls out every two seconds. Two things, neither of which the game sees:
//   ShowAtOnce  the picture is shown as the game hands it over, or as soon as it is drawn, not at the retrace after
//   FramePace   the rest of the frame is waited out before the reading instead of after the work, and to the retrace
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace punchout {

class ShowAtOnce {
public:
    // VIFlush with a frame buffer (0: a black screen): whether it is to be shown now. `ahead`: pictures are shown as they
    // are drawn; once they aren't any more, what the game hands over counts again at once.
    bool flushed(uint32_t fb, bool ahead = false) {
        ahead_ &= ahead;
        if (!fb || ahead_ || fb == shown_) return false;  // (black, and what is there already, at the retrace as ever)
        shown_ = fb, still_ = 0;
        return true;
    }
    // A picture drawn and not handed over yet (FramePace): whether it is to be shown now. Until none comes for a few
    // retraces, what the VI has is older.
    bool drawn(uint32_t fb) {
        if (!fb || fb == shown_) return false;
        shown_ = fb, still_ = 0, ahead_ = true;
        return true;
    }
    // A retrace, with what the VI shows from it on: whether that is to be handed on. Not the picture shown already,
    // but now and then (what lies over it is drawn with it).
    bool retrace(uint32_t fb) {
        if (fb && (ahead_ || fb == shown_) && ++still_ <= kStill) return false;
        shown_ = fb, still_ = 0, ahead_ = false;
        return true;
    }

private:
    static constexpr unsigned kStill = 3;
    uint32_t shown_ = 0;
    unsigned still_ = 0;
    bool ahead_ = false;
};

// Never faster than the display: every step of the game (from one look at its clock after the sleep, the "mark", to the
// next) takes a retrace of its own, later than the step before. One that reads the remote waits for it there, one that
// doesn't at its end. And the first one begins with a wait: without it every scene change would make a step too many.
class FramePace {
public:
    // The game's thread is about to read the first remote, `retrace` retraces so far: whether it is to wait for the
    // next retrace first. Only once a step.
    bool read(const void* thread, uint32_t retrace) {
        if (thread != thread_) forget(), thread_ = thread;
        if (std::exchange(read_, true)) return false;
        return take(retrace);
    }
    // (After a wait asked for.)
    void waited(uint32_t retrace) { slot_ = retrace; }
    // A thread is about to sleep for `us`, at `now` (microseconds of the game's clock): whether the sleep is left out,
    // the frame's rest being waited out at a reading. Only the sleep that fills a step up to a sixtieth.
    bool sleep(const void* thread, uint64_t us, uint64_t now) {
        if (thread != thread_) return false;
        slept_ = true;
        const uint64_t step = now - mark_ + us;
        const bool sixty = key_ && step > 16'400 && step < 17'300;
        if (!sixty) return let_go(), false;
        if (on()) return left_out_ = true;
        seen_ = read_ ? seen_ + 1 : 0, begins_ = on();
        return false;
    }
    // A thread looks at its clock, in the function `key` (the return address). The loop does so right after its sleep, and
    // there too when its work left nothing to sleep: a step ends. Whether the next retrace is to be waited for first.
    bool mark(const void* thread, uint32_t key, uint32_t retrace, uint64_t now) {
        if (thread != thread_) return false;
        if (std::exchange(slept_, false) && key != key_) key_ = key, seen_ = 0;
        if (key != key_) return false;
        const bool read = std::exchange(read_, false), left_out = std::exchange(left_out_, false);
        mark_ = now;
        return !read && (left_out || on()) && take(retrace, left_out);
    }
    void marked(uint32_t retrace, uint64_t now) { slot_ = retrace, mark_ = now; }
    bool on() const { return seen_ >= kSure; }
    // The thread that hands the pictures over waits for a retrace after each. With the loop paced, one there too would
    // hold the loop between its reading and the next picture.
    bool paces_other(const void* thread) const { return on() && thread_ && thread != thread_; }
    // The player's setting off, or the menu open: the loop as it is, from the next step on.
    void let_go() { seen_ = 0, begins_ = false; }
    bool idle() const { return !seen_ && !left_out_; }

private:
    void forget() { let_go(), key_ = 0, read_ = slept_ = left_out_ = false, thread_ = nullptr; }
    bool take(uint32_t retrace, bool owed = false) {
        if ((on() || owed) && (std::exchange(begins_, false) || retrace == slot_)) return true;
        slot_ = retrace;  // (the work took longer than a frame: on at once)
        return false;
    }
    static constexpr unsigned kSure = 30;
    const void* thread_ = nullptr;
    uint32_t key_ = 0, slot_ = 0;
    uint64_t mark_ = 0;
    unsigned seen_ = 0;
    bool read_ = false, slept_ = false, left_out_ = false, begins_ = false;
};

// Pictures shown as soon as they are ready come as unevenly as the work before them varies. One that is ready a little
// early waits for the moment nearly all of the last second's were ready by; never more than a few milliseconds past
// the usual one, so a punch is seen as soon as before, but for that.
class EvenShow {
public:
    static constexpr int64_t kMost = 2'500'000, kHold = 4'000'000, kLast = 13'000'000;  // ns: the most past the median; held at most; the latest in a frame
    // A picture is ready at `now`, in the frame that began at `retrace` (ns, one clock): when to show it. Not after
    // now: at once.
    int64_t at(int64_t retrace, int64_t now) {
        const int64_t into = now - retrace;
        if (into < 0 || into > 16'000'000) return now;
        const int64_t until = until_;
        into_[count_++ % into_.size()] = into;
        if (count_ >= into_.size() && count_ % 8 == 0) {
            std::array<int64_t, 64> s = into_;
            std::sort(s.begin(), s.end());
            until_ = std::min({s[60], s[32] + kMost, kLast});
        }
        return into < until && until - into <= kHold ? retrace + until : now;
    }
    void forget() { count_ = 0, until_ = 0; }
    int64_t until() const { return until_; }

private:
    std::array<int64_t, 64> into_{};
    size_t count_ = 0;
    int64_t until_ = 0;
};

// PUNCHOUT_PROMPT=<sum>: 1 pictures shown as the game hands them over, 2 the frame's rest waited out before the remote is read, 4 the window's input looked
// at every millisecond, 8 pictures a little early held for the usual moment; all of them without it, 0 none (to measure what each saves).
unsigned prompt_ways();

}  // namespace punchout
