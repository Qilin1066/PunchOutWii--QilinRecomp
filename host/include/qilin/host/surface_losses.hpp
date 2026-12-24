// How long a window's Vulkan surface that is lost again and again (the screen switched off, a remote
// session, the display driver starting again) is made again before the game gives up: by time, not by
// a count, which five losses within a second used up. (Simpsons Road Rage's rule.)
#pragma once

#include <chrono>

namespace qilin::host {

class SurfaceLosses {
public:
    using Time = std::chrono::steady_clock::time_point;
    enum class Next { again, wait, give_up };  // made again at once; after a short pause; the end
    // A loss, at `now`. More than 5 s since the last one mean the window was minimised or the PC slept
    // in between: that time isn't of trying again.
    Next lost(Time now) {
        if (now - last_ > std::chrono::seconds(5)) count_ = 0;
        last_ = now;
        if (!count_++) since_ = now;
        if (count_ <= 5) return Next::again;
        return now - since_ > std::chrono::seconds(30) ? Next::give_up : Next::wait;
    }
    void shown() { count_ = 0; }  // a picture reached the window
    unsigned in_a_row() const { return count_; }

private:
    unsigned count_ = 0;
    Time last_{}, since_{};
};

}  // namespace qilin::host
