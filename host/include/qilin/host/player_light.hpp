// The light on a controller that says which player it is (the Xbox ring's or a Switch controller's number, a PlayStation
// one's colour). SDL lights them in the order they were connected, whoever plays with which.
#pragma once

#include <SDL3/SDL_gamepad.h>

namespace qilin::host {

class PlayerLight {
public:
    // `place`: the player's, 0 to 3; below 0, nobody's yet (as the system lit it, until it has been somebody's).
    void show(SDL_Gamepad* pad, int place) {
        if (place == shown_ || (place < 0 && shown_ == kUntouched)) return;
        shown_ = place;
        (void)SDL_SetGamepadPlayerIndex(pad, place < 0 ? -1 : place);
    }

private:
    static constexpr int kUntouched = -2;
    int shown_ = kUntouched;
};

}  // namespace qilin::host
