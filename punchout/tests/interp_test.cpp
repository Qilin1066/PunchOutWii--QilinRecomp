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
#include <vector>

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
}  // namespace

int main() {
    widened_interpolation();
    independent_views();
    texture_materials();
    recorded_shape();
    perspective_overlay();
    changed_texgen();
    skipped_frames();
    blend_maths();
    items_by_order();
    callback_handoff();
    std::printf("interp_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
