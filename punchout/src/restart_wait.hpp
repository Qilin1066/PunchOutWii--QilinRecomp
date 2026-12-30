// A restart the player asked for in the settings menu ("Restore and restart") with the game in the middle of a save.
// A save is several calls, and the menu can park the game between two of them: started again there, the save was left
// half made. So the menu closes and the game runs on until its save is done, five seconds at the most; then it is
// parked once more (two seconds at the most), and the program starts again.
#pragma once

#include <cstdint>

namespace punchout {

class RestartWait {
public:
    enum class Act { none, park, restart };
    static constexpr uint64_t kSaveMs = 5000, kParkMs = 2000;
    void begin(uint64_t now) { until_ = now + kSaveMs, on_ = true, parking_ = false; }
    void cancel() { on_ = parking_ = false; }
    bool on() const { return on_; }
    // Once a pass with the menu closed: whether the game is in the middle of a save, whether it stands still, the time in ms.
    Act step(bool saving, bool parked, uint64_t now) {
        if (!on_) return Act::none;
        if (!parking_) {
            if (saving && now < until_) return Act::none;
            until_ = now + kParkMs, parking_ = true;
            return Act::park;
        }
        if (!parked && now < until_) return Act::none;
        cancel();
        return Act::restart;
    }

private:
    uint64_t until_ = 0;
    bool on_ = false, parking_ = false;
};

}  // namespace punchout
