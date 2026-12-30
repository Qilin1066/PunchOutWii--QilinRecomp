// What an app sent to the background does with its game (background.hpp), against a made-up game that
// saves, parks and stops; and that the frames held meanwhile keep the vertices they name (kept_geometry.hpp).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "background.hpp"
#include "restart_wait.hpp"
#include "input.hpp"
#include "kept_geometry.hpp"

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}

// Looked at every 10 ms, as the main loop does. The game parks 20 ms after it is asked, and its save goes
// on only while it runs.
struct World {
    punchout::Background background;
    uint64_t ms = 5000;
    int64_t save_left = 0;  // ms of the game's time
    bool away = false, menu = false, asked = false, parks = true;
    uint64_t asked_at = 0;
    std::string did;  // each act as it came

    bool parked() const { return menu || (asked && parks && ms - asked_at >= 20); }
    void pass() {
        const bool running = !parked();
        const punchout::Background::Act a = background.look({away, save_left > 0, !running, ms});
        const auto say = [&](bool on, const char* what) {
            if (on) did += (did.empty() ? "" : " ") + std::string(what);
        };
        say(a.enter, "enter"), say(a.go_on, "go-on"), say(a.park, "park"), say(a.finish, "finish"), say(a.over, "over"), say(a.back, "back"),
            say(a.dropped, "dropped");
        if (a.park) asked = true, asked_at = ms;
        if (a.finish) save_left = 0;  // (what is under way made whole)
        if (a.back) asked = false;
        if (running && !asked && save_left > 0) save_left -= 10;
        ms += 10;
    }
    void run(uint64_t n) {
        for (const uint64_t end = ms + n; ms < end;) pass();
    }
    std::string take() { return std::exchange(did, {}); }
};
}  // namespace

int main() {
    {
        punchout::LetGo l;
        check(!l.look(true, 5), "nothing to let go: the game has all");
        l.ask();
        const bool held = l.look(true, 100) && l.look(true, 900), last = l.look(false, 950);
        check(held && last && !l.look(true, 960), "the press that closed the menu isn't the game's");
        l.ask();
        check(l.look(true, 1000) && l.look(true, 2400) && l.look(true, 2500) && !l.look(true, 2510), "a button that never rests is played with after a moment");
        l.ask(), (void)l.look(true, 3000), l.ask();
        check(l.look(true, 9000) && l.waiting(), "the moment begins when the menu has closed");
        punchout::Press key;
        const bool first = key.look(true), held_on = key.look(true) || key.look(false);
        check(first && !held_on && key.look(true) && !key.look(true), "a key counts once a press, and again at the next one");
        punchout::Motor m;
        check(!m.take(), "a motor at rest");
        m.store(true), m.store(false);
        const bool felt = m.take();
        check(felt && !m.take(), "a knock between two looks is given on, once");
        m.store(true);
        const bool on = m.take() && m.take() && m.load();
        m.store(false);
        check(on && !m.take(), "a long rumble lasts as long as the game's");
    }
    {
        World w;
        w.run(100);
        check(w.take().empty() && !w.background.going_on(), "in front: nothing to do");
        w.away = true, w.pass();
        check(w.take() == "enter park" && !w.background.going_on(), "no save under way: the game is asked to park at once");
        w.run(5000);
        check(w.take() == "finish over", "and once it has, its files are written, once");
        w.away = false, w.run(100);
        check(w.take() == "back", "in front again it goes on, with every picture it had");
    }
    {
        World w;
        w.save_left = 800;
        w.away = true, w.pass();
        check(w.take() == "enter go-on" && w.background.going_on(), "a save under way: the game goes on");
        w.run(700);
        check(w.take().empty() && w.background.going_on(), "until the save's end");
        w.run(200);
        check(w.take() == "park finish over" && w.save_left <= 0 && !w.background.going_on(), "and then parks");
        w.away = false, w.pass();
        check(w.take() == "back dropped", "in front again, the frames dropped are told of");
        w.away = true, w.pass(), w.away = false, w.pass();
        check(w.take() == "enter park back", "and not a second time");
    }
    {
        World w;
        w.save_left = 60'000;
        const uint64_t from = w.ms;
        w.away = true;
        while (w.background.going_on() || w.ms == from) w.pass();
        check(w.ms - from >= punchout::Background::kMostMs && w.ms - from <= punchout::Background::kMostMs + 20 && w.take() == "enter go-on park",
              "a save longer than the limit: parked at the limit");
        w.run(100);
        check(w.take() == "finish over" && w.save_left == 0, "and what is under way is made whole there");
    }
    {
        World w;
        w.save_left = 2000;
        w.away = true, w.run(500), w.away = false, w.run(100);
        check(w.take() == "enter go-on back dropped" && !w.asked && w.save_left > 0, "back in the middle of the save: it was never parked and goes on");
        w.away = true, w.run(1000);
        check(w.take() == "enter go-on" && w.background.going_on(), "left once more: the whole time again");
    }
    {
        World w;
        w.menu = true, w.save_left = 500;
        w.away = true, w.pass();
        check(w.take() == "enter park finish over" && w.save_left == 0, "the menu open, the game parked in mid-save: the change under way is made at once");
        w.away = false, w.pass();
        check(w.take() == "back", "and nothing was dropped");
    }
    {
        World w;
        w.save_left = 500;
        w.away = true, w.run(100), w.menu = true, w.run(50);
        check(w.take() == "enter go-on park finish over", "the menu's own pause comes while the save goes on: no wait for a game that stands still");
    }
    {
        World w;
        w.parks = false;
        w.away = true, w.run(punchout::Background::kParkMs + 100);
        check(w.take() == "enter park over", "a game that doesn't park isn't waited for");
        w.parks = true, w.run(100);
        check(w.take() == "finish", "though its files are written if it does later");
    }
    {
        World w;
        w.save_left = 60'000;
        w.away = true, w.run(100), w.ms += 3'600'000, w.pass();
        check(w.take() == "enter go-on park", "stopped by the system for an hour meanwhile: the time is up");
    }
    {
        // Frames go on being recorded, and none is drawn: a place freed in the first of them isn't another's yet.
        using Kept = punchout::gx::KeptGeometry;
        auto kept = std::make_unique<Kept>();
        Kept::Held held;
        std::vector<uint8_t> gpu[Kept::kRows];
        uint64_t number = 1;
        const auto begin = [&] {
            punchout::gx::Frame f;
            kept->begin_frame(f, ++number);
            return f;
        };
        const auto draw = [&](const punchout::gx::Frame& f) {
            uint8_t* to[Kept::kRows];
            for (unsigned r = 0; r < Kept::kRows; ++r) gpu[r].resize(kept->room_bytes()), to[r] = gpu[r].data();
            kept->copy(f, held, to, [](unsigned, size_t, size_t) {});
        };
        draw(begin());
        check(kept->place(Kept::kIndices, 3) == Kept::kNone, "the kept geometry has no room before the first frame that asks");
        draw(begin());
        const uint32_t at = kept->place(Kept::kIndices, 3);
        const uint32_t was[3] = {7, 8, 9}, other[3] = {1, 2, 3};
        kept->write(Kept::kIndices, at, was, 3);
        const punchout::gx::Frame names = begin();  // (it draws what lies there)
        kept->release(Kept::kIndices, at, 3, number);
        bool given = false;
        const auto look = [&] {
            const uint32_t now = kept->place(Kept::kIndices, 3);
            given |= now == at;
            if (now != Kept::kNone) kept->write(Kept::kIndices, now, other, 3), kept->release(Kept::kIndices, now, 3, number);
        };
        punchout::gx::Frame last;
        for (int i = 0; i < 180; ++i) last = begin(), look();
        draw(names);
        check(at != Kept::kNone && !given && std::memcmp(gpu[Kept::kIndices].data() + size_t{at} * 4, was, sizeof was) == 0,
              "three seconds of frames wait to be drawn: the first still finds its indices");
        draw(last);
        for (int i = 0; i < 20; ++i) last = begin(), draw(last), look();
        check(given, "and once they are drawn, the place is used again");
        for (int i = 0; i < 20; ++i) draw(begin());  // (every place freed so far is back)
        const uint32_t room = kept->place(Kept::kIndices, 3);
        kept->release(Kept::kIndices, room, 3, number);
        for (int i = 0; i < 20; ++i) kept->done(begin().kept_number);
        check(room != Kept::kNone && kept->place(Kept::kIndices, 3) == room, "and so it is where the frames are dropped, none drawn");
    }
    {   // A restart asked for in the middle of a save.
        using Wait = punchout::RestartWait;
        using Act = Wait::Act;
        Wait w;
        check(!w.on() && w.step(false, true, 0) == Act::none, "no restart was asked for: none comes");
        w.begin(1000);
        check(w.on() && w.step(true, true, 1000) == Act::none && w.step(true, false, 3000) == Act::none, "the game saves: the restart waits");
        check(w.step(false, false, 3001) == Act::park && w.step(false, false, 3002) == Act::none, "the save done: the game is to stand still");
        check(w.step(true, true, 3020) == Act::restart && !w.on() && w.step(false, true, 3021) == Act::none, "it does: the restart, once");
        w.begin(10'000);
        check(w.step(true, false, 14'999) == Act::none && w.step(true, false, 15'000) == Act::park, "a save without an end is waited for five seconds");
        check(w.step(true, false, 16'999) == Act::none && w.step(true, false, 17'000) == Act::restart, "a game that doesn't stop, two more");
        w.begin(20'000);
        w.cancel();
        check(!w.on() && w.step(false, true, 20'001) == Act::none, "the program ending meanwhile takes the restart back");
    }
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
