// Which of the game's own pictures are left out, so that the game keeps its speed: a graphics card that can't draw all
// sixty a second held the whole game back, the sound with it.
//
// The game may then run a few frames ahead of the renderer (kFramesAhead), and a frame with a newer one waiting behind
// it isn't drawn (Renderer::leave_out). No more than kMostInRow one after the other: a card slower than that slows the
// game again rather than showing a slide show.
#pragma once

namespace punchout {

class PictureSkip {
public:
    static constexpr unsigned kMostInRow = 3;    // (fifteen pictures a second at the least)
    static constexpr unsigned kFramesAhead = 4;  // (kept_geometry.hpp keeps a place for eight)
    bool leave_out(bool allowed, unsigned waiting) const { return allowed && waiting > 0 && row_ < kMostInRow; }
    void left_out() { ++row_; }
    void drawn() { row_ = 0; }

private:
    unsigned row_ = 0;
};

// Whether the graphics card can't keep up, once a second: the game's frames in it, and the card's time for one. Five
// seconds late and busy nearly all the while, a good one taking two off: a scene that loads is not late by being busy.
// Once so it stays so: no picture is left out while the card keeps up.
class SlowCard {
public:
    bool second(unsigned frames, unsigned left_out, double gpu_ms, double game_hz) {
        const unsigned drawn = frames - (left_out < frames ? left_out : frames);
        const bool late = frames > 0 && double(frames) < 0.95 * game_hz && gpu_ms * drawn > 850.0;
        seconds_ = late ? seconds_ + 1 : seconds_ > 2 ? seconds_ - 2 : 0;
        return slow_ |= seconds_ >= 5;
    }
    bool slow() const { return slow_; }

private:
    unsigned seconds_ = 0;
    bool slow_ = false;
};

}  // namespace punchout
