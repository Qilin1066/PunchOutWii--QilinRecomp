// What is said on screen about the controllers in play: which player one is as it joins, and one whose battery
// is nearly empty. Without SDL, for the tests.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>

namespace punchout {

// A controller that was playing gone, and back: the settings menu opens over the game meanwhile, and closes by itself
// once it is there again, if nothing was done in the menu.
class LostPads {
public:
    enum class Act { none, open, close };
    // Once a pass: how many controllers play, whether the player wants the pause (pause_on_disconnect), and the menu:
    // open or opening, open, and not touched since it opened.
    Act step(int playing, bool wanted, bool active, bool open, bool untouched) {
        const int before = std::exchange(before_, playing);
        if (playing < before && wanted && !active) {
            missed_ = before;
            return Act::open;
        }
        if (!active || (open && !untouched)) missed_ = 0;
        if (!missed_ || !open || playing < missed_) return Act::none;
        missed_ = 0;
        return Act::close;
    }

private:
    int before_ = 0, missed_ = 0;
};

// Whether the player has done anything in the menu since it opened. A controller plays from its first press on, so
// that one press is the sign that it is back, not a use of the menu: counted as one, the game never went on by itself.
class MenuUse {
public:
    void opened() { touched_ = false, pad_presses_ = 0; }
    void pressed(bool pad) { pad ? void(++pad_presses_) : void(touched_ = true); }
    bool untouched() const { return !touched_ && pad_presses_ <= 1; }

private:
    bool touched_ = false;
    int pad_presses_ = 0;
};

class PadNews {
public:
    // The controller at `place` (0 to 3) now: its connection (0: none), name, charge in percent (-1: not known) and
    // whether it is on a charger or cable. `player`: whom it plays for, 1 or 2, or 0 with one player alone.
    // What to say ("": nothing).
    std::string look(unsigned place, uint32_t instance, const std::string& name, int charge, bool charging, int player) {
        Place& p = places_[place & 3];
        if (p.instance != instance) p = {instance, 0, false};
        if (!instance) return {};
        const std::string called = name.empty() ? "?" : name;
        if (p.player != player) {  // (joined, or the Second player setting changed)
            p.player = player;
            if (player) return "Player " + std::to_string(player) + " plays with " + called + ".";
        }
        if (charging || charge > kAgain) p.low = false;
        else if (charge >= 0 && charge <= kLow && !p.low) {
            p.low = true;
            return "The battery of " + called + " is low: " + std::to_string(charge) + "%.";
        }
        return {};
    }

    // Two controllers in use and one player (`alone`: the Second player setting is off): both play the first Wii Remote,
    // and nothing said so. Once a run; how many have had a button pressed.
    const char* another(int joined, bool alone) {
        if (!alone || joined < 2 || told_) return nullptr;
        told_ = true;
        return "Both controllers play for player one. For player two: settings menu, Controls, Second player.";
    }

private:
    bool told_ = false;
    static constexpr int kLow = 15, kAgain = 25;  // (said once, and again only after it has been charged)
    struct Place {
        uint32_t instance = 0;
        int player = 0;
        bool low = false;
    };
    std::array<Place, 4> places_{};
};

}  // namespace punchout
