// What the player presses on its way to the game (input.hpp, host_keys.hpp, pad_news.hpp, settings.hpp's number pad),
// without a window, a controller or game data.
#include <cstdio>
#include <string>
#include <vector>

#include "host_keys.hpp"
#include "input.hpp"
#include "pad_news.hpp"
#include "picture_skip.hpp"
#include "prompt.hpp"
#include "settings.hpp"
#include "watch.hpp"

using namespace punchout;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}
constexpr uint32_t kPunch = 1u << kCtlOne, kDuck = 1u << kCtlDown;

// The remote looked at 200 times a second, the game taking the newest look once a picture: how many presses of `bit` it
// counts, and how many of its pictures show it held. `player` moves the buttons, in microseconds.
struct Game {
    Held held;
    uint32_t newest = 0, before = 0;
    unsigned presses = 0, pictures = 0;
    void run(uint64_t from, uint64_t to, uint64_t picture_at, uint32_t bit, const std::vector<std::pair<uint64_t, std::pair<uint32_t, uint32_t>>>& player) {
        size_t next = 0;
        for (uint64_t t = from; t < to; t += 100) {
            for (; next < player.size() && player[next].first <= t; ++next) held.store(player[next].second.first, std::memory_order_relaxed, player[next].second.second);
            if (t % 5000 == 0) newest = held.sample(t);
            if (t >= picture_at && (t - picture_at) % 16700 < 100) {
                presses += (newest & bit) && !(before & bit);
                pictures += (newest & bit) != 0;
                before = newest;
            }
        }
    }
};
}  // namespace

static void watches() {
    {  // One long frame, and what it was.
        using H = punchout::Hitches;
        constexpr uint64_t kMs = 1'000'000;
        H watch;
        H::Work work{};
        uint64_t now = 1000 * kMs;
        const auto picture = [&](uint64_t after_ms, uint64_t wait, uint64_t render, uint64_t decode, uint64_t record, bool running = true) {
            if (running)
                for (uint64_t k = 4; k < after_ms; k += 4) watch.pass(now + k * kMs);
            now += after_ms * kMs;
            work.gpu_wait += wait * kMs, work.render += render * kMs, work.decode += decode * kMs, work.record += record * kMs;
            watch.pass(now);
            return watch.picture(now, work);
        };
        (void)picture(16, 1, 3, 0, 2);
        check(picture(17, 1, 3, 0, 2).cause == H::none && picture(50, 30, 33, 0, 2).cause == H::none, "a picture a little late isn't a hitch");
        H::Hitch h = picture(90, 70, 75, 0, 2);
        check(h.cause == H::card && h.ms == 90 && h.its_ms == 70, "90 ms, 70 of them waiting for the graphics card");
        check(picture(90, 1, 70, 0, 2).cause == H::none, "the next within two seconds isn't said");
        for (int k = 0; k < 130; ++k) (void)picture(16, 1, 3, 0, 2);
        h = picture(100, 1, 4, 65, 70);
        check(h.cause == H::textures && h.its_ms == 65 && h.unsaid == 1, "but counted with the one after; new textures");
        for (int k = 0; k < 130; ++k) (void)picture(16, 1, 3, 0, 2);
        check(picture(200, 1, 3, 0, 2).cause == H::none, "the game itself drew none (it loads): not ours");
        h = picture(200, 1, 3, 0, 2, false);
        check(h.cause == H::computer && h.its_ms == 197, "the program stood still");
        for (int k = 0; k < 130; ++k) (void)picture(16, 1, 3, 0, 2);
        check(picture(5000, 1, 3, 0, 2, false).cause == H::none, "a pause is none");
    }
    punchout::GapWatch gaps;
    check(!gaps.look(2, 0) && !gaps.look(6, 1000) && gaps.look(7, 2000) && !gaps.look(20, 3000), "five gaps in the sound within a minute are said, once");
    punchout::GapWatch few;
    bool said = false;
    for (uint64_t i = 0; i < 60; ++i) said = said || few.look(i / 2, i * 20'000);
    check(!said, "one every forty seconds isn't");
}

int main() {
    watches();
    {
        Settings s;
        s.late_read = false;
        least_delay(s);
        check(!s.vsync && s.late_read && s.sound_latency_ms == 20, "the least delay, to the picture and to the sound");
        s.sound_latency_ms = 10, least_delay(s);
        check(s.sound_latency_ms == 10, "a shorter one stays");
    }
    {  // A high punch with one button, and no input taken from a player who had given it to something else.
        constexpr uint32_t up = 1u << kCtlUp, one = 1u << kCtlOne, two = 1u << kCtlTwo;
        check(moves_of(1u << kCtlHighLeft) == (up | one) && moves_of(1u << kCtlHighRight | 1u << kCtlMute) == (up | two) && moves_of(one) == one, "one button is up and a punch");
        Settings s;
        std::string why;
        check(parse_settings("[controls]\none = pad:LB\n", s, why), "a file from before the high punches");
        check(s.controls[kCtlOne].size() == 1 && s.controls[kCtlHighLeft] == std::vector<Binding>{{Binding::kKey, 0, "A"}} &&
                  s.controls[kCtlHighRight] == default_settings().controls[kCtlHighRight], "keeps LB for what it gave it to");
        check(parse_settings("[controls]\nhigh_one =\n", s, why) && s.controls[kCtlHighLeft].empty(), "and one that leaves it unused is heard");
    }
    // A tap shorter than one look of the remote, whenever it comes within the game's picture.
    {
        unsigned seen = 0, tries = 0;
        for (uint64_t at = 100'000; at < 117'000; at += 700, ++tries) {
            Game g;
            g.run(5000, 200'000, 20'000, kPunch, {{at, {kPunch, 0}}, {at + 1000, {0, 0}}});
            seen += g.presses == 1;
        }
        check(seen == tries, "a tap of a thousandth of a second is one punch, whenever it comes");
    }
    // Let go and pressed again between two looks of the window's thread; and two taps 4 ms apart.
    {
        Game g;
        g.run(5000, 400'000, 20'000, kPunch, {{100'000, {kPunch, 0}}, {150'000, {kPunch, kPunch}}, {200'000, {0, 0}}});
        check(g.presses == 2, "let go and pressed again within one look: two punches");
        Game twice;
        twice.run(5000, 400'000, 20'000, kPunch, {{100'000, {kPunch, 0}}, {101'000, {0, 0}}, {105'000, {kPunch, 0}}, {106'000, {0, 0}}});
        check(twice.presses == 2, "two taps within a picture: two punches");
    }
    // A press that lasts is not held back or drawn out.
    {
        Held h;
        (void)h.sample(5000);
        h.store(kDuck);
        check(h.sample(10'000) == kDuck, "a press is there at the next look");
        check(h.sample(95'000) == kDuck, "and stays");
        h.store(0);
        check(h.sample(100'000) == 0, "let go, it is gone at the next look");
        h.store(kPunch);
        check(h.sample(105'000) == kPunch, "another button at once");
        h.store(0), h.drop();
        check(h.sample(110'000) == 0, "the menu opening drops what waits");
        h.store(kPunch), h.store(0), h.drop(), h.store(kDuck);
        check(h.sample(150'000) == kDuck && h.sample(155'000) == kDuck, "and nothing from before it comes after");
        h.store(0);
        (void)h.sample(200'000);
        check(h.sample(250'000) == 0, "nothing stays pressed");
    }
    // The player's own keys.
    {
        struct Menu {
            std::string did;
            void toggle_mute() { did += "mute "; }
            void step_volume(int by) { did += by > 0 ? "louder " : "quieter "; }
            void screenshot() { did += "picture "; }
            void toggle_frame_times() { did += "times "; }
            void toggle_rest() { did += "rest "; }
            void request_toggle() { did += "menu "; }
            void toggle_practice() { did += "practice "; }
        } menu;
        Settings s = default_settings();
        const char* const keys[] = {"M", "F7", "F6", "F12", "T", "P", "O", "L"};
        for (unsigned c = kControlCount; c < kCtlHighLeft; ++c) s.controls[c] = {{Binding::kKey, 0, keys[c - kControlCount]}};
        s.controls[kCtlPicture].push_back({Binding::kMouse, qilin::host::kPadMouseBack, {}});
        HostKeys host;
        std::string down;
        uint32_t buttons = 0;
        bool play = true;
        const auto look = [&] { do_host_keys([&](Control c) { return host.pressed(s, c, buttons, [&](const std::string& k) { return k == down; }, play); }, menu); };
        for (const char* k : keys) down = k, look(), look(), down.clear(), look();
        check(menu.did == "mute louder quieter picture times rest menu practice ", "each of the player's own keys does its thing, once a press");
        menu.did.clear(), buttons = qilin::host::kPadMouseBack, look(), look();
        check(menu.did == "picture ", "a mouse's side button too");
        buttons = 0, look(), menu.did.clear(), play = false, down = "M", look(), play = true, look();
        check(menu.did.empty(), "a key held since the menu was open does nothing");
    }
    // A controller gone and back.
    {
        using Act = LostPads::Act;
        LostPads pads;
        MenuUse use;
        (void)pads.step(1, true, false, false, true);
        check(pads.step(0, true, false, false, true) == Act::open, "the menu opens as the controller goes");
        use.opened();
        check(pads.step(0, true, true, true, use.untouched()) == Act::none, "and waits");
        use.pressed(true);
        check(pads.step(1, true, true, true, use.untouched()) == Act::close, "back with its first press, the game goes on");
        (void)pads.step(0, true, false, false, true);
        use.opened(), use.pressed(false);
        (void)pads.step(0, true, true, true, use.untouched());
        check(pads.step(1, true, true, true, use.untouched()) == Act::none, "not once the menu was used");
        PadNews news;
        check(news.look(1, 7, "Some Pad", -1, false, 2) == "Player 2 plays with Some Pad." && news.look(1, 7, "Some Pad", -1, false, 2).empty(),
              "who a joining controller plays for, once");
        check(news.another(2, true) && !news.another(2, true), "two controllers with one player: once");
    }
    // Pictures shown as the game hands them over: each once, in order, none left out.
    {
        constexpr uint32_t kA = 0x80001000, kB = 0x80100000;
        ShowAtOnce v;
        unsigned at_once = 0, at_retrace = 0;
        for (int i = 0; i < 60; ++i) at_retrace += v.retrace(i ? (i % 2 ? kB : kA) : 0), at_once += v.flushed(i % 2 ? kA : kB);
        check(at_once == 60 && at_retrace == 1, "sixty pictures a second: each shown once, as it is handed over");
        ShowAtOnce still;
        (void)still.flushed(kA);
        unsigned again = 0;
        for (int i = 0; i < 40; ++i) again += still.retrace(kA);
        check(again == 10, "a still picture is shown again now and then");
        check(!still.flushed(0) && still.retrace(0) && still.flushed(kA), "a black screen at the retrace, and the picture after it at once");
    }
    // The game's loop: a picture, a reading, a little work, and the rest of a sixtieth slept, a little too long.
    {
        constexpr uint64_t kFrame = 16'683;
        struct Loop {
            FramePace pace;
            uint64_t now = 1000, mark = 1000, pictures = 0, worst = 0;  // microseconds
            uint64_t aim = 16'667;
            bool paced = true, counted = true;
            uint32_t retrace() const { return uint32_t(now / kFrame); }
            void frame(uint64_t work) {
                now += work, pictures += counted;
                if (paced && pace.read(&pace, retrace(), pictures, now)) now = (now / kFrame + 1) * kFrame + 20, pace.waited(retrace(), now);
                if (paced && pace.read(&pace, retrace(), pictures, now + 50)) now += kFrame;  // (a second reading of one picture: no wait)
                const uint64_t read = now;
                now += 200;
                if (now - mark < aim) {
                    const uint64_t rest = aim - (now - mark) + 150;
                    if (!paced || !pace.sleep(&pace, rest, now)) now += rest;
                }
                mark = now, worst = std::max(worst, now - read);
            }
            unsigned frames(unsigned retraces, uint64_t work) {
                const uint32_t to = retrace() + retraces;
                unsigned n = 0;
                worst = 0;
                while (retrace() < to) frame(work), ++n;
                return n;
            }
        };
        Loop old, l;
        old.paced = false;
        check(old.frames(6000, 2000) < 5955 && old.worst > 14'000, "the game's own loop: fewer pictures than retraces, and a reading waits out the sleep");
        (void)l.frames(60, 2000);
        check(l.pace.on(), "the loop is known within a second");
        const unsigned n = l.frames(6000, 2000);
        check(n >= 5999 && n <= 6001 && l.worst <= 400, "paced: a picture every retrace, and nothing between a reading and its picture's work");
        l.counted = false;
        const unsigned busy = l.frames(6000, 2000);
        check(busy >= 5999 && busy <= 6001 && l.worst <= 400, "so too with the picture still on its way at the reading");
        const unsigned slow = l.frames(6000, 20'000);
        check(slow > 4900 && slow < 5000, "a loop slower than the display is never made to wait");
        (void)l.frames(300, 2000);
        l.aim = 33'333;
        (void)l.frames(20, 2000);
        const unsigned half = l.frames(6000, 2000);
        check(half > 2950 && half < 3001 && !l.pace.on(), "a loop at half the rate by its own wish stays one");
        ShowAtOnce v;
        check(v.drawn(0x80001000) && !v.flushed(0x80100000, true) && !v.retrace(0x80100000) && v.drawn(0x80100000) && !v.retrace(0x80001000) && !v.drawn(0x80100000),
              "a picture shown as soon as it is drawn: none older after it");
        ShowAtOnce over;
        check(over.drawn(0x80001000) && over.flushed(0x80100000), "the loop no longer paced: the next picture handed over is shown, not held for four retraces");
        check(!v.retrace(0x80001000) && !v.retrace(0x80001000) && v.retrace(0x80001000) && v.flushed(0x80100000), "no more of them for three retraces: what the game hands over again");
    }
    // A graphics card too slow for every picture.
    {
        SlowCard card;
        for (int i = 0; i < 60; ++i) (void)card.second(60, 0, 15.0, 60);
        for (int i = 0; i < 60; ++i) (void)card.second(30, 0, 4.0, 60);
        check(!card.slow(), "a card that keeps up, and a scene the game itself draws at half its rate, are not slow");
        int seconds = 0;
        while (!card.second(45, 0, 22.0, 60) && seconds < 100) ++seconds;
        check(seconds == 4 && card.second(60, 20, 22.0, 60), "one that draws 45 of 60 is, after five seconds, and stays so");
        PictureSkip skip;
        unsigned drawn = 0;
        for (int i = 0; i < 40; ++i) skip.leave_out(true, 1) ? skip.left_out() : (skip.drawn(), void(++drawn));
        check(drawn == 10 && !skip.leave_out(true, 0) && !skip.leave_out(false, 2), "one picture of four at the least, and every one with none waiting");
    }
    // The second player at the number pad has every button a fight needs.
    {
        uint32_t has = 0;
        bool twice = false;
        std::vector<std::string> names;
        Control c{};
        for (unsigned n = 0; const char* key = number_pad_key(n, c); ++n) {
            for (const std::string& other : names) twice |= other == key;
            names.push_back(key), has |= 1u << c;
        }
        const uint32_t needed = 1u << kCtlUp | 1u << kCtlDown | 1u << kCtlLeft | 1u << kCtlRight | 1u << kCtlOne | 1u << kCtlTwo | 1u << kCtlA | 1u << kCtlPlus;
        check((has & needed) == needed && !twice, "the number pad has every button of a fight");
        Settings s = default_settings(), back;
        s.second_player = 3, s.count_down = 3, s.controls[kCtlTwo].push_back({Binding::kMouse, qilin::host::kPadMouseRight, {}});
        std::string error;
        check(parse_settings(settings_text(s), back, error) && back.second_player == 3 && back.count_down == 3 && back.controls[kCtlTwo] == s.controls[kCtlTwo],
              "the number pad, the count and the mouse's right button are kept");
        check(parse_settings("[display]\naspect = 64:27\n", back, error) && back.aspect_w == 21 && back.aspect_h == 9, "an older file's 21:9 is 21:9");
        s.controls[kCtlOne].clear(), s.controls[kCtlTwo].push_back({Binding::kPad, qilin::host::kPadB, {}});
        default_control(s, kCtlOne);
        check(s.controls[kCtlOne] == default_settings().controls[kCtlOne] && s.controls[kCtlTwo].size() == 3, "one control back to its default, its inputs taken from the others");
    }
    std::puts(failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
