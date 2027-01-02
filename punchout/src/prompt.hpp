// From the button to the picture sooner (vi.cpp): without the clock or the game, for the tests.
//
// The game's loop draws a picture, reads the remote, works out the next step, hands the picture over, and then sleeps
// out the rest of a sixtieth by its own clock. So a button read waits through that sleep and is on the screen a whole
// frame later; and as the sleep is a little longer than the display's frame (16.8 ms to 16.7), the loop drifts against
// the retraces and a picture falls out every two seconds. Two things, neither of which the game sees:
//   ShowAtOnce  the picture is shown as the game hands it over, or as soon as it is drawn, not at the retrace after
//   FramePace   the rest of the frame is waited out before the reading instead of after the work, and to the retrace
#pragma once

#include <cstdint>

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

class FramePace {
public:
    // The game's thread is about to read the first remote, `retrace` retraces and `pictures` drawn so far, at `now`
    // (microseconds): whether it is to wait for the next retrace first. Only in the loop known by its sleep: a picture, a
    // reading, the rest of a sixtieth slept.
    bool read(const void* thread, uint32_t retrace, uint64_t pictures, uint64_t now) {
        if (thread != thread_) forget(), thread_ = thread;
        // The loop's first reading, not another after it. (A picture of a full scene may still be on its way through the
        // GPU's stream and not counted yet: the drawing's own time tells it then.)
        const bool first = pictures != pictures_ || now - read_at_ > 1'500;
        pictures_ = pictures, read_at_ = now, read_ = true;
        if (!on() || !first) return false;
        paced_ = true;
        if (retrace == retrace_) return true;
        retrace_ = retrace;  // (the work took longer than a frame: on at once)
        return false;
    }
    void waited(uint32_t retrace, uint64_t now) { retrace_ = retrace, read_at_ = now; }
    // A thread is about to sleep for `us`, at `now` (both microseconds): whether the sleep is left out, the frame's rest
    // having been waited out before the reading.
    bool sleep(const void* thread, uint64_t us, uint64_t now) {
        if (thread != thread_) return false;
        const bool read = read_, paced = paced_;
        read_ = paced_ = false;
        if (on()) {
            // (Most of a frame to sleep again and again: a loop slower than sixty by its own wish.)
            long_ = us > 12'000 ? long_ + 1 : 0;
            if (paced && us < 20'000 && long_ < 4) return true;
            forget_loop();
        }
        const uint64_t frame = now - woke_ + us;
        seen_ = read && frame > 16'400 && frame < 17'100 ? seen_ + 1 : 0;
        woke_ = now + us;
        return false;
    }
    bool on() const { return seen_ >= kSure; }
    // The thread that hands the pictures over waits for a retrace after each. With the loop paced, one there too would
    // hold the loop between its reading and the next picture.
    bool paces_other(const void* thread) const { return on() && thread_ && thread != thread_; }
    void forget() { forget_loop(), read_ = paced_ = false, thread_ = nullptr; }

private:
    void forget_loop() { seen_ = 0, long_ = 0; }
    static constexpr unsigned kSure = 30;
    const void* thread_ = nullptr;
    uint32_t retrace_ = 0;
    uint64_t pictures_ = 0, woke_ = 0, read_at_ = 0;
    unsigned seen_ = 0, long_ = 0;
    bool read_ = false, paced_ = false;
};

// PUNCHOUT_PROMPT=<sum>: 1 pictures shown as the game hands them over, 2 the frame's rest waited out before the remote is read, 4 the window's input looked
// at every millisecond; all of them without it, 0 none (to measure what each saves).
unsigned prompt_ways();

}  // namespace punchout
