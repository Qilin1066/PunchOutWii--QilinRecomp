// Pictures between frames and the wider picture together, without a window,
// GPU or game data: Mario Kart's mkdd_interp_test, on Punch-Out's frames (its
// states kept whole; a frame is widened only where it holds a scene, hud.cpp).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <utility>
#include <vector>

#include "between_clock.hpp"
#include "between_load.hpp"
#include "hud.hpp"
#include "interp.hpp"

// Only the Blender is exercised: no matrix-loader replacement is installed.
namespace punchout::mtxtag {
bool installed() { return false; }
}  // namespace punchout::mtxtag

namespace {
namespace gx = punchout::gx;
namespace hud = punchout::hud;
namespace interp = punchout::interp;
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
// A minute on a display at `hz` with vsync: the loop comes round after each vblank, takes a frame finished by
// then, and its picture is seen at the next. The game finishes its frames up to `jitter_ms` early or late.
struct Watched {
    double worst = 0;       // the largest difference between a step of the game's time and the display's own, in ticks
    double off = 0;         // the steps' usual difference (root mean square)
    unsigned repeated = 0;  // pictures at the same moment as the one before
    unsigned own = 0;       // pictures that are a frame itself (nothing drawn)
    unsigned pictures = 0;
};
Watched watch(double hz, double jitter_ms, unsigned steps) {
    constexpr double tick = 1001.0 / 60000.0 * 1e9;
    const double refresh = steps ? tick / steps : 1e9 / hz;
    interp::BetweenClock clock;
    interp::SeenAt seen_at;
    Watched w;
    uint32_t random = 1;
    const auto finished = [&](int64_t n) {
        random = random * 1664525u + 1013904223u;
        return 1e9 + double(n) * tick + (double(random >> 16) / 65535.0 * 2 - 1) * jitter_ms * 1e6;
    };
    int64_t newest = -1;
    double next = finished(0), before = 0;
    for (unsigned k = 0; k < unsigned(60 * hz); ++k) {
        const double vblank = 1e9 + double(k) * refresh + 0.3e6;
        while (next <= vblank) clock.frame(uint64_t(next), tick), next = finished(++newest + 1);
        if (newest < 0) continue;
        const uint64_t seen = seen_at(uint64_t(vblank + refresh), uint64_t(refresh));
        const double phase = clock.phase(uint64_t(vblank), seen, tick, steps), shown = double(newest) + phase;
        if (k > unsigned(hz)) {  // (settled within a second)
            const double off = std::fabs(shown - before - refresh / tick);
            w.worst = std::max(w.worst, off), w.off += off * off, ++w.pictures;
            w.repeated += shown - before < 1e-6, w.own += phase == 1.0;
        }
        before = shown;
    }
    w.off = std::sqrt(w.off / w.pictures);
    return w;
}
void even_pictures() {
    char text[160];
    const auto say = [&](double hz, const Watched& w) {
        std::snprintf(text, sizeof text, "%.0f Hz: steps off by %.3f of a tick usually, %.3f at worst; %u of %u repeated", hz, w.off, w.worst, w.repeated, w.pictures);
        return text;
    };
    for (const double hz : {90.0, 100.0, 144.0, 165.0}) {
        const Watched still = watch(hz, 0, 0), lively = watch(hz, 1.5, 0);
        check(still.worst < 0.02 && still.repeated == 0, say(hz, still));
        check(lively.off < 0.05 && lively.repeated < lively.pictures / 200, say(hz, lively));
    }
    for (const unsigned n : {2u, 3u, 4u}) {
        const Watched w = watch(59.94 * n, 0.2, n), lively = watch(59.94 * n, 1.5, n);
        check(w.worst < 1e-6 && w.repeated == 0 && w.own >= w.pictures / n - 1, say(59.94 * n, w));
        check(lively.repeated < lively.pictures / 200, say(59.94 * n, lively));  // (found one look late in some ticks)
    }
    // The loop twice round between two vblanks, then not at all: each picture still has a refresh of its own.
    interp::SeenAt seen;
    const uint64_t p = 7'000'000;
    check(seen(100 * p, p) == 100 * p && seen(100 * p, p) == 101 * p && seen(102 * p, p) == 102 * p && seen(102 * p + 9, p) == 103 * p && seen(120 * p, p) == 120 * p,
          "pictures queued for the display are seen one a vblank");
    // A machine that manages every second frame: the pictures move evenly over both ticks.
    for (const unsigned n : {0u, 2u}) {
        interp::BetweenClock half;
        const double tick = 1e9 / 60, refresh = n ? tick / 2 : 1e9 / 144;
        double next = 1e9, before = 0, worst = 0;
        int newest = -1;
        for (int i = 0; i < 1000; ++i) {
            const double look = 1e9 + i * refresh + 3e5;
            while (next <= look) half.frame(uint64_t(next), tick), next += 2 * tick, ++newest;
            const double shown = newest + half.phase(uint64_t(look), uint64_t(look + refresh), tick, n);
            if (i > 300) worst = std::max(worst, std::fabs(shown - before - refresh / (2 * tick)));
            before = shown;
        }
        check(worst < 0.02, "a machine that manages every second frame moves evenly");
    }
    // A game slower than its rate, and a stop: the newest frame's tick never lies long before it.
    interp::BetweenClock slow;
    const double tick = 1e9 / 60;
    uint64_t at = 1'000'000'000;
    for (int i = 0; i < 100; ++i) slow.frame(at += 21'000'000, tick);
    check(slow.phase(at, at, tick, 0) < 0.35, "a game at 48 frames a second: a new frame starts near the one before it");
    slow.frame(at += 900'000'000, tick);
    check(slow.phase(at, at, tick, 0) < 0.02, "after a stop the beat starts afresh");
    check(interp::whole_refreshes(240, 120) == 2 && interp::whole_refreshes(144, 100) == 0 && interp::whole_refreshes(143.98, 72) == 2 && interp::whole_refreshes(0, 60) == 0,
          "which rates are every few refreshes");
    uint64_t present = 50 * p + 6'900'000;  // on a vblank, nearly
    for (int i = 0; i < 200; ++i) present = interp::off_the_vblank(present + 2 * p + 1'000, 0, p);
    const uint64_t in = present % p;
    check(in > p / 8 && in < p * 3 / 8, "presents every second refresh settle well inside one");
}
// The pictures between a small GPU can't draw: only as many given up as don't fit, and back with room.
void giving_up() {
    interp::BetweenLoad l;
    interp::BetweenLoad::Second s;
    s.between = true, s.frames = 60, s.tick_hz = 60, s.picture_hz = 240, s.pictures = 240, s.picture_ms = 3, s.gpu_ms = 5 + 3 * 3;
    for (int i = 0; i < 100; ++i) (void)l.second(s);
    check(l.share() == 1 && !l.off(), "a GPU that keeps up keeps all its pictures");
    s.picture_ms = 6, s.pictures = 150, s.gpu_ms = 6 + 1.5 * 6;
    unsigned changes = 0;
    for (int i = 0; i < 4; ++i) changes += l.second(s);
    check(changes == 1 && l.share() == 2 && !l.off(), "one that misses pictures shows every second, evenly");
    s.pictures = 120, s.gpu_ms = 12;
    for (int i = 0; i < 100; ++i) changes += l.second(s);
    check(changes == 1 && l.share() == 2, "and stays there while there is no room for more");
    s.gpu_ms = 4, s.picture_ms = 1;
    for (int i = 0; i < 30; ++i) changes += l.second(s);
    check(changes == 2 && l.share() == 1, "with room they all come back");
    l.reset();
    s.frames = 40, s.pictures = 60, s.picture_ms = 12, s.gpu_ms = 24;
    for (int i = 0; i < 10; ++i) (void)l.second(s);
    check(l.off(), "a GPU that can't do the game's own frames draws none between");
    s.frames = 30, s.pictures = 0, s.gpu_ms = 8, l.reset();
    for (int i = 0; i < 100; ++i) (void)l.second(s);
    check(!l.off() && l.share() == 1, "a scene at half the rate with the GPU at rest isn't its fault");
}
void identity(float* m) {
    std::fill(m, m + 12, 0.0f);
    m[0] = m[5] = m[10] = 1.0f;
}
gx::StateInfo info(uint16_t view, uint32_t load = gx::kNoLoad) {
    gx::StateInfo i{};
    std::fill(std::begin(i.load), std::end(i.load), gx::kNoLoad);
    i.view = view;
    i.load[0] = load;
    return i;
}
void add_view(gx::Frame& f) {
    gx::View v{};
    identity(v.m);
    v.has_projection = true;
    v.projection[0] = v.projection[2] = 2.0f;
    v.projection[4] = -1.0f / 399.0f;
    v.projection[5] = -400.0f / 399.0f;
    f.views.push_back(v);
}
// A model under view `view`, moved `x` across, and its draw: a camera's view across the frame.
void add_model(gx::Frame& f, uint16_t view, float x) {
    gx::Load l{};
    l.tag = 0x80001000u;
    l.view = view;
    identity(l.mv);
    l.mv[3] = x;
    gx::State s{};
    std::memcpy(s.posmtx, l.mv, sizeof l.mv);
    s.nrmmtx[0][0] = s.nrmmtx[1][1] = s.nrmmtx[2][2] = 1.0f;
    const auto& p = f.views[view].projection;
    s.projection[0][0] = p[0], s.projection[1][1] = p[2];
    s.projection[2][2] = p[4], s.projection[2][3] = p[5];
    s.projection[3][2] = -1.0f;
    gx::Draw d{};
    d.state = uint32_t(f.states.size());
    d.direct = 1;
    d.index_count = 3;
    d.first_index = uint32_t(f.vertices.size());
    d.viewport[2] = 640, d.viewport[3] = 480;
    d.scissor[2] = 640, d.scissor[3] = 480;
    f.vertices.resize(f.vertices.size() + 3);
    for (unsigned i = 0; i < 3; ++i) f.vertices[d.first_index + i] = {};
    f.state_info.push_back(info(view, uint32_t(f.loads.size())));
    f.loads.push_back(l);
    f.states.push_back(s);
    f.packets.push_back({gx::Packet::kDraw, uint32_t(f.draws.size())});
    f.draws.push_back(d);
}
void add_hud(gx::Frame& f, float x0 = 20, float y0 = 20, float x1 = 100, float y1 = 60) {
    gx::State s{};
    s.posmtx[0][0] = s.posmtx[1][1] = s.posmtx[2][2] = 1;
    s.projection[0][0] = 2.0f / 640;
    s.projection[0][3] = -1;
    s.projection[1][1] = 2.0f / 480;
    s.projection[1][3] = -1;
    s.projection[3][3] = 1;
    s.pixel_center[0] = s.pixel_center[1] = 1;
    gx::Draw d{};
    d.state = uint32_t(f.states.size());
    d.direct = 1;
    d.index_count = 3;
    d.first_index = uint32_t(f.vertices.size());
    d.viewport[2] = 640, d.viewport[3] = 480;
    d.scissor[2] = 640, d.scissor[3] = 480;
    f.states.push_back(s);
    f.state_info.push_back(info(gx::kNoView));
    f.vertices.resize(f.vertices.size() + 3);
    const float xy[3][2] = {{x0, y0}, {x1, y0}, {x0, y1}};
    for (unsigned i = 0; i < 3; ++i) {
        auto& v = f.vertices[d.first_index + i];
        v = {};
        v.pos[0] = xy[i][0], v.pos[1] = xy[i][1];
    }
    f.packets.push_back({gx::Packet::kDraw, uint32_t(f.draws.size())});
    f.draws.push_back(d);
}
// A camera's step is weighed against its step in the pair just before only: after frames that
// weren't paired, a step that would be a cut with none known before is one, whatever an older
// pair's step was (a camera stepping 1 a tick, then 5 four frames on: 5 is beyond the 1.56 of
// the far distance, and under six times the old step).
void skipped_frames() {
    gx::Frame f[4];
    const float eye[4] = {0.0f, 1.0f, 10.0f, 15.0f};
    for (unsigned i = 0; i < 4; ++i) {
        add_view(f[i]);
        f[i].views[0].m[3] = -eye[i];
        add_model(f[i], 0, 0);
        f[i].serial = i + 1;
    }
    interp::Blender b;
    const bool first = b.pair(f[0], f[1]);
    const uint32_t first_cuts = b.counts().cuts;
    b.pair(f[2], f[3]);
    check(first && first_cuts == 0 && b.counts().cuts == 1, "a camera's step after frames not paired is weighed as the first one");
}
float widening = 1;
void widened_interpolation() {
    hud::set_widening_source([] { return widening; });
    for (float w : {4.0f / 3, 16.0f / 9, 8.0f / 3})
        for (auto place : {hud::Place::edges, hud::Place::middle}) {
            widening = w;
            hud::set_place(place);
            gx::Frame prev, cur;
            add_view(prev), add_view(cur);
            add_model(prev, 0, 0), add_model(cur, 0, 0.5f);
            add_hud(prev), add_hud(cur);
            hud::place(prev), hud::place(cur);
            check(cur.widening == w && prev.widening == w, "a frame with a scene is widened");
            check(cur.draws[0].state >= 2 && cur.draws[1].state >= 2, "widening made separate scene and HUD states");
            check(cur.state_info.size() == cur.states.size(), "the placed states keep their interpolation metadata");
            interp::Blender b;
            const bool paired = b.pair(prev, cur);
            check(paired && b.counts().paired == 1, "widescreen and interpolation work together");
            if (!paired) continue;
            std::vector<gx::State> out(cur.states.size());
            b.states(cur, 0.5f, out.data());
            check(std::fabs(out[cur.draws[0].state].posmtx[0][3] - 0.25f) < 1e-5f, "the widened camera's model moves halfway");
            check(std::fabs(out[cur.draws[0].state].projection[0][0] - 2.0f / w) < 1e-6f, "and keeps its widened projection");
            const auto& hud_state = cur.states[cur.draws[1].state];
            check(std::memcmp(&hud_state, &out[cur.draws[1].state], sizeof hud_state) == 0, "interpolation leaves the placed HUD unchanged");
        }
    widening = 1;
    hud::set_widening_source(nullptr);
}
void independent_views() {
    // One of view 0's two identically tagged objects disappears. View 1's object must still
    // pair, whatever the other view's visibility.
    for (uint16_t views : {uint16_t(2), uint16_t(4)}) {
        gx::Frame prev, cur;
        for (uint16_t v = 0; v < views; ++v) add_view(prev), add_view(cur);
        for (uint16_t v = 0; v < views; ++v) {
            add_model(prev, v, float(v));
            if (v == 0) add_model(prev, v, 0.8f);
            add_model(cur, v, float(v) + 0.2f);
        }
        interp::Blender b;
        check(b.pair(prev, cur), "frames with several views can blend");
        check(b.counts().paired == views - 1u && b.counts().alone == 1, "a change of what is seen affects only its own view");
        std::vector<gx::State> out(cur.states.size());
        b.states(cur, 0.5f, out.data());
        for (uint16_t v = 1; v < views; ++v)
            check(std::fabs(out[v].posmtx[0][3] - (float(v) + 0.1f)) < 1e-5f, "the other views' objects keep moving smoothly");
        b.states(cur, 1.0f, out.data());
        const auto& own = cur.states[1];
        check(std::memcmp(&own, &out[1], sizeof own) == 0, "phase one remains the exact real frame");
    }
}

// Views drawn for textures come before the screen's, and not as many in every frame (Head-to-Head's crowd): the screen's
// cameras still pair, from the last. A camera that cuts with the count is a change of scene.
void views_come_and_go() {
    for (const unsigned more : {3u, 1u}) {
        gx::Frame f[3];
        const unsigned crowd[3] = {more, 4 - more, 0};
        for (unsigned i = 0; i < 3; ++i) {
            for (unsigned v = 0; v < crowd[i]; ++v) {
                add_view(f[i]);
                f[i].views.back().m[3] = 100.0f * float(v + 1) * float(i + 1);
                add_model(f[i], uint16_t(v), 50.0f * float(i));
            }
            for (unsigned v = 0; v < 2; ++v) {
                add_view(f[i]);
                f[i].views.back().m[3] = -0.1f * float(i);
                add_model(f[i], uint16_t(crowd[i] + v), float(v) + 0.2f * float(i));
            }
            f[i].serial = i + 1;
        }
        interp::Blender b;
        for (unsigned i = 1; i < 3; ++i) {
            check(b.pair(f[i - 1], f[i]) && b.counts().paired == 2, "the screen's cameras pair though there are more or fewer views before them");
            std::vector<gx::State> out(f[i].states.size());
            b.states(f[i], 0.0f, out.data());
            for (unsigned v = 0; v < 2; ++v) {
                const float was = f[i - 1].loads[crowd[i - 1] + v].mv[3];
                check(std::fabs(out[crowd[i] + v].posmtx[0][3] - was) < 1e-5f, "and each one's own model starts from where it was");
            }
        }
        for (gx::View& v : f[2].views) v.m[3] = 200.0f;  // elsewhere
        check(!b.pair(f[1], f[2]), "another number of views, and all of them elsewhere: a change of scene");
    }
}

void materials(gx::Frame& f, float a, float b) {
    auto s = f.states[0];
    f.states.clear();
    s.posmtx[30][0] = s.posmtx[31][1] = s.posmtx[32][2] = 1.0f;
    s.posmtx[30][3] = a;
    s.bp[0x94 / 4][0x94 % 4] = 0x100;
    f.states.push_back(s);
    s.posmtx[30][3] = b;
    s.bp[0x94 / 4][0x94 % 4] = 0x200;
    f.states.push_back(s);
    f.state_info.push_back(f.state_info[0]);
}

void texture_materials() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    materials(prev, 0.1f, 0.2f);
    materials(cur, 0.12f, 0.22f);
    interp::Blender b;
    check(b.pair(prev, cur), "multi-material frames pair");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[30][3] - 0.11f) < 1e-5f, "first material scrolls from its own previous state");
    check(std::fabs(out[1].posmtx[30][3] - 0.21f) < 1e-5f, "second material never scrolls from the first material");
    const auto first = cur.states[0];
    // A changed material count cannot be matched by ordinal.
    const auto only = cur.states[1];
    cur.states.clear();
    cur.states.push_back(only);
    cur.state_info.resize(1);
    b.pair(prev, cur);
    b.states(cur, 0.5f, out.data());
    check(out[0].posmtx[30][3] == 0.22f, "ambiguous material counts keep the new texture transform");
    cur.states.push_back(first);
    cur.state_info.push_back(cur.state_info[0]);
    b.pair(prev, cur);
    b.states(cur, 0.5f, out.data());
    check(out[0].posmtx[30][3] == 0.22f && out[1].posmtx[30][3] == 0.12f, "reordered image bindings never blend different materials");
}

void recorded_shape() {
    hud::set_widening_source([] { return widening; });
    hud::set_place(hud::Place::stretched);
    gx::Frame wide, menu;
    add_view(wide), add_view(menu);
    add_model(wide, 0, 0), add_model(menu, 0, 0.2f);
    widening = 2;
    hud::place(wide);  // stretched still needs the shape
    widening = 1;
    hud::place(menu);
    check(wide.widening == 2 && menu.widening == 1, "queued frames keep their own shapes");
    interp::Blender b;
    check(!b.pair(wide, menu), "a change of shape never blends incompatible projections");
    wide.clear();
    check(wide.widening == 1, "recycled frames reset their shape");
    hud::set_widening_source(nullptr);
}

void perspective_overlay() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    // A moving world camera alongside a screen-space perspective pass.
    cur.views[0].m[3] = 0.2f;
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    add_model(cur, 0, 12);
    cur.loads[1].tag = 0x80002000u;  // a newly appearing element, with its own load
    const auto world = cur.states[0];
    auto overlay = cur.states[1];
    overlay.projection[0][0] *= 2;
    overlay.posmtx[0][3] = 12;
    overlay.lights[0].pos[0] = 7;
    cur.states.clear();
    cur.states.push_back(world);
    cur.states.push_back(overlay);
    interp::Blender b;
    check(b.pair(prev, cur), "world geometry still pairs beside a perspective overlay");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[0][3] - 0.1f) < 1e-5f, "the world camera still interpolates");
    check(std::memcmp(&overlay, &out[1], sizeof overlay) == 0, "a separate perspective overlay keeps its matrices, lights and projection");
}

void changed_texgen() {
    for (unsigned mode = 0; mode < 4; ++mode) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
        materials(prev, 0.1f, 0.2f), materials(cur, 0.12f, 0.22f);
        auto s = cur.states[0];
        if (mode == 0) s.xf[2][0] = 1;
        if (mode == 1) s.xf[4][0] = 1;
        if (mode == 2) s.texdims[0][2] = 128;
        if (mode == 3) s.postmtx[0][3] = 0.5f;
        const auto other = cur.states[1];
        cur.states.clear();
        cur.states.push_back(s);
        cur.states.push_back(other);
        interp::Blender b;
        check(b.pair(prev, cur), "changed texgen does not disrupt model interpolation");
        std::vector<gx::State> out(cur.states.size());
        b.states(cur, 0.5f, out.data());
        check(out[0].posmtx[30][3] == 0.12f, "a changed texture coordinate system keeps its new transform");
        check(std::fabs(out[1].posmtx[30][3] - 0.21f) < 1e-5f, "an unaffected material still scrolls smoothly");
    }
}

// Punch-Out's model items (801C0090's loads): no id tells them apart (their world matrices are
// at new addresses each frame), so the n-th load of the site pairs with the n-th. Three items
// moving apart pair in order and are half way at 0.5; a frame with one more item pairs none of
// them (drawn as the newer frame has them, never one item blended towards another).
void items_by_order() {
    const auto frame = [](gx::Frame& f, std::initializer_list<float> xs) {
        add_view(f);
        for (float x : xs) {
            add_model(f, 0, x);
            f.loads.back().tag = 0x801C021Au, f.loads.back().id = 0;
        }
    };
    gx::Frame prev, cur;
    frame(prev, {-1.0f, 0.0f, 1.0f});
    frame(cur, {-1.2f, 0.1f, 1.4f});
    interp::Blender b;
    check(b.pair(prev, cur) && b.counts().paired == 3 && b.counts().alone == 0, "items without an id pair by their order");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[0][3] + 1.1f) < 1e-5f && std::fabs(out[1].posmtx[0][3] - 0.05f) < 1e-5f &&
              std::fabs(out[2].posmtx[0][3] - 1.2f) < 1e-5f,
          "each item is half way to its own place");
    gx::Frame more;
    frame(more, {-1.2f, 0.1f, 1.4f, 3.0f});
    b.pair(prev, more);
    check(b.counts().paired == 0 && b.counts().alone == 4, "another count of items pairs none of them");
    out.resize(more.states.size());
    b.states(more, 0.5f, out.data());
    check(std::fabs(out[1].posmtx[0][3] - 0.1f) < 1e-5f, "and they stay where the newer frame has them");
}

// The blend of two matrices: rotations as rotations (half a half turn stands a bar on end).
void blend_maths() {
    const float a[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    const float c = std::cos(3.0f), s = std::sin(3.0f);  // about 172 degrees about z, 2 across
    const float b[12] = {c, -s, 0, 2, s, c, 0, 0, 0, 0, 1, 0};
    float m[12];
    interp::blend_matrix(a, b, 0.5f, m);
    check(std::fabs(m[3] - 1.0f) < 1e-5f, "the translation is blended linearly");
    check(std::fabs(m[0] - std::cos(1.5f)) < 1e-4f && std::fabs(m[4] - std::sin(1.5f)) < 1e-4f, "the rotation by slerp: half the turn");
    check(std::fabs(m[0] * m[0] + m[4] * m[4] - 1.0f) < 1e-4f, "and stays a rotation (no shrinking speck)");
}

float twice_wide() { return 2; }
bool follows_world(const gx::Frame&, const gx::Draw&) { return true; }
void callback_handoff() {
    hud::set_place(hud::Place::edges);
    std::atomic<bool> start{false};
    std::thread setter([&] {
        while (!start.load(std::memory_order_acquire)) {
        }
        for (unsigned i = 0; i < 20000; ++i) {
            hud::set_widening_source(i & 1 ? twice_wide : nullptr);
            hud::set_follows_world(i & 1 ? follows_world : nullptr);
        }
    });
    start.store(true, std::memory_order_release);
    bool valid = true;
    for (unsigned i = 0; i < 20000; ++i) {
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0);
        add_hud(f);
        hud::place(f);
        valid = valid && (f.widening == 1 || f.widening == 2);
    }
    setter.join();
    check(valid, "callback changes use one valid snapshot for each frame");
    hud::set_widening_source(nullptr);
    hud::set_follows_world(nullptr);
}

// A draw under the camera with near and far planes of its own (a close-up, a nearer pass) is the
// camera's: the lens decides, and it moves with the blended camera.
void own_near_far() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    for (gx::Frame* f : {&prev, &cur}) {
        gx::State s = f->states[0];
        s.projection[2][2] = -1.0f / 99.0f, s.projection[2][3] = -10.0f / 99.0f;  // nearer and farther planes than the view's
        f->states.clear();
        f->states.push_back(s);
    }
    interp::Blender b;
    check(b.pair(prev, cur), "a draw with its own near and far pairs");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[0][3] - 0.1f) < 1e-5f, "and moves half way with the camera");
}
// A view squashed in Y (or Z) is no rigid camera: its inverse can't be taken as a rotation's, so it is a cut.
void squashed_view() {
    for (int axis : {1, 2}) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        for (gx::Frame* f : {&prev, &cur})
            for (int c = 0; c < 4; ++c) f->views[0].m[4 * axis + c] *= 0.5f;
        add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
        interp::Blender b;
        b.pair(prev, cur);
        check(b.counts().cuts == 1, axis == 1 ? "a view squashed in Y isn't blended" : "a view squashed in Z isn't blended");
    }
}
// A state whose matrices weren't moved (loaded in an earlier frame) is drawn as the newer frame has
// it, its lights with it; a moved one's lights move with the camera.
void lights_with_geometry() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    cur.views[0].m[3] = -0.4f;
    add_model(prev, 0, 0), add_model(cur, 0, -0.4f);
    gx::State lit = cur.states[0];
    lit.lights[0].pos[0] = 5;
    cur.states.clear();
    cur.states.push_back(lit), cur.states.push_back(lit);
    cur.state_info.push_back(info(0));  // the second: every slot loaded in an earlier frame
    interp::Blender b;
    check(b.pair(prev, cur), "a frame with an unmoved state pairs");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].lights[0].pos[0] - 5.2f) < 1e-4f, "a moved state's light moves with the camera");
    check(out[1].lights[0].pos[0] == 5.0f, "an unmoved state's light stays with it");
}

// ---- the wider picture's placing (hud.cpp), on frames made by hand: 640x480, a scene across it.
// A flat draw's span across the EFB as its (possibly placed) projection puts it.
void flat_span(const gx::Frame& f, size_t draw, float& x0, float& x1) {
    const gx::Draw& d = f.draws[draw];
    const gx::State& s = f.states[d.state];
    x0 = 1e30f, x1 = -1e30f;
    for (uint32_t i = 0; i < d.index_count; ++i) {
        const float* p = f.vertices[d.first_index + i].pos;
        const float c = s.projection[0][0] * p[0] + s.projection[0][1] * p[1] + s.projection[0][2] * p[2] + s.projection[0][3];
        const float x = d.viewport[0] + (c + 1) * 0.5f * d.viewport[2];
        x0 = std::min(x0, x), x1 = std::max(x1, x);
    }
}
bool close_to(float a, float b) { return std::fabs(a - b) < 0.05f; }
void add_copy(gx::Frame& f, int x, int y, int w, int h) {
    gx::Copy c{};
    c.src[0] = x, c.src[1] = y, c.src[2] = w, c.src[3] = h;
    c.texture = 1;
    f.packets.push_back({gx::Packet::kCopy, uint32_t(f.copies.size())});
    f.copies.push_back(c);
}
void placing() {
    hud::set_widening_source(twice_wide);
    hud::set_place(hud::Place::edges);
    {
        // A line across the top (a fight's portraits, bars, timer and round, end to end): its sides
        // go to their sides and its middle stays, not the whole line about the middle.
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0);
        add_hud(f, 20, 20, 120, 60), add_hud(f, 130, 20, 280, 60), add_hud(f, 290, 20, 350, 60);
        add_hud(f, 360, 20, 510, 60), add_hud(f, 520, 20, 620, 60);
        hud::place(f);
        float a0, a1, m0, m1, z0, z1;
        flat_span(f, 1, a0, a1), flat_span(f, 3, m0, m1), flat_span(f, 5, z0, z1);
        check(close_to(a0, 10) && close_to(a1, 60), "a line across the view: its left end goes to the left edge");
        check(close_to(m0, 305) && close_to(m1, 335), "its middle stays about the middle");
        check(close_to(z0, 580) && close_to(z1, 630), "its right end goes to the right edge");
    }
    {
        // The same with a fight's own places while a hit shakes a bar against the middle: each boxer's
        // portrait stays at the end of its bar.
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0);
        add_hud(f, 97, 20, 147, 60), add_hud(f, 145, 20, 297, 60), add_hud(f, 305, 20, 333, 60);
        add_hud(f, 335, 20, 490, 60), add_hud(f, 491, 20, 541, 60);
        hud::place(f);
        float a0, a1, b0, b1, c0, c1, d0, d1;
        flat_span(f, 1, a0, a1), flat_span(f, 2, b0, b1), flat_span(f, 4, c0, c1), flat_span(f, 5, d0, d1);
        check(close_to(b0 - a1, -1) && close_to(d0 - c1, 0.5f), "a shaken line: each portrait stays at its bar's end");
    }
    {
        // A short line in one third stays one part.
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0);
        add_hud(f, 20, 20, 100, 60), add_hud(f, 105, 20, 180, 60);
        hud::place(f);
        float a0, a1, b0, b1;
        flat_span(f, 1, a0, a1), flat_span(f, 2, b0, b1);
        check(close_to(a0, 10) && close_to(b1, 90) && close_to(b0 - a1, 2.5f), "a line in one third moves as one");
    }
    {
        // A model in a small viewport among the HUD (a boxer's head in a panel): squeezed and moved by
        // its viewport, its projection kept.
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0), add_model(f, 0, 0);
        gx::Draw& d = f.draws[1];
        d.viewport[0] = 40, d.viewport[1] = 40, d.viewport[2] = 100, d.viewport[3] = 100;
        const float p00 = f.states[d.state].projection[0][0];
        hud::place(f);
        check(close_to(f.draws[1].viewport[0], 20) && close_to(f.draws[1].viewport[2], 50) && close_to(f.draws[1].viewport[1], 40),
              "a small perspective part is squeezed to its side by its viewport");
        check(f.states[f.draws[1].state].projection[0][0] == p00, "and keeps its projection");
        check(f.states[f.draws[0].state].projection[0][0] == 1.0f, "the camera's view of the scene is widened");
    }
    {
        // A camera drawing for a texture (a model copied for a portrait): not widened, and its view's
        // projection (for pictures between frames) neither; the scene's camera is.
        gx::Frame f;
        add_view(f), add_view(f);
        add_model(f, 0, 0), add_model(f, 1, 0);
        gx::Draw& d = f.draws[1];
        d.viewport[2] = 300, d.viewport[3] = 300, d.scissor[2] = 300, d.scissor[3] = 300;
        add_copy(f, 0, 0, 300, 300);
        hud::place(f);
        check(f.states[f.draws[1].state].projection[0][0] == 2.0f, "a camera drawing for a texture copy isn't widened");
        check(f.views[1].projection[0] == 2.0f && f.views[0].projection[0] == 1.0f, "only the widened camera's view is widened");
    }
    {
        // A snapshot of the whole frame after the HUD (a pause's) isn't an effect's work area.
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0);
        add_hud(f, 20, 20, 100, 60);
        add_copy(f, 0, 0, 640, 480);
        hud::place(f);
        float a0, a1;
        flat_span(f, 1, a0, a1);
        check(close_to(a0, 10) && close_to(a1, 50), "the HUD before a copy of the whole frame is still placed");
        gx::Frame g;
        add_view(g);
        add_model(g, 0, 0);
        add_hud(g, 20, 20, 100, 60);
        add_copy(g, 0, 0, 128, 128);
        hud::place(g);
        flat_span(g, 1, a0, a1);
        check(close_to(a0, 20) && close_to(a1, 100), "one a small copy reads back is a work area, left");
    }
    {
        // Insets with the HUD in the middle box: a share of that box (half the wide view at 2x).
        hud::set_place(hud::Place::middle);
        hud::set_insets(0.1f, 0);
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0);
        add_hud(f, 20, 20, 100, 60);
        hud::place(f);
        float a0, a1;
        flat_span(f, 1, a0, a1);
        check(close_to(a0, 170 + 32) && close_to(a1, 210 + 32), "middle: moved in by 10% of the console's box");
        hud::set_insets(0, 0);
    }
    hud::set_place(hud::Place::edges);
    hud::set_widening_source(nullptr);
}

// A sheared model that turns, a kart's wheel in Mario Kart: Double Dash: spin about the axle, a slight lean, a scale of the wheel's
// height and length but not its width, the kart's heading. The lean between the scale and the spin
// shears the matrix. Its size (the lengths of the rows, seen from the kart: spinning doesn't change
// them) must hold through the whole of any step, a large one too.
void spinning_wheel() {
    const auto after = [](const float* a, const float* b, float* out) {  // the 3x3s, a after b
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) out[4 * i + j] = a[4 * i] * b[j] + a[4 * i + 1] * b[4 + j] + a[4 * i + 2] * b[8 + j];
            out[4 * i + 3] = 0;
        }
    };
    const auto wheel = [&](float spin, float lean, float scale, float heading, float mirror, bool tumbling, float* out) {
        const float turn[12] = {1, 0, 0, 0, 0, std::cos(spin), -std::sin(spin), 0, 0, std::sin(spin), std::cos(spin), 0};
        const float leans[12] = {std::cos(lean), -std::sin(lean), 0, 0, std::sin(lean), std::cos(lean), 0, 0, 0, 0, 1, 0};
        const float scales[12] = {mirror, 0, 0, 0, 0, scale, 0, 0, 0, 0, scale, 0};
        const float faces[12] = {std::cos(heading), 0, std::sin(heading), 0, 0, 1, 0, 0, -std::sin(heading), 0, std::cos(heading), 0};
        float a[12], b[12];
        if (tumbling) {  // the other way about: the turn is outside the scale
            after(scales, leans, a), after(turn, a, b);
        } else {
            after(leans, turn, a), after(scales, a, b);
        }
        after(faces, b, out);
    };
    bool kept = true, sized = true, ends = true;
    float smallest = 1;  // (what entry by entry would give, so the test is known to be of the case)
    for (const float scale : {1.061f, 1.1f, 1.33f, 1.55f})
        for (const float mirror : {1.0f, -1.0f})
            for (const bool tumbling : {false, true})
                for (const float step : {0.1f, 0.436f, 1.7f, -2.18f, 3.1f}) {
                    float a[12], b[12], out[12];
                    wheel(0.3f, 0.05f, scale, 0.7f, mirror, tumbling, a), wheel(0.3f + step, 0.05f, scale, 0.7f, mirror, tumbling, b);
                    const auto close_to = [&](const float* m) {
                        for (int i = 0; i < 12; ++i)
                            if (!(std::fabs(out[i] - m[i]) < 1e-4f)) return false;
                        return true;
                    };
                    interp::blend_matrix(a, b, 0.0f, out), ends &= close_to(a);
                    interp::blend_matrix(a, b, 1.0f, out), ends &= close_to(b);
                    for (int k = 0; k <= 16; ++k) {
                        const float t = float(k) / 16;
                        interp::blend_matrix(a, b, t, out);
                        // Exactly the same wheel turned part of the way.
                        float between[12];
                        wheel(0.3f + step * t, 0.05f, scale, 0.7f, mirror, tumbling, between);
                        kept &= close_to(between);
                        const auto volume = [](const float* m) {
                            return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
                        };
                        sized &= std::fabs(volume(out) / volume(a) - 1) < 1e-3f;
                        float height = 0, whole = 0;
                        for (int j = 0; j < 3; ++j) {
                            const float mid = a[4 + j] + (b[4 + j] - a[4 + j]) * t;
                            height += mid * mid, whole += a[4 + j] * a[4 + j];
                        }
                        if (!tumbling && step == -2.18f) smallest = std::min(smallest, std::sqrt(height / whole));
                    }
                }
    check(ends, "a spinning wheel's picture at either end of the step is the frame's own");
    check(kept, "a spinning wheel between frames is the same wheel, turned part of the way");
    check(sized, "a spinning wheel keeps its size between frames");
    check(smallest < 0.5f, "blended entry by entry, the wheel would have shrunk to under half");
}
}  // namespace

namespace {
// A texture that turns about its middle (36 degrees a tick, say): the same
// texture turned part of the way, not one shrunk towards the middle; a scroll and a wrap as before.
void turning_texture() {
    const auto turned = [](float degrees, float m[2][4]) { // about (0.5, 0.5), the texture twice as wide
        const float a = degrees * 3.14159265f / 180, c = std::cos(a), s = std::sin(a);
        const float r[2][4] = {{2 * c, -s, 0, 0.5f - c + 0.5f * s}, {2 * s, c, 0, 0.5f - s - 0.5f * c}};
        std::memcpy(m, r, sizeof r);
    };
    float a[2][4], b[2][4], out[2][4], want[2][4];
    bool kept = true;
    for (const float from : {0.0f, 72.0f, 216.0f, 324.0f})
        for (const float step : {12.0f, 36.0f, -36.0f}) {
            turned(from, a), turned(from + step, b);
            interp::TextureTurn turn{};
            if (!interp::texture_turn(a, b, turn)) {
                kept = false;
                continue;
            }
            for (const float t : {0.0f, 0.25f, 0.5f, 1.0f}) {
                interp::texture_turned(a, turn, t, out), turned(from + step * t, want);
                for (int i = 0; i < 8; ++i) kept &= std::fabs(out[i / 4][i % 4] - want[i / 4][i % 4]) < 1e-4f;
            }
        }
    check(kept, "a turning texture between frames is the same texture, turned part of the way");
    interp::TextureTurn turn{};
    turned(0, a), turned(0, b), b[0][3] += 0.1f;
    check(!interp::texture_turn(a, b, turn), "a scroll is no turn");
    turned(20, b), b[0][0] *= 1.2f;
    check(!interp::texture_turn(a, b, turn), "nor is a turn that stretches");
    turned(90, b);
    check(!interp::texture_turn(a, b, turn), "nor a quarter turn at once (a picture put for another)");
    turned(10, b), b[0][3] += 3;
    check(!interp::texture_turn(a, b, turn), "nor a turn about a point far off (a scroll wrapping under it)");
    turned(20, b), b[0][2] = 0.3f;
    check(!interp::texture_turn(a, b, turn), "nor a matrix that takes a normal");
}

// A cut the camera's place doesn't show: the field of view or the depth range jumping in a tick.
void projection_cuts() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.01f);
    interp::Blender b;
    check(b.pair(prev, cur) && b.counts().cuts == 0, "a camera standing still, its projection the same: blended");
    const gx::View still = cur.views[0];
    gx::View zoom = still, boost = still, deeper = still, wider = still;
    zoom.projection[0] *= 1.5f, zoom.projection[2] *= 1.5f;      // a third narrower
    wider.projection[0] /= 1.4f, wider.projection[2] /= 1.4f;    // two fifths wider
    boost.projection[0] *= 1.05f, boost.projection[2] *= 1.05f;  // a boost's few percent
    deeper.projection[5] *= 3.0f;                                // the far plane three times as far
    check(interp::projection_jump(still, zoom) && interp::projection_jump(still, wider), "a zoom cut either way is a cut");
    check(!interp::projection_jump(still, boost), "a camera's own few percent a tick is not");
    check(interp::projection_jump(still, deeper), "another area's far plane is a cut");
    gx::View none = zoom;
    none.has_projection = false;
    check(!interp::projection_jump(still, none), "without a projection nothing is said");
    cur.views[0] = zoom;
    check(!b.pair(prev, cur) && b.counts().cuts == 1, "paired across a zoom cut: the view isn't blended");
    cur.views[0] = boost;
    check(b.pair(prev, cur) && b.counts().cuts == 0, "and across a boost's widening, it is");
}

// A veil laid over the whole view at its very edge, while something else moves: at every phase exactly the game's own
// matrix, whether the frame before had it or not. Put together again from camera and place, a last digit took it behind
// the edge, and some pictures between were without it (Wii Fit Plus's gym: black flashes).
void veil_at_the_edge() {
    const float turn = 0.7f, c = std::cos(turn), s = std::sin(turn);
    const float view[12] = {c, 0, s, 3.3f, 0, 1, 0, -1.7f, -s, 0, c, -11.3f};
    gx::Frame prev, cur;
    for (gx::Frame* f : {&prev, &cur}) {
        add_view(*f);
        std::memcpy(f->views[0].m, view, sizeof view);
        add_model(*f, 0, f == &cur ? 1.2f : 1.0f), add_model(*f, 0, 0);
        if (f == &cur) add_model(*f, 0, 0);  // (this one new)
        std::vector<gx::State> states;
        for (size_t i = 0; i < f->loads.size(); ++i) {
            states.push_back(f->states[i]);
            if (i == 0) continue;
            gx::Load& veil = f->loads[i];
            veil.tag = 0x80002000u + uint32_t(i) * 0x1000u;
            veil.mv[3] = 0.1f, veil.mv[7] = 0.3f, veil.mv[11] = -999.99f;
            std::memcpy(states[i].posmtx, veil.mv, sizeof veil.mv);
        }
        f->states.clear();
        for (const gx::State& state : states) f->states.push_back(state);
    }
    interp::Blender b;
    check(b.pair(prev, cur) && b.counts().paired == 2 && b.counts().alone == 1, "a veil over a scene that moves, and one that is new");
    bool stays = true, fresh = true, moves = true;
    std::vector<gx::State> out(cur.states.size());
    for (int k = 1; k < 64; ++k) {
        b.states(cur, float(k) / 64.0f, out.data());
        moves &= out[0].posmtx[0][3] > 1.0f && out[0].posmtx[0][3] < 1.2f;
        stays &= std::memcmp(out[1].posmtx, cur.loads[1].mv, sizeof cur.loads[1].mv) == 0;
        fresh &= std::memcmp(out[2].posmtx, cur.loads[2].mv, sizeof cur.loads[2].mv) == 0;
    }
    check(moves, "what moves is between its two places");
    check(stays, "the veil stays exactly where the game has it in every picture between");
    check(fresh, "and so does the new one under a camera that stands still");
}
// Nothing moved since the frame before (a paused scene): no pictures between, the frame is shown
// again; one thing moving, or the camera, and they are drawn.
void still_frames() {
    const auto pair_of = [](float x0, float x1, float eye0, float eye1) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        prev.views[0].m[3] = -eye0, cur.views[0].m[3] = -eye1;
        add_model(prev, 0, 0), add_model(cur, 0, 0);
        add_model(prev, 0, x0), add_model(cur, 0, x1);
        interp::Blender b;
        const bool paired = b.pair(prev, cur);
        return std::pair<bool, bool>(paired, b.counts().still);
    };
    const auto still = pair_of(1, 1, 0, 0);
    check(!still.first && still.second, "still: a frame where nothing moved has no pictures between");
    const auto one = pair_of(1, 1.2f, 0, 0);
    check(one.first && !one.second, "still: one thing moving is blended");
    const auto camera = pair_of(1, 1, 0, 0.5f);
    check(camera.first && !camera.second, "still: the camera moving is blended");
}
}  // namespace

int main() {
    even_pictures();
    giving_up();
    widened_interpolation();
    independent_views();
    views_come_and_go();
    texture_materials();
    recorded_shape();
    perspective_overlay();
    changed_texgen();
    skipped_frames();
    blend_maths();
    items_by_order();
    callback_handoff();
    own_near_far();
    squashed_view();
    lights_with_geometry();
    placing();
    spinning_wheel();
    still_frames();
    veil_at_the_edge();
    projection_cuts();
    turning_texture();
    std::printf("interp_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
