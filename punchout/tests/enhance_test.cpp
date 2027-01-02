// The wider picture without the game (enhance.cpp, hud.cpp), after Mario
// Kart's mkdd_enhance_test: frames recorded through the real recorder from GX
// register writes, as punchout_render_test makes them, each twice (at the
// console's own shape and widened), their cameras' projections and flat
// parts compared. No window, no GPU: the frames are inspected, not drawn.
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <array>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "enhance.hpp"
#include "gx.hpp"
#include "hud.hpp"
#include "qilin/rt/system.hpp"
#include "recorder.hpp"
#include "texture.hpp"

namespace {

namespace rt = qilin::rt;
namespace gx = punchout::gx;
namespace hud = punchout::hud;
namespace enhance = punchout::enhance;

int g_failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) ++g_failures, std::printf("FAILED: %s\n", what.c_str());
}
bool close(float a, float b, float tolerance = 0.02f) { return std::fabs(a - b) <= tolerance; }
uint32_t f2u(float f) { return std::bit_cast<uint32_t>(f); }

// ---- The settings' side ----

void test_settings_side() {
    constexpr float k169 = 16.0f / 9.0f, k43 = 4.0f / 3.0f;
    enhance::set_aspect(k169, k169, punchout::Hud::edges);
    check(enhance::widening() == 1.0f, "the console's own shape: no widening");
    enhance::set_aspect(64.0f / 27.0f, k169, punchout::Hud::edges);
    check(close(enhance::widening(), (64.0f / 27.0f) / k169, 1e-6f), "21:9 on the console's 16:9 is 4/3 as wide");
    enhance::set_aspect(16.0f / 9.0f, k43, punchout::Hud::edges);
    check(close(enhance::widening(), k169 / k43, 1e-6f), "16:9 with the console's widescreen off is 4/3 as wide");
    enhance::set_aspect(1.0f, k169, punchout::Hud::edges);
    check(enhance::widening() == 1.0f, "narrower than the console's is the console's");
    enhance::set_aspect(20.0f, k43, punchout::Hud::edges);
    check(enhance::widening() == 3.0f, "never more than 3 times as wide");
    enhance::set_aspect(k169, k169, punchout::Hud::edges);
}

// ---- The frame, through the recorder ----

// GX's registers as gpu.cpp keeps them, set up as the game's 2D draws: a viewport and a scissor
// box in the 640x480 frame, an orthographic projection over a box of 2D coordinates, coloured
// quads through position matrix 0 (identity).
struct Gx {
    uint32_t cp[256] = {}, xf[0x1058] = {}, bp[256] = {};
    Gx() { bp[0x53] = 0x595000, bp[0x54] = 0x15; }
    gx::Registers regs() const { return {cp, xf, bp}; }
    void BP(uint32_t reg, uint32_t v) { bp[reg] = v, gx::bp_written(reg, v, true); }
    void XF(uint32_t a, uint32_t v) { xf[a] = v, gx::state_changed(); }
    void XFf(uint32_t a, float v) { XF(a, f2u(v)); }
    void CP(uint32_t reg, uint32_t v) { cp[reg] = v, gx::state_changed(); }

    void setup() {
        BP(0x00, 1u << 4);
        BP(0x59, (342u >> 1) | ((342u >> 1) << 10));
        for (uint32_t row = 0; row < 3; ++row) XFf(row * 4 + row, 1.0f);
        CP(0x30, 30u << 6);
        XF(0x1009, 1), XF(0x100E, 1), XF(0x1010, 1), XF(0x103F, 0);
        BP(0x28, 0);
        BP(0xC0, 10u | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
        BP(0xC1, (5u << 4) | (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19));
        for (uint32_t s = 0; s < 4; ++s) BP(0xF6 + 2 * s, 0 | (1u << 2)), BP(0xF7 + 2 * s, 2 | (3u << 2));
        BP(0xF3, (7u << 16) | (7u << 19));
        BP(0x40, 1u | (3u << 1) | (1u << 4));
        BP(0x41, 1u << 3);
        BP(0x43, 0);
        CP(0x50, (1u << 9) | (1u << 13));  // position and colour, direct
        CP(0x60, 0);
        CP(0x70, 1u | (4u << 1) | (5u << 14));  // xyz f32, RGBA8
        view(0, 0, 640, 480);
        scissor(0, 0, 640, 480);
        ortho(0, 640, 0, 480);
    }
    void view(float x, float y, float w, float h) {
        XFf(0x101A, w / 2), XFf(0x101B, -h / 2), XFf(0x101C, 16777215.0f);
        XFf(0x101D, 342.0f + x + w / 2), XFf(0x101E, 342.0f + y + h / 2), XFf(0x101F, 16777215.0f);
    }
    void scissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        BP(0x20, (342u + y) | ((342u + x) << 12));
        BP(0x21, (342u + y + h - 1) | ((342u + x + w - 1) << 12));
    }
    void ortho(float l, float r, float t, float b) {  // C_MTXOrtho, near 0, far 1
        XFf(0x1020, 2 / (r - l)), XFf(0x1021, -(r + l) / (r - l)), XFf(0x1022, 2 / (t - b)), XFf(0x1023, -(t + b) / (t - b));
        XFf(0x1024, -1.0f), XFf(0x1025, -1.0f), XF(0x1026, 1);
    }
    void perspective() { XFf(0x1020, 1.0f), XFf(0x1021, 0.0f), XFf(0x1022, 1.3f), XFf(0x1023, 0.0f), XF(0x1026, 0); }
    // Quads in one primitive (one draw: a text line's glyphs), each x0, y0, x1, y1.
    void quads(std::initializer_list<std::array<float, 4>> boxes, float z = 0) {
        gx::state_changed();
        std::vector<uint8_t> data;
        for (const auto& b : boxes) {
            const float v[4][2] = {{b[0], b[1]}, {b[2], b[1]}, {b[2], b[3]}, {b[0], b[3]}};
            for (const auto& p : v) {
                for (float c : {p[0], p[1], z})
                    for (int i = 3; i >= 0; --i) data.push_back(uint8_t(f2u(c) >> (8 * i)));
                data.insert(data.end(), {255, 255, 255, 255});
            }
        }
        gx::record_primitive(regs(), 0x80, data.data(), uint32_t(4 * boxes.size()));
    }
    void quad(float x0, float y0, float x1, float y1, float z = 0) { quads({{x0, y0, x1, y1}}, z); }
    // The scene: a camera's view across the whole frame.
    void scene_3d() {
        view(0, 0, 640, 480), scissor(0, 0, 640, 480);
        perspective();
        quad(-0.2f, -0.2f, 0.2f, 0.2f, -1);
    }
    // An EFB copy to a texture, as an effect capturing its work area.
    void copy_texture(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        BP(0x49, x | (y << 10)), BP(0x4A, (w - 1) | ((h - 1) << 10)), BP(0x4B, 0x00400000u >> 5);
        const uint32_t cmd = 3u << 3;
        BP(0x52, cmd);
        gx::record_copy(regs(), cmd);
    }
    // The copy to the XFB that ends the frame; the frame as the renderer would get it.
    std::unique_ptr<gx::Frame> end(uint32_t lines = 480, uint32_t step = 256) {
        BP(0x49, 0), BP(0x4A, 639u | ((lines - 1) << 10)), BP(0x4B, 0x00500000u >> 5), BP(0x4D, 640 / 16), BP(0x4E, step);
        const uint32_t cmd = 1u << 14 | (step != 256 ? 1u << 10 : 0);
        BP(0x52, cmd);
        gx::record_copy(regs(), cmd);
        std::unique_ptr<gx::Frame> f = gx::next_frame(0), more;
        while ((more = gx::next_frame(0))) f = std::move(more);
        return f;
    }
};

void test_vertex_array_changes() {
    Gx g;
    g.setup();
    constexpr uint32_t kArray = 0x80005000u;
    g.cp[0x50] = 2u << 9;  // 8-bit position indices
    g.cp[0xA0] = kArray & 0x1FFFFFFFu;
    g.cp[0xB0] = 12;
    const uint8_t indices[] = {1, 1, 1};
    const auto draw = [&] { gx::record_primitive(g.regs(), 0x90, indices, 3); };
    rt::poke32(kArray + 12, f2u(10));
    draw();
    rt::poke32(kArray + 12, f2u(20));  // same CP registers, new vertex data
    draw();
    g.cp[0xB0] = 16;
    rt::poke32(kArray + 16, f2u(30));
    draw();
    g.cp[0xA0] += 32;
    rt::poke32(kArray + 48, f2u(40));
    draw();
    g.cp[0x30] = 3;
    draw();
    g.cp[0x70] = 1;  // xyz u8: the first byte of the previous float is 0x42
    draw();
    auto f = g.end();
    // (Joined: nothing the state reads changed between them, so the first four are one draw, and the
    // last two another, from the new matrix row on; recorder.cpp's joining.)
    check(f && f->draws.size() == 2, "the six indexed primitives were drawn, as two draws");
    if (!f || f->draws.empty()) return;
    const bool small = f->draws[0].pipeline.small_vertices;
    check((small ? f->small.size() : f->vertices.size()) == 18, "each primitive's three vertices were decoded");
    if ((small ? f->small.size() : f->vertices.size()) != 18) return;
    const float expected[] = {10, 20, 30, 40, 40, 66};
    for (size_t i = 0; i < 6; ++i) {
        const auto matches = [&](const auto& v) { return v.pos[0] == expected[i] && (v.matrices[0] & 255) == (i >= 4 ? 3u : 0u); };
        check(small ? matches(f->small[3 * i]) : matches(f->vertices[3 * i]),
              "the primitive uses the current vertex data, array and matrix index");
    }
    check(f->draws[0].index_count + f->draws[1].index_count == 18, "the two draws draw all six triangles");
    gx::recycle_frame(std::move(f));
}

// Where draw `i` of a frame lands across the EFB, in pixels (the test's quads go
// through the identity matrix, so the projection's first row and the viewport say).
struct Span {
    float x0 = 1e30f, x1 = -1e30f;
};
Span span_of(const gx::Frame& f, size_t i) {
    Span s;
    const gx::Draw& d = f.draws[i];
    const gx::State st = f.states[d.state];
    const float* row = st.projection[0];
    const auto one = [&](const float* pos) {
        const float px = d.viewport[0] + (row[0] * pos[0] + row[3] + 1) * 0.5f * d.viewport[2];
        s.x0 = std::min(s.x0, px), s.x1 = std::max(s.x1, px);
    };
    for (uint32_t k = 0; k < d.index_count; ++k) {
        const uint32_t v = d.direct ? d.first_index + k : f.indices[d.first_index + k];
        one(d.pipeline.small_vertices ? f.small[v].pos : f.vertices[v].pos);
    }
    return s;
}

float g_test_widening = 1.0f;

// One scene recorded twice, unwidened and widened, with a 3D draw across the frame after it (the
// frame holds a scene): draw `i` must have gone from its own span to that span squeezed about
// `anchor` (NaN: left exactly as it was), and the 3D draw's camera must be widened.
struct Expect {
    size_t draw;
    float anchor;
    const char* what;
    bool clipped = false;  // its scissor is a pane's clip: squeezed about the same anchor
};
template <class Scene>
void scene(const char* name, hud::Place place, float w, Scene&& draw, std::initializer_list<Expect> expects, size_t draws) {
    hud::set_place(place);
    Gx g;
    g_test_widening = 1.0f;
    g.setup(), draw(g), g.scene_3d();
    auto plain = g.end();
    g_test_widening = w;
    g.setup(), draw(g), g.scene_3d();
    auto wide = g.end();
    const std::string at = std::string(name) + " at " + std::to_string(w).substr(0, 4) + " times: ";
    if (!plain || !wide || plain->draws.size() != draws + 1 || wide->draws.size() != draws + 1) {
        check(false, at + "the scene records " + std::to_string(draws + 1) + " draws (got " + std::to_string(wide ? wide->draws.size() : 0) + ")");
        return;
    }
    check(plain->widening == 1.0f, at + "unwidened, the frame is shown at the console's shape");
    check(wide->widening == w, at + "a frame with a scene is shown widened");
    {
        const gx::Draw& p3 = plain->draws[draws];
        const gx::Draw& w3 = wide->draws[draws];
        const gx::State pa = plain->states[p3.state], wb = wide->states[w3.state];
        const float* a = pa.projection[0];
        const float* b = wb.projection[0];
        check(close(b[0], a[0] / w, 1e-6f) && close(b[2], a[2] / w, 1e-6f) &&
                  std::memcmp(pa.projection[1], wb.projection[1], 4 * sizeof(float)) == 0,
              at + "the camera is widened across (its projection's first row over the widening), not up and down");
    }
    for (const Expect& e : expects) {
        const Span o = span_of(*plain, e.draw), n = span_of(*wide, e.draw);
        if (std::isnan(e.anchor)) {
            check(n.x0 == o.x0 && n.x1 == o.x1 && wide->draws[e.draw].state == plain->draws[e.draw].state,
                  at + e.what + " is left as drawn (" + std::to_string(n.x0) + ".." + std::to_string(n.x1) + ")");
            continue;
        }
        const float x0 = e.anchor + (o.x0 - e.anchor) / w, x1 = e.anchor + (o.x1 - e.anchor) / w;
        check(close(n.x0, x0) && close(n.x1, x1),
              at + e.what + ": " + std::to_string(o.x0) + ".." + std::to_string(o.x1) + " about " + std::to_string(e.anchor) + " should be " +
                  std::to_string(x0) + ".." + std::to_string(x1) + ", is " + std::to_string(n.x0) + ".." + std::to_string(n.x1));
        // What the squeeze is for: shown `w` times as wide, the part has the width it had unwidened.
        check(close((n.x1 - n.x0) * w, o.x1 - o.x0, 0.05f), at + e.what + " keeps its width on screen");
        const int32_t* os = plain->draws[e.draw].scissor;
        const int32_t* ns = wide->draws[e.draw].scissor;
        if (e.clipped) {
            const float s0 = e.anchor + (float(os[0]) - e.anchor) / w, s1 = e.anchor + (float(os[0] + os[2]) - e.anchor) / w;
            check(std::abs(float(ns[0]) - s0) <= 0.51f && std::abs(float(ns[0] + ns[2]) - s1) <= 0.51f && ns[1] == os[1] && ns[3] == os[3],
                  at + e.what + "'s clip goes with it: " + std::to_string(ns[0]) + "+" + std::to_string(ns[2]) + ", about " + std::to_string(s0) + ".." +
                      std::to_string(s1));
        } else {
            check(std::equal(os, os + 4, ns), at + e.what + "'s scissor (a view) is left as it was");
        }
    }
    gx::recycle_frame(std::move(plain));
    gx::recycle_frame(std::move(wide));
}

constexpr float kLeave = std::numeric_limits<float>::quiet_NaN();

// A bar that runs off the screen's side and is squeezed about the middle with a panel beside it: its mirrored copy, drawn
// straight after it, goes on to the wide picture's side, and the bar's other end isn't seen again.
void test_bars_go_on() {
    hud::set_widening_source([] { return g_test_widening; });
    hud::set_follows_world(nullptr);
    hud::set_place(hud::Place::edges);
    for (const float w : {(21.0f / 9.0f) / (16.0f / 9.0f), 2.0f}) {
        g_test_widening = w;
        Gx g;
        g.setup();
        g.quad(-24, 369, 213, 444);   // 0: the bar under Back
        g.quad(150, 200, 331, 420);   // 1: a panel beside it, which keeps it at the middle
        g.quad(420, 369, 664, 444);   // 2: the bar under Fight
        g.quad(210, 20, 400, 50);     // 3: a bar that runs off nowhere
        g.quad(310, 200, 490, 420);   // 4: the other bar's panel
        g.quad(-10, 380, 180, 428);   // 5: a button's frame on the first bar, sliding out with it
        g.scene_3d();
        auto f = g.end();
        const std::string at = "bars at " + std::to_string(w).substr(0, 4) + " times: ";
        check(f && f->draws.size() == 9 && f->packets.size() >= 9, at + "two bars go on");
        if (!f || f->draws.size() != 9) continue;
        size_t left = 0, right = 0, n = 0;
        for (size_t p = 0; p < f->packets.size(); ++p)
            if (f->packets[p].kind == gx::Packet::kDraw) {
                if (f->packets[p].index == 7 || f->packets[p].index == 8) {
                    const uint32_t before = p ? f->packets[p - 1].index : ~0u;
                    (before == 0 ? left : right) = f->packets[p].index;
                    check(before == 0 || before == 2, at + "a bar's copy is drawn straight after it");
                }
                ++n;
            }
        check(n == 9 && left && right, at + "every draw has its packet");
        if (!left || !right) continue;
        const Span b = span_of(*f, 0), l = span_of(*f, left), e = span_of(*f, 2), r = span_of(*f, right);
        check(std::fabs(l.x1 - b.x0) < 0.1f && std::fabs(r.x0 - e.x1) < 0.1f, at + "the copies start where the bars end");
        check(b.x0 > 1 && e.x1 < 639 && l.x0 + 0.2f * (l.x1 - l.x0) < 0 && r.x1 - 0.2f * (r.x1 - r.x0) > 640, at + "and reach past the sides");
        gx::recycle_frame(std::move(f));
    }
    g_test_widening = 1.0f;
}

void test_hud() {
    hud::set_widening_source([] { return g_test_widening; });
    hud::set_follows_world(nullptr);
    // 21:9 and 32:9 on the console's 16:9, and 16:9 on its 4:3.
    for (const float w : {(64.0f / 27.0f) / (16.0f / 9.0f), 2.0f, 4.0f / 3.0f}) {
        // One view, the whole screen.
        const auto one_view = [](Gx& g) {
            g.quad(20, 20, 120, 60);      // 0: top left
            g.quad(520, 20, 620, 60);     // 1: top right
            g.quad(270, 200, 370, 240);   // 2: the middle
            g.quad(0, 0, 640, 480);       // 3: a fade
            g.quad(14, 300, 626, 330);    // 4: a bar 95% of the width
            g.quad(160, 100, 210, 120);   // 5, 6: two pieces of a line; the first alone would go left,
            g.quad(212, 100, 300, 120);   //       together their centre (230) is in the middle third
            g.quad(160, 400, 210, 420);   // 7: the same piece on a line of its own
            g.quads({{20, 150, 60, 170}, {70, 150, 110, 170}});  // 8: two quads in one draw (a text line's glyphs)
        };
        scene("one view, edges", hud::Place::edges, w, one_view,
              {{0, 0, "a part at the left"}, {1, 640, "a part at the right"}, {2, 320, "a part in the middle third"},
               {3, kLeave, "a full-screen fade"}, {4, kLeave, "a bar across the screen"},
               {5, 320, "the first piece of a line"}, {6, 320, "the second piece of a line"}, {7, 0, "a piece on its own line"},
               {8, 0, "a draw of two quads"}},
              9);
        scene("one view, middle", hud::Place::middle, w, one_view,
              {{0, 320, "a part at the left"}, {1, 320, "a part at the right"}, {2, 320, "a part in the middle"},
               {3, kLeave, "a full-screen fade"}, {5, 320, "a piece of a line"}, {8, 320, "a draw of two quads"}},
              9);
        scene("one view, stretched", hud::Place::stretched, w, one_view,
              {{0, kLeave, "a part at the left"}, {1, kLeave, "a part at the right"}, {2, kLeave, "a part in the middle"}, {5, kLeave, "a line"}},
              9);

        // Two views, one above the other, each the screen's width: the 2D box is still the whole
        // screen, cut by a scissor.
        const auto two_views = [](Gx& g) {
            g.scissor(0, 0, 640, 239);
            g.quad(20, 20, 120, 60);     // 0
            g.quad(530, 200, 620, 230);  // 1
            g.scissor(0, 241, 640, 239);
            g.quad(20, 261, 120, 301);   // 2
            g.quad(530, 420, 620, 450);  // 3
            g.quad(0, 241, 640, 480);    // 4: the lower view's fade
        };
        scene("two views, edges", hud::Place::edges, w, two_views,
              {{0, 0, "the upper view's left part"}, {1, 640, "the upper view's right part"}, {2, 0, "the lower view's left part"},
               {3, 640, "the lower view's right part"}, {4, kLeave, "a view's fade"}},
              5);

        // Four views by scissor boxes in the whole screen's 2D box, and a pane clipped to its own box.
        const auto four_scissors = [](Gx& g) {
            g.scissor(0, 0, 319, 239);
            g.quad(10, 10, 60, 40);        // 0: top-left view, its left
            g.quad(250, 10, 300, 40);      // 1: top-left view, its right (by the divider)
            g.quad(134, 100, 184, 130);    // 2: top-left view, its middle
            g.scissor(321, 241, 319, 239);
            g.quad(336, 256, 396, 286);    // 3: bottom-right view, its left (by the divider)
            g.quad(570, 256, 630, 286);    // 4: bottom-right view, its right
            g.quad(321, 241, 640, 480);    // 5: that view's fade
            g.scissor(250, 100, 50, 30);   // 6: a pane in the first quarter, clipped to its own box
            g.quad(248, 98, 302, 132);
        };
        scene("four views by scissor, edges", hud::Place::edges, w, four_scissors,
              {{0, 0, "a quarter's left part"}, {1, 319, "a quarter's right part"}, {2, 159.5f, "a quarter's middle part"},
               {3, 321, "the last quarter's left part"}, {4, 640, "the last quarter's right part"}, {5, kLeave, "a quarter's fade"},
               {6, 319, "a clipped pane at a quarter's right", true}},
              7);
        scene("four views by scissor, middle", hud::Place::middle, w, four_scissors,
              {{0, 159.5f, "a quarter's left part"}, {1, 159.5f, "a quarter's right part"}, {3, 480.5f, "the last quarter's left part"},
               {4, 480.5f, "the last quarter's right part"}, {6, 159.5f, "a clipped pane", true}},
              7);

        // Panes clipped to their own boxes: a window's frame and an icon filling its slot's
        // scissor. The icon is no view of its own: it goes with the frame.
        const auto item_window = [](Gx& g) {
            g.quad(60, 20, 200, 80);       // 0: the window's frame (full-screen scissor)
            g.scissor(70, 28, 60, 44);     // 1: the icon, its slot's box as the scissor
            g.quad(70, 28, 130, 72);
            g.scissor(140, 28, 50, 44);    // 2: the second slot's icon, larger than its box
            g.quad(130, 20, 200, 80);
            g.scissor(420, 20, 160, 60);   // 3: a pane at the right, clipped
            g.quad(420, 20, 580, 80);
            g.scissor(0, 300, 640, 40);    // 4: a banner pane across the screen
            g.quad(0, 300, 640, 340);
            g.scissor(540, 400, 40, 30);   // 5: a pane wholly outside its clip: nothing of it shows
            g.quad(300, 200, 340, 230);
            g.scissor(0, 0, 640, 480);
        };
        scene("panes, edges", hud::Place::edges, w, item_window,
              {{0, 0, "a window's frame"}, {1, 0, "an icon in its slot", true}, {2, 0, "an icon larger than its slot", true},
               {3, 640, "a clipped pane at the right", true}, {4, kLeave, "a banner pane across the screen"},
               {5, kLeave, "a pane outside its clip"}},
              6);

        // A view by its viewport, with a 2D box of its own (640 wide, mapped to 319 pixels).
        const auto quarter_viewport = [](Gx& g) {
            g.view(321, 0, 319, 239), g.scissor(321, 0, 319, 239);
            g.quad(20, 20, 120, 60);     // 0: at pixels 331..381
            g.quad(520, 20, 620, 60);    // 1: at pixels 580..630
            g.quad(0, 0, 640, 480);      // 2
        };
        scene("a view by viewport, edges", hud::Place::edges, w, quarter_viewport,
              {{0, 321, "a view's left part"}, {1, 640, "a view's right part"}, {2, kLeave, "a view's fade"}}, 3);

        // An effect's work area: flat draws a texture copy then reads are no HUD.
        scene("a captured area", hud::Place::edges, w,
              [](Gx& g) {
                  g.quad(20, 20, 100, 60);  // 0: inside what's copied
                  g.copy_texture(0, 0, 128, 128);
                  g.quad(20, 300, 100, 340);  // 1: drawn after, elsewhere
                  g.quad(20, 20, 100, 60);    // 2: drawn after the copy, in the same place
              },
              {{0, kLeave, "a draw a copy reads back"}, {1, 0, "a part drawn after the copy"}, {2, 0, "a part drawn over the copied area later"}}, 3);

        // A mark that follows something in the scene keeps its place and loses only the stretch.
        hud::set_follows_world([](const gx::Frame&, const gx::Draw& d) { return d.primitive == 777; });
        scene("a mark over a boxer", hud::Place::edges, w,
              [](Gx& g) {
                  gx::set_primitive_serial(777);
                  g.quad(40, 100, 80, 120);  // 0: in the left third
                  gx::set_primitive_serial(0);
                  g.quad(40, 300, 80, 320);  // 1: an ordinary part beside it
              },
              {{0, 60, "a mark at the left"}, {1, 0, "a part at the left"}}, 2);
        hud::set_follows_world(nullptr);

        // A model drawn into a corner of the EFB for a texture (a small viewport): no camera of the
        // scene's, left as it is.
        scene("a model in a corner", hud::Place::edges, w,
              [](Gx& g) {
                  g.view(0, 0, 128, 128), g.scissor(0, 0, 128, 128);
                  g.perspective();
                  g.quad(-0.2f, -0.2f, 0.2f, 0.2f, -1);  // 0
                  g.copy_texture(0, 0, 128, 128);
                  g.ortho(0, 640, 0, 480);
              },
              {{0, kLeave, "a camera into a corner"}}, 1);
        // Perspective screen effects: a flat, screen-sized quad through a camera's projection
        // (from Wii Play's test), kept at the whole screen; a depth-writing surface is the world.
        scene("a perspective screen effect", hud::Place::edges, w,
              [](Gx& g) {
                  g.perspective();
                  g.BP(0x40, 0);  // screen overlay, no depth test or writes
                  g.quad(-1, -1, 1, 1, -1);
              },
              {{0, kLeave, "a full-screen effect"}}, 1);
        scene("a depth-tested perspective screen effect", hud::Place::edges, w,
              [](Gx& g) {
                  g.perspective();
                  g.BP(0x40, 1u | (3u << 1));  // tests depth without writing it
                  g.quad(-1, -1, 1, 1, -1);
              },
              {{0, kLeave, "a full-screen depth-tested effect"}}, 1);
        scene("a depth-writing perspective surface", hud::Place::edges, w,
              [](Gx& g) {
                  g.perspective();
                  g.quad(-1, -1, 1, 1, -1);
              },
              {{0, 320, "a full-screen world surface"}}, 1);
    }

    // A frame with no scene (a menu: flat drawing, or 3D only in a corner) is shown at the
    // console's shape, and nothing in it is touched.
    {
        hud::set_place(hud::Place::edges);
        Gx g;
        g_test_widening = 1.5f;
        g.setup();
        g.quad(20, 20, 120, 60);
        g.view(0, 0, 200, 150), g.scissor(0, 0, 200, 150);
        g.perspective();
        g.quad(-0.2f, -0.2f, 0.2f, 0.2f, -1);
        auto f = g.end();
        g_test_widening = 1.0f;
        g.setup();
        g.quad(20, 20, 120, 60);
        g.view(0, 0, 200, 150), g.scissor(0, 0, 200, 150);
        g.perspective();
        g.quad(-0.2f, -0.2f, 0.2f, 0.2f, -1);
        auto plain = g.end();
        check(f && plain && f->widening == 1.0f && f->draws.size() == 2 && f->states.size() == plain->states.size(),
              "a frame without a scene isn't widened, and no state is added to it");
        if (f && plain && f->draws.size() == 2) {
            const Span a = span_of(*plain, 0), b = span_of(*f, 0);
            check(a.x0 == b.x0 && a.x1 == b.x1, "its flat parts are left as drawn");
        }
        gx::recycle_frame(std::move(f));
        gx::recycle_frame(std::move(plain));
    }
    // At the console's shape nothing is touched at all.
    {
        Gx g;
        g_test_widening = 1.0f;
        g.setup(), g.quad(20, 20, 120, 60), g.scene_3d();
        auto f = g.end();
        check(f && f->widening == 1.0f && f->states.size() == 2, "unwidened, a frame with a scene keeps its own states");
        gx::recycle_frame(std::move(f));
    }

    // The rule on its own (a 640-wide view: thirds at 213 and 427).
    float a = 0;
    check(hud::anchor_of(hud::Place::edges, 0, 640, 100, 200, false, a) && a == 0, "centre 150 of 640: the left edge");
    check(hud::anchor_of(hud::Place::edges, 0, 640, 220, 300, false, a) && a == 320, "centre 260: the middle");
    check(hud::anchor_of(hud::Place::edges, 0, 640, 440, 540, false, a) && a == 640, "centre 490: the right edge");
    check(hud::anchor_of(hud::Place::edges, 0, 640, 80, 300, false, a) && a == 320, "centre 190 but reaching the middle: the middle");
    check(hud::anchor_of(hud::Place::edges, 0, 640, 340, 560, false, a) && a == 320, "... and from the right");
    check(hud::anchor_of(hud::Place::edges, 0, 640, 100, 140, true, a) && a == 120, "a part that follows the scene: its own centre");
    check(!hud::anchor_of(hud::Place::edges, 0, 640, 32, 608, false, a), "576 of 640 wide (90%) fills the view");
    check(hud::anchor_of(hud::Place::edges, 0, 640, 33, 607, false, a), "574 of 640 doesn't");
    check(!hud::anchor_of(hud::Place::edges, 0, 640, -200, 800, false, a), "wider than the view fills it");
    check(!hud::anchor_of(hud::Place::stretched, 0, 640, 100, 200, false, a), "stretched: nothing is placed");

    // The HUD moved in from the edges (hud_placement custom): the rule on its own, a 640x480 view, 10% each way.
    float dx = 0, dy = 0;
    check(hud::inset_of(0, 640, 0, 480, 20, 120, 20, 60, 0.1f, 0.1f, dx, dy) && dx == 64 && dy == 48, "top left: in and down by 10%");
    check(hud::inset_of(0, 640, 0, 480, 520, 620, 400, 440, 0.1f, 0.1f, dx, dy) && dx == -64 && dy == -48, "bottom right: in and up");
    check(hud::inset_of(0, 640, 0, 480, 20, 120, 200, 240, 0.1f, 0.1f, dx, dy) && dx == 64 && dy == 0, "left, half way down: in across only");
    check(hud::inset_of(0, 640, 0, 480, 270, 370, 20, 60, 0.1f, 0.1f, dx, dy) && dx == 0 && dy == 48, "the top of the middle third: down only");
    check(!hud::inset_of(0, 640, 0, 480, 270, 370, 200, 240, 0.1f, 0.1f, dx, dy) && dx == 0 && dy == 0, "the very middle stays");
    check(hud::inset_of(0, 640, 0, 480, 80, 300, 20, 60, 0.1f, 0.1f, dx, dy) && dx == 0 && dy == 48, "a top part reaching the middle: down only");
    check(!hud::inset_of(0, 640, 0, 480, 80, 300, 200, 240, 0.1f, 0.1f, dx, dy), "half way down and reaching the middle: stays");
    check(hud::inset_of(0, 640, 0, 480, 33, 607, 400, 440, 0.1f, 0.1f, dx, dy) && dx == 0 && dy == -48, "a bar across the bottom: up only");
    check(!hud::inset_of(0, 640, 0, 480, 32, 608, 20, 60, 0.1f, 0.1f, dx, dy), "a bar filling the width stays");
    check(!hud::inset_of(0, 640, 0, 480, 20, 120, 20, 60, 0, 0, dx, dy), "no inset: nothing moves");
    // And through the recorder: at the console's own shape, and widened (squeezed to the edge, then moved in).
    const auto ys = [](const gx::Frame& f, size_t i) {
        const gx::Draw& d = f.draws[i];
        const gx::State& s = f.states[d.state];
        const float flip = s.pixel_center[1] < 0 ? 1.0f : -1.0f;
        float y0 = 1e30f, y1 = -1e30f;
        for (uint32_t k = 0; k < d.index_count; ++k) {
            const uint32_t v = d.direct ? d.first_index + k : f.indices[d.first_index + k];
            const float* pos = d.pipeline.small_vertices ? f.small[v].pos : f.vertices[v].pos;
            const float* r = s.projection[1];
            const float c = r[0] * pos[0] + r[1] * pos[1] + r[2] * pos[2] + r[3];
            const float py = d.viewport[1] + (1 - flip * c) * 0.5f * d.viewport[3];
            y0 = std::min(y0, py), y1 = std::max(y1, py);
        }
        return std::array<float, 2>{y0, y1};
    };
    hud::set_place(hud::Place::edges);
    for (const float w : {1.0f, 2.0f}) {
        Gx g;
        g_test_widening = w;
        hud::set_insets(0.1f, 0.1f);
        g.setup(), g.quad(20, 20, 120, 60), g.quad(270, 200, 370, 240), g.quad(520, 400, 620, 440), g.scene_3d();
        auto f = g.end();
        hud::set_insets(0, 0);
        const std::string at = "insets of 10% at " + std::to_string(w).substr(0, 3) + " times: ";
        if (!f || f->draws.size() != 4) {
            check(false, at + "the frame records 4 draws");
            continue;
        }
        const Span tl = span_of(*f, 0), mid = span_of(*f, 1), br = span_of(*f, 2);
        const auto tly = ys(*f, 0), midy = ys(*f, 1), bry = ys(*f, 2);
        check(close(tl.x0, 20 / w + 64) && close(tl.x1, 120 / w + 64) && close(tly[0], 68) && close(tly[1], 108),
              at + "the top left part moves in and down (" + std::to_string(tl.x0) + ".." + std::to_string(tl.x1) + ", " +
                  std::to_string(tly[0]) + ".." + std::to_string(tly[1]) + ")");
        check(close(br.x0, 640 - 120 / w - 64) && close(br.x1, 640 - 20 / w - 64) && close(bry[0], 352) && close(bry[1], 392),
              at + "the bottom right part moves in and up (" + std::to_string(br.x0) + ".." + std::to_string(br.x1) + ", " +
                  std::to_string(bry[0]) + ".." + std::to_string(bry[1]) + ")");
        check(close(mid.x0, 320 - 50 / w) && close(mid.x1, 320 + 50 / w) && close(midy[0], 200) && close(midy[1], 240),
              at + "the middle stays where it was (squeezed about the middle)");
        check(f->widening == w, at + "the frame is shown at its shape");
        gx::recycle_frame(std::move(f));
    }
    hud::set_widening_source(nullptr);
}

const rt::FunctionEntry kNoFunctions[] = {{0x80004000u, [](rt::Cpu&) {}}};

void test_indexed_tiles() {
    // Exercise the expanded palette with right and bottom clipped tiles,
    // including a C4 row whose last pixel uses only the high nibble.
    for (unsigned format : {8u, 9u}) {
        const bool four_bit = format == 8;
        const unsigned tile_height = four_bit ? 8 : 4;
        const unsigned row_bytes = four_bit ? 4 : 8;
        const unsigned width = four_bit ? 11 : 35;
        const unsigned height = four_bit ? 9 : 31;
        const unsigned tile_columns = (width + 7) / 8;
        std::vector<uint8_t> src(gx::texture_bytes(format, width, height));
        for (unsigned i = 0; i < src.size(); ++i) src[i] = uint8_t(i * 47 + 17);
        std::array<uint8_t, 512> palette{};
        for (unsigned i = 0; i < 256; ++i) {
            palette[2 * i] = uint8_t(255 - i);
            palette[2 * i + 1] = uint8_t(i);
        }
        std::vector<uint8_t> image(width * height * 4 + 8, 0xCB);
        gx::decode_texture(format, src.data(), width, height, palette.data(), 0, image.data() + 4);
        bool match = true;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const unsigned tile = (y / tile_height) * tile_columns + x / 8;
                const unsigned row = tile * 32 + (y % tile_height) * row_bytes;
                const unsigned value = four_bit ? (src[row + (x % 8) / 2] >> ((x & 1) ? 0 : 4)) & 15
                                                : src[row + x % 8];
                const uint8_t index = uint8_t(value);
                const uint8_t expected[] = {index, index, index, uint8_t(255 - index)};
                match &= std::memcmp(expected, image.data() + 4 + (y * width + x) * 4, sizeof expected) == 0;
            }
        }
        check(match, four_bit ? "GX C4 clipped tile palette lookup" : "GX C8 clipped tile palette lookup");
        for (unsigned i = 0; i < 4; ++i)
            check(image[i] == 0xCB && image[image.size() - i - 1] == 0xCB,
                  "GX indexed decode stays inside the output rectangle");
    }
}

void test_cmpr_palette_modes() {
    // A 7x5 tile clips the right and bottom blocks. The selector row visits
    // all four palette entries, including the transparent averaged colour.
    const std::array<uint8_t, 32> src{
        0xf8, 0x00, 0x00, 0x1f, 0x1b, 0x1b, 0x1b, 0x1b,
        0x00, 0x1f, 0xf8, 0x00, 0x1b, 0x1b, 0x1b, 0x1b,
        0x07, 0xe0, 0x07, 0xe0, 0x1b, 0x1b, 0x1b, 0x1b,
        0x00, 0x1f, 0xf8, 0x00, 0xff, 0xff, 0xff, 0xff,
    };
    constexpr uint8_t colors[4][4][4] = {
        {{255, 0, 0, 255}, {0, 0, 255, 255}, {159, 0, 95, 255}, {95, 0, 159, 255}},
        {{0, 0, 255, 255}, {255, 0, 0, 255}, {127, 0, 127, 255}, {127, 0, 127, 0}},
        {{0, 255, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 255}, {0, 255, 0, 0}},
        {{127, 0, 127, 0}, {127, 0, 127, 0}, {127, 0, 127, 0}, {127, 0, 127, 0}},
    };
    std::array<uint8_t, 7 * 5 * 4 + 2> image{};
    image.front() = 0xa5;
    image.back() = 0x5a;
    gx::decode_texture(14, src.data(), 7, 5, nullptr, 0, image.data() + 1);
    bool match = true;
    for (unsigned y = 0; y < 5; ++y) {
        for (unsigned x = 0; x < 7; ++x) {
            const unsigned block = (y / 4) * 2 + x / 4;
            match &= std::memcmp(image.data() + 1 + (y * 7 + x) * 4, colors[block][x % 4], 4) == 0;
        }
    }
    check(match, "CMPR opaque and transparent palette modes in clipped blocks");
    check(image.front() == 0xa5 && image.back() == 0x5a, "CMPR decode stays inside the output rectangle");
}

void test_rgb16_tiles() {
    // Each 4x4 block has the same four source words, shifted by one entry
    // between blocks. Compare the whole 7x5 image, including clipped edges.
    constexpr std::array<uint16_t, 4> words{0xf800, 0x07e0, 0x481f, 0x8000};
    constexpr uint8_t expected[2][4][4] = {
        {{255, 0, 0, 255}, {0, 255, 0, 255}, {74, 0, 255, 255}, {132, 0, 0, 255}},
        {{247, 0, 0, 255}, {119, 238, 0, 0}, {136, 17, 255, 146}, {0, 0, 0, 255}},
    };
    std::array<uint8_t, 128> src{};
    for (unsigned block = 0; block < 4; ++block) {
        for (unsigned i = 0; i < 16; ++i) {
            const uint16_t word = words[(block + i) % words.size()];
            src[block * 32 + i * 2] = uint8_t(word >> 8);
            src[block * 32 + i * 2 + 1] = uint8_t(word);
        }
    }
    for (unsigned format = 4; format <= 5; ++format) {
        std::array<uint8_t, 7 * 5 * 4 + 2> image{};
        image.front() = 0xa5;
        image.back() = 0x5a;
        gx::decode_texture(format, src.data(), 7, 5, nullptr, 0, image.data() + 1);
        bool match = true;
        for (unsigned y = 0; y < 5; ++y) {
            for (unsigned x = 0; x < 7; ++x) {
                const unsigned block = (y / 4) * 2 + x / 4;
                const unsigned index = (block + x) % 4;
                match &= std::memcmp(image.data() + 1 + (y * 7 + x) * 4, expected[format - 4][index], 4) == 0;
            }
        }
        check(match, format == 4 ? "RGB565 full and clipped tiles" : "RGB5A3 full and clipped tiles");
        check(image.front() == 0xa5 && image.back() == 0x5a, "16-bit texture decode stays inside the output rectangle");
    }
}

void test_rgba8_tiles() {
    // A 7x6 image has one full tile and three clipped tiles. Fill the AR and
    // GB planes with different bytes and check every channel and output guard.
    constexpr unsigned width = 7, height = 6;
    std::array<uint8_t, 4 * 64> src{};
    for (unsigned i = 0; i < src.size(); ++i) src[i] = uint8_t(i);
    std::array<uint8_t, width * height * 4 + 2> image{};
    image.front() = 0xD1;
    image.back() = 0xE2;
    gx::decode_texture(6, src.data(), width, height, nullptr, 0, image.data() + 1);

    bool pixels_match = true;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const unsigned tile = (y / 4) * 2 + x / 4;
            const unsigned ar = tile * 64 + ((y % 4) * 4 + x % 4) * 2;
            const uint8_t expected[] = {src[ar + 1], src[ar + 32], src[ar + 33], src[ar]};
            pixels_match &= std::memcmp(expected, image.data() + 1 + (y * width + x) * 4, sizeof expected) == 0;
        }
    }
    check(pixels_match, "full and clipped GX RGBA8 tiles produce the same channel order");
    check(image.front() == 0xD1 && image.back() == 0xE2, "GX RGBA8 decode stays inside the output rectangle");
}

// A frame buffer's lines, as the copy's vertical scale makes them: GXGetNumXfbLines' count, never one more (the
// line after a frame buffer is the game's own memory).
void test_frame_buffer_lines() {
    struct Case {
        uint32_t lines, step, made;
    };
    // PAL's 448 to 528 and to 573, a step that divides the height (one more: 512, not 511), a half-height EFB's 228 to
    // 455, and no scaling.
    for (const Case& k : {Case{448, 217, 528}, Case{448, 200, 573}, Case{480, 240, 512}, Case{228, 128, 455}, Case{448, 256, 448}}) {
        Gx g;
        g.setup(), g.view(0, 0, 640, 480), g.scissor(0, 0, 640, 480), g.perspective();
        g.quads({{-0.5f, -0.5f, 0.5f, 0.5f}});
        const auto f = g.end(k.lines, k.step);
        const uint32_t made = f && !f->copies.empty() ? f->copies.back().dest_height : 0;
        check(made == k.made, std::to_string(k.lines) + " lines at 256/" + std::to_string(k.step) + ": " + std::to_string(made) + " in the frame buffer, not " +
                                  std::to_string(k.made));
    }
}

void test_texture_expiry() {
    gx::Frame frame;
    uint32_t bp[256]{};
    bp[0x88] = (6u << 20) | (3u << 10) | 3u;  // a 4x4 RGBA8 texture
    const auto use = [&](uint32_t address) {
        bp[0x94] = address >> 5;
        uint32_t width = 0, height = 0;
        return gx::texture_for(bp, 0, frame, width, height);
    };
    const auto released = [&](int32_t id) {
        return std::find(frame.released.begin(), frame.released.end(), id) != frame.released.end();
    };
    constexpr uint32_t kBase = 0x54000;
    const int32_t idle = use(kBase), active = use(kBase + 64);
    const int32_t idle_copy = gx::texture_from_copy(kBase + 128, 4, 4, 6, frame);
    const int32_t active_copy = gx::texture_from_copy(kBase + 192, 4, 4, 6, frame);
    for (unsigned i = 0; i < 300; ++i) gx::textures_end_frame(frame);
    check(use(kBase + 64) == active && use(kBase + 192) == active_copy, "a later cache hit refreshes both kinds of texture");
    for (unsigned i = 0; i < 300; ++i) gx::textures_end_frame(frame);
    check(!released(idle) && !released(idle_copy), "unused texture entries are retained for 600 frames");
    gx::textures_end_frame(frame);
    check(released(idle), "unused texture entries are released on frame 601");
    // An EFB copy exists only on the GPU (its memory never got the copy's texels): unused, it stays
    // while its memory holds what it did, as Wii Sports' Mii faces, made a minute before they're shown.
    check(!released(idle_copy), "an unused EFB copy whose memory is unchanged is kept");
    check(!released(active) && !released(active_copy), "refreshed texture entries keep their own deadline");
    for (unsigned i = 0; i < 299; ++i) gx::textures_end_frame(frame);
    check(!released(active) && !released(active_copy), "refreshed entries remain until 600 frames after their hit");
    gx::textures_end_frame(frame);
    check(released(active), "refreshed entries expire on their new deadline");
    check(!released(active_copy), "a refreshed EFB copy with unchanged memory is kept past its deadline");
    for (unsigned i = 0; i < 1200; ++i) gx::textures_end_frame(frame);
    check(!released(idle_copy) && !released(active_copy), "unchanged EFB copies are kept however long they go unused");
    // The game writes over one copy's memory: it can never be found again, so it goes at a sweep.
    rt::guest_ptr(0x80000000u | (kBase + 192))[5] ^= 0x5Au;
    for (unsigned i = 0; i < 601; ++i) gx::textures_end_frame(frame);
    check(released(active_copy), "an unused EFB copy goes once its memory has changed");
    check(!released(idle_copy), "...and only that one");
    check(use(kBase + 128) == idle_copy, "an EFB copy kept unused is found again at its address");
}

}  // namespace

int main() {
    test_rgba8_tiles();
    test_rgb16_tiles();
    test_cmpr_palette_modes();
    test_indexed_tiles();
    rt::init({kNoFunctions, {}});  // guest memory
    gx::set_rendering(true);       // (frames are kept for whoever takes them: here, the test)
    test_settings_side();
    test_hud();
    test_bars_go_on();
    test_vertex_array_changes();
    test_frame_buffer_lines();
    test_texture_expiry();
    if (g_failures) {
        std::printf("enhance_test: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("enhance_test: all checks passed");
    return 0;
}
